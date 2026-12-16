/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 John Knipper
 * Common signed-install path, running in the existing DOS Process worker. */
#ifdef APKG_FUSION
#include "apkg_client.h"
#include "job.h"
#include "pm_plan.h"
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
    snprintf(m->common_unit, sizeof m->common_unit, "%.*s", (int)event->unit.size,
             event->unit.data ? event->unit.data : "");
    snprintf(m->common_subject, sizeof m->common_subject, "%.*s", (int)event->subject.size,
             event->subject.data ? event->subject.data : "");
    snprintf(m->all_current, sizeof m->all_current, "%s", j->common_current);
    m->all_at = j->common_at;
    m->all_pass = j->common_pass;
    post(j, m);
    return j->cancel ? APKG_REQUEST_CANCEL : APKG_CONTINUE;
}
/* Update all, in two passes over the names, through the same call as
 * `apkg source-install NAME`. First each name's plan is made as the engine
 * makes it (its archives are fetched and checked then) and kept, not
 * carried out; the plans go to the window together, as one text, and the
 * user decides once. Recheck each item against its own approved selection
 * and the exact state left by earlier successful items. */
enum { UP_CURRENT, UP_UPDATED, UP_FAILED, UP_CHANGED, UP_NOT_REACHED };
typedef struct {
    apkg_digest digest, selection;
    int planned;
    pm_plan *shown;                 /* this item's plan as previewed */
    int outcome;                    /* UP_*, for the report */
    char why[120];
} upall_item;
static void why_of(upall_item *it, apkg_status one, const apkg_error *detail) {
    const apkg_error_view *v = detail ? apkg_error_get(detail) : NULL;
    if (v && v->message.size)
        snprintf(it->why, sizeof it->why, "%.*s", (int)v->message.size, v->message.data);
    else snprintf(it->why, sizeof it->why, "status %d", (int)one);
}
/* One part of the report: "LABEL: a, b (why), c". */
static void report_part(pm_msg *d, const upall_item *items, const char *names, int kind, const char *label) {
    const char *p;
    int at, first = 1;
    size_t k = strlen(d->all_report);
    for (p = names, at = 0; *p && at < d->all_n; at++) {
        size_t n = strcspn(p, "\n");
        if (items[at].outcome == kind && k + n + 8 < sizeof d->all_report) {
            k += (size_t)snprintf(d->all_report + k, sizeof d->all_report - k, "%s%s%.*s",
                                  first ? (k ? "; " : "") : ", ", first ? label : "", (int)n, p);
            if (items[at].why[0] && k < sizeof d->all_report)
                k += (size_t)snprintf(d->all_report + k, sizeof d->all_report - k, " (%s)", items[at].why);
            first = 0;
        }
        if (k >= sizeof d->all_report) { d->all_report[sizeof d->all_report - 1] = 0; return; }
        p += n;
        if (*p) p++;
    }
}
typedef struct {
    upall_item *item;
    apkg_digest baseline;
    int started;
    apkg_status error;
    job *j;
    char *text;
    size_t len, cap;
} upall_text;
static int upall_add(upall_text *t, const char *a, const char *b, const char *c) {
    size_t need = strlen(a) + strlen(b) + strlen(c) + 1;
    if (t->len + need > t->cap) {
        size_t cap = (t->cap ? t->cap * 2 : 8192) + need;
        char *more = AllocVec(cap, MEMF_PUBLIC);
        if (!more) return -1;
        if (t->text) { memcpy(more, t->text, t->len + 1); FreeVec(t->text); }
        else more[0] = 0;
        t->text = more; t->cap = cap;
    }
    snprintf(t->text + t->len, t->cap - t->len, "%s%s%s", a, b, c);
    t->len += need - 1;
    return 0;
}
static int keep_plan(void *user, const apkg_plan *plan, const char *text) {
    upall_text *t = user;
    apkg_source_proposal proposal;
    t->error = apkg_client_source_proposal(plan, &proposal);
    if (t->error) return 0;
    if (t->started && memcmp(t->baseline.bytes, proposal.before.bytes, 32)) {
        t->error = APKG_STALE;
        return 0;
    }
    t->baseline = proposal.before;
    t->started = 1;
    if (upall_add(t, PM_PLAN_SECTION_OPEN, t->j->common_current, PM_PLAN_SECTION_CLOSE "\n") ||
        upall_add(t, text, strlen(text) && text[strlen(text) - 1] == '\n' ? "" : "\n", "")) {
        t->error = APKG_NOMEM;
        return 0;
    }
    FreeVec(t->item->shown);
    if (!(t->item->shown = AllocVec(sizeof *t->item->shown, MEMF_ANY | MEMF_CLEAR))) {
        t->error = APKG_NOMEM;
        return 0;
    }
    pm_plan_parse(text, t->item->shown);
    t->item->planned = 1;
    t->item->digest = apkg_plan_get(plan)->plan_digest;
    t->item->selection = proposal.selection;
    return 0;
}
typedef struct {
    job *j;
    const upall_item *item;
    apkg_digest expected, after;
    int advanced, changed;
} upall_check;
/* After an earlier item of the batch was committed, a package this item
 * shared with it (a common dependency) is in place already and leaves the
 * new plan. The rest must be what was shown for this item: every package
 * that changes, with the version and revision shown, from a source the
 * preview named. */
