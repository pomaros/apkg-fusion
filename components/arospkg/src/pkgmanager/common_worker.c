/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 John Knipper
 * Common signed-install path, running in the existing DOS Process worker. */
#ifdef APKG_FUSION
#include "apkg_client.h"
#include "job.h"
#include <proto/dos.h>
#include <proto/exec.h>
#include <stdio.h>
#include <string.h>
static void post(job *j, pm_msg *m) {
    m->msg.mn_Length = sizeof *m;
    m->msg.mn_ReplyPort = NULL;
    m->seq = j->seq;
    PutMsg(j->reply, &m->msg);
}
static int ask(void *user, const apkg_plan *plan, const char *text) {
    job *j = user;
    size_t n = strlen(text) + 1;
    pm_msg *m = AllocVec(sizeof *m, MEMF_PUBLIC | MEMF_CLEAR);
    (void)plan;
    if (!m) {
        j->done->common_status = APKG_NOMEM;
        return 0;
    }
    m->common_preview = AllocVec(n, MEMF_PUBLIC);
    if (!m->common_preview) {
        FreeVec(m);
        j->done->common_status = APKG_NOMEM;
        return 0;
    }
    memcpy(m->common_preview, text, n);
    m->kind = PM_COMMON_PREVIEW;
    post(j, m);
    /* Keep context/plan alive on this worker Process until its UI responds.
     * Nothing is re-resolved and no malloc-owned handle crosses process exit.
     */
    while (!j->common_decision && !j->cancel)
        Delay(1);
    return j->common_decision == 1 && !j->cancel;
}
static apkg_event_action progress(void *user, const apkg_event *event) {
    job *j = user;
    pm_msg *m = AllocVec(sizeof *m, MEMF_PUBLIC | MEMF_CLEAR);
    if (!m) {
        j->done->common_status = APKG_NOMEM;
        return APKG_REQUEST_CANCEL;
    }
    m->kind = PM_COMMON_PROGRESS;
    memcpy(m->common_operation_id, event->operation_id.bytes, 16);
    m->common_event_sequence = event->sequence;
    m->common_phase = event->phase;
    m->common_done = event->completed;
    m->common_total = event->total.value;
    m->common_total_known = event->total.state == APKG_KNOWN;
    m->can_cancel = event->cancellable;
    post(j, m);
    return j->cancel ? APKG_REQUEST_CANCEL : APKG_CONTINUE;
}
/* Upgrade all: the user confirmed the list; each package's plan is
 * approved as the engine makes it. */
static int approve(void *user, const apkg_plan *plan, const char *text) {
    job *j = user;
    (void)plan; (void)text;
    return !j->cancel;
}
/* The names of the list, one at a time, through the same call as
 * `apkg source-install NAME`. One that fails leaves the others. */