static int narrowed(const pm_plan *shown, const char *text) {
    pm_plan *now = AllocVec(sizeof *now, MEMF_ANY | MEMF_CLEAR);
    int ok, i, j;
    if (!now) return 0;
    ok = shown && !shown->overflow && pm_plan_parse(text, now) == 0 && !now->overflow &&
         !pm_plan_unshown(now, shown);
    for (i = 0; ok && i < now->nchannels; i++) {
        for (j = 0; j < shown->nchannels && strcmp(shown->channels[j], now->channels[i]); j++) ;
        ok = j < shown->nchannels;
    }
    FreeVec(now);
    return ok;
}
static int approve_shown(void *user, const apkg_plan *plan, const char *text) {
    upall_check *c = user;
    apkg_source_proposal proposal;
    if (apkg_client_source_proposal(plan, &proposal) ||
        memcmp(c->expected.bytes, proposal.before.bytes, 32) ||
        (memcmp(c->item->selection.bytes, proposal.selection.bytes, 32) &&
         !(c->advanced && narrowed(c->item->shown, text))) ||
        (!c->advanced && memcmp(c->item->digest.bytes, apkg_plan_get(plan)->plan_digest.bytes, 32))) {
        c->changed = 1;
        return 0;
    }
    c->after = proposal.after;
    return !c->j->cancel;
}
static apkg_status upgrade_all(job *j, const apkg_observer *observer,
                               apkg_result **last, apkg_error **first) {
    const char *names = j->common_names ? j->common_names : "", *p;
    apkg_status code = APKG_OK, failure = APKG_OK;
    pm_msg *d = j->done;
    upall_text t = {0};
    upall_item *items;
    apkg_digest expected;
    int at, advanced = 0, carried_out = 0;
    t.j = j;
    for (p = names; *p; p++) if (*p == '\n') d->all_n++;
    if (p != names && p[-1] != '\n') d->all_n++;
    if (!d->all_n) return APKG_OK;
    if ((size_t)d->all_n > 0xffffffffu / sizeof *items) return APKG_LIMIT;
    items = AllocVec((size_t)d->all_n * sizeof *items, MEMF_ANY | MEMF_CLEAR);
    if (!items) return APKG_NOMEM;
    j->common_pass = 1;
    for (p = names, at = 0; !code && *p && !j->cancel; at++) {
        size_t n = strcspn(p, "\n");
        if (n && n < sizeof j->common_current) {
            apkg_result *result = NULL;
            apkg_error *detail = NULL;
            apkg_status one;
            memcpy(j->common_current, p, n); j->common_current[n] = 0;
            j->common_at = at + 1;
            t.item = &items[at];
            one = apkg_client_source_install(j->root, j->common_current, 0, keep_plan, &t, observer, &result, &detail);
            code = t.error;
            if (!code && !items[at].planned && one != APKG_OK && !(one == APKG_CANCELLED && j->cancel)) {
                /* Refused before a plan: said in the list, as the Shell says it. */
                char line[600];
                const apkg_error_view *v = detail ? apkg_error_get(detail) : NULL;
                if (v && v->message.size)
                    snprintf(line, sizeof line, "%.*s%s%.*s", (int)v->message.size, v->message.data,
                             v->subject.size ? ": " : "", (int)v->subject.size, v->subject.data ? v->subject.data : "");
                else snprintf(line, sizeof line, "refused (status %d)", (int)one);
                if (upall_add(&t, PM_PLAN_SECTION_OPEN, j->common_current, PM_PLAN_REFUSED PM_PLAN_SECTION_CLOSE "\n") ||
                    upall_add(&t, line, "\n", "")) code = APKG_NOMEM;
                items[at].outcome = UP_FAILED;
                why_of(&items[at], one, detail);
                if (!d->all_failed++) {
                    snprintf(d->all_first, sizeof d->all_first, "%s", j->common_current);
                    failure = one; *first = detail; detail = NULL;
                }
            }
            apkg_result_free(result);
            apkg_error_free(detail);
        }
        p += n;
        if (*p) p++;
    }
    j->common_current[0] = 0;
    if (j->cancel) { d->all_stopped = 1; code = APKG_CANCELLED; }
    if (!code && t.text) {
        /* The window's decision, on the plans together. */
        if (!ask(j, NULL, t.text)) code = APKG_CANCELLED;
    }
    FreeVec(t.text);
    expected = t.baseline;
    j->common_pass = 2;
    carried_out = !code;
    for (p = names, at = 0; !code && *p; at++) {
        size_t n = strcspn(p, "\n");
        if (j->cancel) { d->all_stopped = 1; break; }
        if (n && n < sizeof j->common_current && items[at].planned) {
            items[at].outcome = UP_NOT_REACHED;
            apkg_result *result = NULL;
            apkg_error *detail = NULL;
            upall_check check = {0};
            apkg_status one;
            memcpy(j->common_current, p, n); j->common_current[n] = 0;
            j->common_at = at + 1;
            check.j = j; check.item = &items[at];
            check.expected = expected; check.advanced = advanced;
            one = apkg_client_source_install(j->root, j->common_current, 0, approve_shown, &check, observer, &result, &detail);
            if (one == APKG_OK) {
                if (result && apkg_result_get(result)->outcome == APKG_COMMITTED) {
                    expected = check.after;
                    advanced = 1;
                }
                d->all_done++;
                items[at].outcome = UP_UPDATED;
            }
            else if (one == APKG_CANCELLED && j->cancel) { d->all_stopped = 1; apkg_error_free(detail); detail = NULL; }
            else {
                items[at].outcome = one == APKG_CANCELLED && check.changed ? UP_CHANGED : UP_FAILED;
                if (items[at].outcome == UP_FAILED) why_of(&items[at], one, detail);
                if (one == APKG_CANCELLED && check.changed) {
                    /* Not the plan the user accepted: refused, not cancelled. */
                    apkg_error_free(detail); detail = NULL;
                    one = APKG_STALE;
                    if (snprintf(d->note, sizeof d->note, "the plan of %.120s changed since it was shown; it was not carried out",
                                 j->common_current) >= (int)sizeof d->note)
                        d->note[sizeof d->note - 1] = 0;
                }
                if (!d->all_failed++) {
                    snprintf(d->all_first, sizeof d->all_first, "%s", j->common_current);
                    failure = one; *first = detail; detail = NULL;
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
    /* The first failure is the job's status; a list where some succeeded is
       still reported as a whole by the counts. */
    if (code == APKG_CANCELLED && !d->all_stopped) d->all_stopped = 1;
    j->common_current[0] = 0;
    /* Planned items the second pass never reached, after a stop; after a
       decline nothing was meant to be carried out. */
    for (at = 0; at < d->all_n; at++)
        if (items[at].planned && items[at].outcome == UP_CURRENT && carried_out && d->all_stopped)
            items[at].outcome = UP_NOT_REACHED;
    d->all_report[0] = 0;
    report_part(d, items, names, UP_UPDATED, "updated: ");
    report_part(d, items, names, UP_FAILED, "not updated, try again: ");
    report_part(d, items, names, UP_CHANGED, "changed since it was shown, run Update all again to confirm: ");
    report_part(d, items, names, UP_NOT_REACHED, "not reached after the stop: ");
    for (at = 0; at < d->all_n; at++) FreeVec(items[at].shown);
    FreeVec(items);
    return code ? code : failure;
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