static apkg_status upgrade_all(job *j, const apkg_observer *observer,
                               apkg_result **last, apkg_error **first) {
    const char *p = j->common_names ? j->common_names : "";
    apkg_status code = APKG_OK;
    pm_msg *d = j->done;
    for (const char *q = p; *q; q++) if (*q == '\n') d->all_n++;
    while (*p) {
        char name[256];
        size_t n = strcspn(p, "\n");
        apkg_result *result = NULL;
        apkg_error *detail = NULL;
        apkg_status one;
        if (j->cancel) { d->all_stopped = 1; break; }
        if (n && n < sizeof name) {
            memcpy(name, p, n); name[n] = 0;
            one = apkg_client_source_install(j->root, name, 0, approve, j, observer, &result, &detail);
            if (one == APKG_OK) d->all_done++;
            else if (one == APKG_CANCELLED && j->cancel) { d->all_stopped = 1; apkg_error_free(detail); detail = NULL; }
            else {
                if (!d->all_failed++) {
                    snprintf(d->all_first, sizeof d->all_first, "%s", name);
                    code = one; *first = detail; detail = NULL;
                }
            }
            if (result && apkg_result_get(result)->outcome == APKG_NEEDS_RECOVERY) {
                apkg_result_free(*last); *last = result; result = NULL;
                apkg_error_free(detail);
                break;
            }
            apkg_result_free(result);
            apkg_error_free(detail);
        }
        p += n;
        if (*p) p++;
    }
    return code;
}
pkg_status pm_common_install(job *j, pkg_err *error) {
    apkg_result *result = NULL;
    apkg_error *detail = NULL;
    apkg_cancel *cancel = NULL;
    apkg_observer observer = {progress, j, NULL};
    apkg_status status;
    pkg_status legacy;
    int owns_cancel = j->common_cancel == NULL;
    cancel = j->common_cancel;
    if (owns_cancel && apkg_cancel_create(&cancel) != APKG_OK) {
        if (error) {
            memset(error, 0, sizeof *error);
            error->status = PKG_E_NOMEM;
            snprintf(error->summary, sizeof error->summary, "out of memory");
        }
        j->done->common_status = APKG_NOMEM;
        return PKG_E_NOMEM;
    }
    observer.cancel = cancel;
    if (j->cancel)
        apkg_cancel_request(cancel);
    if (j->kind == JOB_COMMON_ATTESTATION || j->kind == JOB_COMMON_SOURCE_LIST || j->kind == JOB_VERIFY) {
        char *text = NULL;
        status = j->cancel ? APKG_CANCELLED
                           : j->kind == JOB_VERIFY
                               ? apkg_client_verify(j->root, j->id, &observer, &text, &detail)
                           : j->kind == JOB_COMMON_SOURCE_LIST
                               ? apkg_client_source_list(j->root, &text, &detail)
                               : apkg_client_attestation(j->root, j->common_package,
                                                         &text, &detail);
        if (!status && !j->cancel) {
            size_t size = strlen(text) + 1;
            j->done->common_record = AllocVec(size, MEMF_PUBLIC);
            if (!j->done->common_record)
                status = APKG_NOMEM;
            else
                memcpy(j->done->common_record, text, size);
        }
        apkg_client_text_free(text);
        if (j->cancel) {
            FreeVec(j->done->common_record);
            j->done->common_record = NULL;
            status = APKG_CANCELLED;
        }
    } else if (j->kind == JOB_COMMON_RECOMPARE ||
               j->kind == JOB_COMMON_SOURCE_LOAD) {
        status =
            j->cancel ? APKG_CANCELLED
            : j->kind == JOB_COMMON_SOURCE_LOAD
                ? pm_common_source_load(j->root, j->common_package,
                                        &j->done->common_catalogue)
                : pm_common_catalogue_refresh(j->root, j->common_observation,
                                              &j->done->common_catalogue);
        if (j->cancel) {
            FreeVec(j->done->common_catalogue);
            j->done->common_catalogue = NULL;
            status = APKG_CANCELLED;
        }
    } else if (j->kind == JOB_COMMON_SOURCES_REFRESH) {
        /* id: one source, or "" for every enabled source. The report is
         * the window's record of what each source gave. */
        char *report = NULL;
        status = apkg_client_source_refresh(j->root, *j->id ? j->id : NULL, 0,
                                            &observer, &report, &detail);
        if (report) {
            size_t size = strlen(report) + 1;
            j->done->common_record = AllocVec(size, MEMF_PUBLIC);
            if (j->done->common_record) memcpy(j->done->common_record, report, size);
            else if (!status) status = APKG_NOMEM;
        }
        apkg_client_text_free(report);
    } else if (j->kind == JOB_COMMON_UPGRADE_ALL) {
        status = upgrade_all(j, &observer, &result, &detail);
    } else if (j->kind == JOB_COMMON_SOURCE_ADD) {
        status = apkg_client_source_add(j->root, j->id, j->common_package,
                                       j->common_pool, ask, j, &observer,
                                       &result, &detail);
    } else if (j->kind == JOB_COMMON_SOURCE_REMOVE) {
        status = apkg_client_source_remove(j->root, j->id, ask, j, &observer,
                                          &result, &detail);
    } else if (j->kind == JOB_COMMON_SOURCE_INSTALL) {
        /* id: the package name, from the root's own source list. */
        status = apkg_client_source_install(j->root, j->id, 0, ask, j,
                                            &observer, &result, &detail);
    } else if (j->kind == JOB_COMMON_SELF_UPDATE || j->kind == JOB_CHECK_RELEASE) {
        /* common_package: endpoint, common_pool: channel id, common_action:
         * 1 checks only. The report becomes the window's record. */
        char *report = NULL;
        int check_only = j->kind == JOB_CHECK_RELEASE || j->common_action == 1;
        status = apkg_client_self_update(
            j->root, j->common_package, j->common_pool, j->common_executable,
            check_only, ask, j, &observer, &report,
            check_only ? NULL : &result, &detail);
        if (report) {
            size_t size = strlen(report) + 1;
            j->done->common_record = AllocVec(size, MEMF_PUBLIC);
            if (j->done->common_record)
                memcpy(j->done->common_record, report, size);
            else if (!status)
                status = APKG_NOMEM;
        }
        apkg_client_text_free(report);
    } else if (j->kind == JOB_COMMON_DISCOVER) {
        apkg_channel *channel = NULL;
        apkg_snapshot *snapshot = NULL;
        apkg_source_config *saved = NULL;
        apkg_bytes previous={0},signature={0};
        status = apkg_client_channel_refresh(j->root, j->common_package,
                                             j->common_pool, 0, &observer,
                                             &snapshot, &channel, &detail);
        if(!status&&!j->cancel&&*j->common_profile){
            status=apkg_source_config_refresh(j->common_profile,j->common_package,
                &apkg_channel_get(channel)->id,snapshot,channel,&saved,&detail);
            if(!status){
                j->done->common_profile_saved=1;
                previous=apkg_source_config_get(saved)->previous_observation;
                signature=apkg_source_config_get(saved)->previous_signature;
            }
        }else if(!status&&!j->cancel&&j->common_observation&&
            !strcmp(j->common_package,j->common_observation->endpoint)&&
            !memcmp(apkg_channel_get(channel)->id.bytes,j->common_observation->channel.id.bytes,16)){
            previous=j->common_observation->observation;
            signature=j->common_observation->observation_signature;
        }
        if(!status&&(!j->cancel||j->done->common_profile_saved))
            status=pm_common_catalogue_copy_pair(channel,snapshot,j->common_package,
                previous,signature,&j->done->common_catalogue);
        if(j->cancel&&!j->done->common_profile_saved&&status==APKG_OK){
            FreeVec(j->done->common_catalogue);j->done->common_catalogue=NULL;
            status=APKG_CANCELLED;
        }
        apkg_source_config_free(saved);
        apkg_channel_free(channel);
        apkg_snapshot_free(snapshot);
    } else
        status =
            j->kind == JOB_RUN
                ? apkg_client_run(j->root, j->id, &detail)
                : apkg_client_apply((apkg_client_action)j->common_action,
                                    j->root, j->common_package, j->common_pool,
                                    ask, j, &observer, &result, &detail);
    if (status == APKG_CANCELLED && j->done->common_status == APKG_NOMEM)
        status = APKG_NOMEM;
    j->done->common_status = status;
    if (result) {
        const apkg_result_view *r = apkg_result_get(result);
        j->done->common_outcome = r->outcome;
        if (r->record.size && !j->done->common_record) {
            char *copy = AllocVec(r->record.size + 1, MEMF_PUBLIC);
            if (copy) {
                memcpy(copy, r->record.data, r->record.size);
                copy[r->record.size] = 0;
                j->done->common_record = copy;
            }
        }
    }
    legacy = status == APKG_OK          ? PKG_OK
             : status == APKG_CANCELLED ? PKG_E_CANCELLED
             : status == APKG_NOMEM     ? PKG_E_NOMEM
                                        : PKG_E_IO;
    if (error) {
        memset(error, 0, sizeof *error);
        error->status = legacy;
        if (detail) {
            /* As the Shell prints it, MESSAGE: SUBJECT, in two fields. */
            const apkg_error_view *v = apkg_error_get(detail);
            snprintf(error->summary, sizeof error->summary, "%.*s",
                     (int)v->message.size,
                     v->message.data ? v->message.data : "");
            snprintf(error->subject, sizeof error->subject, "%.*s",
                     (int)v->subject.size,
                     v->subject.data ? v->subject.data : "");
        } else if (status != APKG_OK)
            snprintf(error->summary, sizeof error->summary,
                     "signed installation refused (code %d)", (int)status);
    }
    apkg_error_free(detail);
    apkg_result_free(result);
    if (owns_cancel)
        apkg_cancel_free(cancel);
    return legacy;
}
#endif
