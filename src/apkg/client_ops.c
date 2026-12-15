/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 John Knipper */
#define _POSIX_C_SOURCE 200809L
#include "apkg_client.h"
#include "internal.h"
#include "pkg_fs.h"
#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
static apkg_status open_root(const char *root, apkg_mode mode,
                             const char *store, apkg_ctx **c, apkg_error **e) {
    apkg_open_options o = {0};
    if (!root)
        return APKG_INVALID;
    o.contract_version = APKG_CONTRACT_VERSION;
    o.struct_size = sizeof o;
    ak_client_store(&o, store);
    o.mode = mode;
    o.root.data = root;
    o.root.size = strlen(root);
    return apkg_open(&o, c, e);
}
static apkg_status read_package(apkg_ctx *c, const char *dir,
                                const apkg_observer *observer,
                                apkg_package **out, apkg_error **e) {
    return ak_package_source(c, dir, observer, out, e);
}
static int compare_package(const void *a, const void *b) {
    const apkg_package *x = *(apkg_package *const *)a,
                       *y = *(apkg_package *const *)b;
    int cmp = strcmp(x->name, y->name);
    if (!cmp)
        cmp = strcmp(x->version, y->version);
    if (!cmp)
        cmp = memcmp(x->digest.bytes, y->digest.bytes, 32);
    return cmp;
}
static apkg_status read_adoptions(apkg_ctx *c, const char *path,
                                  const apkg_observer *observer, ak_json *j,
                                  apkg_adoption_input *inputs,
                                  apkg_package **packages, size_t *count,
                                  apkg_error **error) {
    unsigned char *bytes = NULL;
    size_t size = 0;
    *count = 0;
    if (ak_read(path, &bytes, &size, c->object_max))
        return errno == ENOMEM ? APKG_NOMEM : APKG_IO;
    int parsed = ak_json_parse(bytes, size, j);
    free(bytes);
    if (parsed)
        return parsed == -2 ? APKG_NOMEM : APKG_INVALID;
    int b = ak_member(j, 0, "body"), a = ak_member(j, b, "packages");
    if (!ak_object(j, "adoption-set") ||
        !ak_fields(j, b, (const char *const[]){"packages"}, 1) || a < 0 ||
        j->tokens[a].type != '[')
        return APKG_INVALID;
    for (size_t i = a + 1; i < j->tokens[a].next; i = j->tokens[i].next) {
        char artifact[AK_PATH];
        int e = ak_member(j, i, "evidence");
        if (*count == 128)
            return APKG_LIMIT;
        int descriptor = ak_member(j, i, "descriptor");
        apkg_status code;
        if (descriptor >= 0) {
            /* A package of a migrated classic installation: no artifact
             * exists for it. The row carries the unsigned descriptor, which
             * is accepted in that one form only. */
            if (!ak_fields(j, i,
                           (const char *const[]){"descriptor", "evidence"},
                           2) ||
                e < 0 || j->tokens[descriptor].type != '{')
                return APKG_INVALID;
            code = ak_unsigned_package(
                c,
                (apkg_bytes){(const unsigned char *)j->text +
                                 j->tokens[descriptor].start,
                             j->tokens[descriptor].end -
                                 j->tokens[descriptor].start},
                &packages[*count]);
            if (code)
                return code;
            inputs[*count].package = packages[*count];
            inputs[*count].evidence = (apkg_bytes){
                (const unsigned char *)j->text + j->tokens[e].start,
                j->tokens[e].end - j->tokens[e].start};
            (*count)++;
            continue;
        }
        if (!ak_fields(j, i, (const char *const[]){"artifact", "evidence"},
                       2) ||
            ak_string(j, ak_member(j, i, "artifact"), artifact,
                      sizeof artifact) ||
            !*artifact || e < 0)
            return APKG_INVALID;
        code = read_package(c, artifact, observer, &packages[*count], error);
        if (code)
            return code;
        inputs[*count].package = packages[*count];
        inputs[*count].evidence =
            (apkg_bytes){(const unsigned char *)j->text + j->tokens[e].start,
                         j->tokens[e].end - j->tokens[e].start};
        (*count)++;
    }
    return *count ? APKG_OK : APKG_INVALID;
}
apkg_status ak_client_apply(int, const char *, const char *, const char *, int,
                            const char *, ak_confirm_fn, void *,
                            const apkg_observer *,
                            apkg_result **, apkg_error **);
apkg_status apkg_client_apply(apkg_client_action action, const char *root,
                              const char *arg, const char *pool,
                              apkg_confirm_fn confirm, void *user,
                              const apkg_observer *observer, apkg_result **out,
                              apkg_error **e) {
    return ak_client_apply(action, root, arg, pool, 0, NULL, confirm, user,
                           observer, out, e);
}
apkg_status ak_client_apply(int action, const char *root, const char *arg,
                            const char *pool, int takeover, const char *store,
                            apkg_confirm_fn confirm, void *user,
                            const apkg_observer *observer, apkg_result **out,
                            apkg_error **e) {
    apkg_ctx *c = NULL;
    apkg_snapshot *snapshot = NULL;
    apkg_package *package = NULL, *candidates[128] = {0};
    apkg_adoption_input adoptions[128];
    ak_json adoption_set = {0};
    apkg_plan *p = NULL;
    apkg_approval *a = NULL;
    char *text = NULL;
    unsigned char *evidence = NULL;
    size_t evidence_size = 0;
    apkg_status code;
    size_t n = 0, i;
    DIR *dir = NULL;
    if (e)
        *e = NULL;
    if (!out)
        return APKG_INVALID;
    *out = NULL;
    if (takeover != 0 && takeover != 1)
        return APKG_INVALID;
    if (action == APKG_CLIENT_CHANNEL_ACCEPT)
        return apkg_client_channel_accept(root, arg, pool, confirm, user,
                                          observer, out, e);
    if (action == APKG_CLIENT_CHANNEL)
        return ak_client_channel_apply(root, arg, pool, 0, takeover, store,
                                       confirm, user, observer, out, e);
    if (action == APKG_CLIENT_INSTALL)
        return ak_client_install(root, arg, takeover, store, confirm, user,
                                 observer, out, e);
    if (action < APKG_CLIENT_REMOVE ||
        (action > APKG_CLIENT_RECOVER && action != APKG_CLIENT_ADOPT &&
         action != APKG_CLIENT_ADOPT_SET && action != APKG_CLIENT_POLICY &&
         action != APKG_CLIENT_ROLLBACK_LAST) ||
        !arg || !confirm)
        return APKG_INVALID;
    if (action == APKG_CLIENT_ADOPT && (!pool || !*pool))
        return APKG_INVALID;
    if (action == APKG_CLIENT_ROLLBACK_LAST && !*arg)
        return APKG_INVALID;
    code = open_root(root, APKG_WRITE, store, &c, e);
    if (code)
        goto done;
    apkg_plan_system_takeover(c, takeover);
    if (action == APKG_CLIENT_RECOVER) {
        code = apkg_recover(c, observer, out, e);
        goto done;
    }
    code = apkg_snapshot_read(c, &snapshot, e);
    if (code)
        goto done;
    apkg_text argument = {arg, strlen(arg)};
    if (action == APKG_CLIENT_ADOPT_SET) {
        code = read_adoptions(c, arg, observer, &adoption_set, adoptions,
                              candidates, &n, e);
        if (!code)
            code = apkg_plan_adopt_many(c, snapshot, adoptions, n, &p, e);
    } else if (action == APKG_CLIENT_POLICY) {
        if (ak_read(arg, &evidence, &evidence_size, c->object_max))
            code = errno == ENOMEM ? APKG_NOMEM : APKG_IO;
        else
            code = apkg_plan_policy(c, snapshot,
                                    (apkg_bytes){evidence, evidence_size}, &p,
                                    e);
    } else if (action == APKG_CLIENT_REMOVE)
        code = apkg_plan_remove(c, snapshot, argument, &p, e);
    else if (action == APKG_CLIENT_REPAIR)
        code = apkg_plan_repair(c, snapshot, argument, &p, e);
    else if (action == APKG_CLIENT_ROLLBACK)
        code = apkg_plan_rollback(c, snapshot, argument, &p, e);
    else if (action == APKG_CLIENT_ROLLBACK_LAST) {
        if (!strcmp(arg, "-")) argument = (apkg_text){NULL, 0};
        code = apkg_plan_rollback_last(c, snapshot, argument, &p, e);
    }
    else {
        code = read_package(c, arg, observer, &package, e);
        if (code)
            goto done;
        if (action == APKG_CLIENT_ADOPT) {
            if (!pool ||
                ak_read(pool, &evidence, &evidence_size, c->object_max))
                code = errno == ENOMEM ? APKG_NOMEM : APKG_IO;
            else
                code = apkg_plan_adopt(c, snapshot, package,
                                       (apkg_bytes){evidence, evidence_size},
                                       &p, e);
        } else if (action == APKG_CLIENT_UPGRADE)
            code = apkg_plan_upgrade(c, snapshot, package, &p, e);
        else {
            if (pool && *pool) {
                struct dirent *entry;
                dir = opendir(pool);
                if (!dir) {
                    code = APKG_IO;
                    goto done;
                }
                errno = 0;
                while ((entry = readdir(dir))) {
                    char child[AK_PATH];
                    struct stat st;
                    if (!strcmp(entry->d_name, ".") ||
                        !strcmp(entry->d_name, ".."))
                        continue;
                    if (n == 128) {
                        code = APKG_LIMIT;
                        goto done;
                    }
                    if (ak_path(child, pool, entry->d_name) ||
                        lstat(child, &st) ||
                        (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode))) {
                        code = APKG_UNSUPPORTED;
                        goto done;
                    }
                    code = read_package(c, child, observer, &candidates[n], e);
                    if (code)
                        goto done;
                    n++;
                    errno = 0;
                }
                if (errno) {
                    code = APKG_IO;
                    goto done;
                }
                closedir(dir);
                dir = NULL;
                if (n > 1)
                    qsort(candidates, n, sizeof *candidates, compare_package);
            }
            code = apkg_plan_resolve(c, snapshot, &package, 1, candidates, n, 0,
                                     &p, e);
        }
    }
    if (code)
        goto done;
    code = apkg_plan_format(p, &text);
    if (code)
        goto done;
    if (!confirm(user, p, text)) {
        code = APKG_CANCELLED;
        goto done;
    }
    code = apkg_plan_approve(c, p, &p->view.plan_digest, &a, e);
    if (!code)
        code = apkg_execute(c, p, a, observer, out, e);
done:
    if (dir)
        closedir(dir);
    for (i = 0; i < n; i++)
        apkg_package_free(candidates[i]);
    apkg_package_free(package);
    apkg_plan_free(p);
    apkg_approval_free(a);
    free(text);
    free(evidence);
    ak_json_free(&adoption_set);
    apkg_snapshot_free(snapshot);
    apkg_close(c);
    return code;
}
apkg_status apkg_client_query(const char *root, const char *match, char **out,
                              apkg_error **e) {
    apkg_ctx *c = NULL;
    apkg_snapshot *s = NULL;
    apkg_status code;
    ak_buf b = {0};
    size_t i;
    if (e)
        *e = NULL;
    if (!out)
        return APKG_INVALID;
    *out = NULL;
    code = open_root(root, APKG_READ, NULL, &c, e);
    if (code)
        goto done;
    code = apkg_snapshot_read(c, &s, e);
    if (code)
        goto done;
    b.max = c->object_max;
    ak_buf_add(&b, "Root: %s\nState: %d\n", c->root, s->view.state);
    if (s->view.state != APKG_ROOT_READY) {
        ak_buf_add(&b, "%.*s\n", (int)s->view.diagnostic.size,
                   s->view.diagnostic.data ? s->view.diagnostic.data : "");
    }
    for (i = 0; i < s->nrows; i++) {
        const apkg_installed_view *r = &s->rows[i];
        if (match && *match && !strstr(r->name.value.data, match))
            continue;
        ak_buf_add(&b,
                   "\n%s %s revision %" PRIu64
                   "\nAuthority: %s\nTarget: %s\nReason: %s\nSignature/trust: "
                   "%s\nReview/runtime "
                   "qualification: unknown\n",
                   r->name.value.data, r->version.value.data, r->revision.value,
                   ak_authority_reserved(r->authority.value.data)
                       ? "none (migrated from the classic client)"
                       : r->authority.value.data,
                   r->target.value.data,
                   r->reason == APKG_REASON_DEPENDENCY       ? "dependency"
                   : r->reason == APKG_REASON_RECOMMENDATION ? "recommendation"
                                                             : "explicit",
                   ak_authority_reserved(r->authority.value.data)
                       ? "no signature; not authenticated"
                       : "not reverified by this read-only query");
    }
    code = b.bad;
    if (!code) {
        *out = b.data;
        b.data = NULL;
    }
done:
    free(b.data);
    apkg_snapshot_free(s);
    apkg_close(c);
    return code;
}
apkg_status ak_changes_format(const apkg_plan *p, char **out) {
    ak_json changes = {0}, state = {0};
    ak_buf b = {0};
    size_t i, k;
    char digest[65];
    int arr;
    *out = NULL;
    b.max = AK_MAX;
    if (ak_json_parse(p->changes, strlen(p->changes), &changes) ||
        ak_json_parse(p->root_record, strlen(p->root_record), &state)) {
        ak_json_free(&changes);
        ak_json_free(&state);
        return errno == ENOMEM ? APKG_NOMEM : APKG_INVALID;
    }
    const char *action = p->view.kind == APKG_PLAN_ADOPT
                             ? "Adopt existing bundle"
                         : p->view.kind == APKG_PLAN_REMOVE   ? "Remove"
                         : p->view.kind == APKG_PLAN_REPAIR   ? "Repair"
                         : p->view.kind == APKG_PLAN_UPGRADE  ? "Upgrade"
                         : p->view.kind == APKG_PLAN_ROLLBACK ? "Rollback"
                         : p->view.kind == APKG_PLAN_CHANNEL_ACCEPT
                             ? "Accept channel replay floor"
                         : p->view.kind == APKG_PLAN_POLICY
                             ? "Change trust policy"
                         : p->view.kind == APKG_PLAN_SOURCES
                             ? "Change source list"
                         : p->view.kind == APKG_PLAN_ROOT_RENEW
                             ? "Renew root identity"
                             : "Resolve/install";
    ak_tohex(p->view.plan_digest.bytes, 32, digest);
    ak_buf_add(&b, "%s\nRoot folder: %s\nApproved plan: %s\n", action, p->root,
               digest);
    if (p->view.kind == APKG_PLAN_ROLLBACK)
        ak_buf_add(&b, "Scope: undo the whole retained package transaction; "
                       "all package changes listed below are included.\n");
    if (p->origins) {
        ak_json origins = {0};
        int parsed = ak_json_parse(p->origins, strlen(p->origins), &origins);
        if (parsed) {
            ak_json_free(&changes);
            ak_json_free(&state);
            free(b.data);
            return parsed == -2 ? APKG_NOMEM : APKG_INVALID;
        }
        for (size_t source = 1; source < origins.tokens[0].next;
             source = origins.tokens[source].next) {
            char id[33], signer[65], sha[65];
            uint64_t sequence;
            ak_string(&origins, ak_member(&origins, (int)source, "id"), id,
                      sizeof id);
            ak_string(&origins, ak_member(&origins, (int)source, "signer"),
                      signer, sizeof signer);
            ak_string(&origins,
                      ak_member(&origins, (int)source, "snapshot_sha256"), sha,
                      sizeof sha);
            ak_u64(&origins, ak_member(&origins, (int)source, "sequence"),
                   &sequence);
            ak_buf_add(&b,
                       "\nChannel: %s\nChannel signing key: %s\nSnapshot "
                       "SHA-256: %s\nRecord replay floor at commit: %" PRIu64
                       "\n",
                       id, signer, sha, sequence);
        }
        ak_json_free(&origins);
    }
    {
        apkg_status code = ak_system_format(p->requirements, &b);
        if (code) {
            ak_json_free(&changes);
            ak_json_free(&state);
            free(b.data);
            return code;
        }
    }
    int qualifications = ak_member(&state, ak_member(&state, 0, "body"),
                                   "qualification_records");
    if (qualifications >= 0 && !ak_empty(&state, qualifications)) {
        ak_buf_add(&b, "\nRetain accepted signed observations; current "
                       "approval/freshness are not asserted:\n");
        for (size_t q = (size_t)qualifications + 1;
             q < state.tokens[qualifications].next; q = state.tokens[q].next) {
            int record = ak_member(&state, (int)q, "record"),
                body = ak_member(&state, record, "body");
            char issuer[33], kind[16], result[16], descriptor[65], target[32];
            uint64_t sequence;
            ak_string(&state, ak_member(&state, body, "issuer"), issuer,
                      sizeof issuer);
            ak_string(&state, ak_member(&state, body, "kind"), kind,
                      sizeof kind);
            ak_string(&state, ak_member(&state, body, "result"), result,
                      sizeof result);
            ak_string(&state, ak_member(&state, body, "descriptor_sha256"),
                      descriptor, sizeof descriptor);
            ak_string(&state, ak_member(&state, body, "target"), target,
                      sizeof target);
            ak_u64(&state, ak_member(&state, body, "sequence"), &sequence);
            ak_buf_add(&b,
                       "Issuer: %s; kind: %s; result: %s; sequence: %llu; "
                       "target: %s; descriptor: %s\n",
                       issuer, kind, result, (unsigned long long)sequence,
                       target, descriptor);
        }
    }
    if (p->view.kind == APKG_PLAN_SOURCES) {
        apkg_status delta =
            ak_sources_delta(p->before_state, p->root_record, &b);
        if (delta) {
            ak_json_free(&changes);
            ak_json_free(&state);
            free(b.data);
            return delta;
        }
        goto finish;
    }
    if (p->view.kind == APKG_PLAN_ROOT_RENEW) {
        char was[33], next[33];
        ak_json before = {0};
        int parsed = ak_json_parse(p->before_state, strlen(p->before_state),
                                   &before);
        if (parsed) {
            ak_json_free(&changes);
            ak_json_free(&state);
            free(b.data);
            return parsed == -2 ? APKG_NOMEM : APKG_INVALID;
        }
        ak_string(&before, ak_member(&before, ak_member(&before, 0, "body"),
                                     "root_id"),
                  was, sizeof was);
        ak_json_free(&before);
        ak_string(&state, ak_member(&state, ak_member(&state, 0, "body"),
                                    "root_id"),
                  next, sizeof next);
        ak_buf_add(&b,
                   "Root identity: %s\nNew root identity: %s\nInstalled "
                   "packages, trust policy, channel floors, retained "
                   "observations and the source list are unchanged.\n",
                   was, next);
        goto finish;
    }
    if (p->view.kind == APKG_PLAN_POLICY) {
        apkg_status delta = ak_policy_delta(p->before_state, p->root_record, &b);
        if (delta) {
            ak_json_free(&changes);
            ak_json_free(&state);
            free(b.data);
            return delta;
        }
        ak_buf_add(&b, "Installed packages, channel floors and retained "
                       "observations are unchanged. Rollback of earlier "
                       "history refuses once the policy differs.\n");
        goto finish;
    }
    if (p->view.kind == APKG_PLAN_CHANNEL_ACCEPT) {
        arr = ak_member(&state, ak_member(&state, 0, "body"), "channel_heads");
        for (i = (size_t)arr + 1; i < state.tokens[arr].next;
             i = state.tokens[i].next) {
            char id[33], sha[65];
            uint64_t sequence;
            ak_string(&state, ak_member(&state, (int)i, "id"), id, sizeof id);
            ak_string(&state, ak_member(&state, (int)i, "snapshot_sha256"), sha,
                      sizeof sha);
            ak_u64(&state, ak_member(&state, (int)i, "sequence"), &sequence);
            ak_buf_add(&b,
                       "Channel: %s\nAccepted sequence: %" PRIu64
                       "\nSnapshot SHA-256: %s\n",
                       id, sequence, sha);
        }
        goto finish;
    }
    if (p->view.kind == APKG_PLAN_ADOPT)
        ak_buf_add(&b, "Adoption: keep the entire observed bundle; register "
                       "ownership only.\n"
                       "A signature, where one is stated below, authenticates "
                       "the supplied artifact. Original legacy "
                       "authentication: unknown.\n");
    arr = ak_member(&state, ak_member(&state, 0, "body"), "installed");
    for (i = (size_t)arr + 1; i < state.tokens[arr].next;
         i = state.tokens[i].next) {
        char name[256], authority[33], key[65], version[256], target[32];
        int body = ak_member(&state, ak_member(&state, (int)i, "descriptor"),
                             "body"),
            sig = ak_member(&state, (int)i, "signature");
        uint64_t revision;
        ak_string(&state, ak_member(&state, body, "name"), name, sizeof name);
        ak_string(&state, ak_member(&state, body, "authority"), authority,
                  sizeof authority);
        int unsigned_entry = ak_entry_unsigned(&state, (int)i);
        if (!unsigned_entry)
            ak_string(&state, ak_member(&state, sig, "public_key"), key,
                      sizeof key);
        ak_string(&state, ak_member(&state, body, "version"), version,
                  sizeof version);
        ak_string(&state, ak_member(&state, body, "target"), target,
                  sizeof target);
        ak_u64(&state, ak_member(&state, body, "revision"), &revision);
        int ad = ak_member(&state, (int)i, "adoption");
        if (ad >= 0) {
            char *record = ak_slice(&state, ad);
            if (!record) {
                b.bad = APKG_NOMEM;
                break;
            }
            ak_buf_add(&b,
                       "\nOwnership adoption evidence (local, original "
                       "authentication unknown): %s\n",
                       record);
            free(record);
        }
        if (unsigned_entry)
            ak_buf_add(&b,
                       "\nSelected: %s %s revision %" PRIu64
                       "\nPublisher: none\nTarget: %s\nSignature: none "
                       "(migrated from the classic client, not "
                       "authenticated)\n",
                       name, version, revision, target);
        else
            ak_buf_add(&b,
                       "\nSelected: %s %s revision %" PRIu64
                       "\nPublisher: %s\nTarget: %s\nSignature: verified, "
                       "authorized key %s\n",
                       name, version, revision, authority, target, key);
    }
    ak_buf_add(&b, "\nReview/runtime qualification: no independent "
                   "qualification asserted\n");
    for (i = 1; i < changes.tokens[0].next; i = changes.tokens[i].next) {
        char name[256];
        ak_json before = {0}, next = {0};
        char *a = ak_slice(&changes, ak_member(&changes, (int)i, "before")),
             *n = ak_slice(&changes, ak_member(&changes, (int)i, "next"));
        ak_string(&changes, ak_member(&changes, (int)i, "name"), name,
                  sizeof name);
        if (!a || !n || ak_json_parse(a, strlen(a), &before) ||
            ak_json_parse(n, strlen(n), &next)) {
            free(a);
            free(n);
            ak_json_free(&before);
            ak_json_free(&next);
            b.bad = APKG_NOMEM;
            break;
        }
        ak_buf_add(&b, "\nPackage folder: %s\n", name);
        int passes;
        for (passes = 0; passes < 2; passes++) {
            const ak_json *j = passes ? &before : &next;
            int files = ak_member(j, 0, "files");
            if (files < 0)
                continue;
            for (k = (size_t)files + 1; k < j->tokens[files].next;
                 k = j->tokens[k].next) {
                char path[AK_PATH], sha[65], mode[24], size[24];
                ak_string(j, ak_member(j, (int)k, "path"), path, sizeof path);
                int other = ak_tree_find(passes ? &next : &before, path);
                if (passes && other >= 0)
                    continue;
                const char *effect = passes      ? "Remove"
                                     : other < 0 ? "Create"
                                                 : "Replace";
                if (!passes && other >= 0) {
                    int t = (int)k;
                    size_t len = j->tokens[t].end - j->tokens[t].start,
                           olen = before.tokens[other].end -
                                  before.tokens[other].start;
                    if (len == olen &&
                        !memcmp(j->text + j->tokens[t].start,
                                before.text + before.tokens[other].start, len))
                        effect = "Preserve";
                }
                ak_buf_add(&b, "%s %s/%s", effect, name, path);
                if (ak_equal(j, ak_member(j, (int)k, "type"), "file")) {
                    ak_string(j, ak_member(j, (int)k, "sha256"), sha,
                              sizeof sha);
                    ak_string(j, ak_member(j, (int)k, "mode"), mode,
                              sizeof mode);
                    ak_string(j, ak_member(j, (int)k, "size"), size,
                              sizeof size);
                    ak_buf_add(&b, "; %s bytes, mode %s, SHA-256 %s", size,
                               mode, sha);
                } else {
                    ak_string(j, ak_member(j, (int)k, "mode"), mode,
                              sizeof mode);
                    ak_buf_add(&b, " (directory, mode %s)", mode);
                }
                apkg_status metadata = ak_attributes_format(j, (int)k, &b);
                if (metadata)
                    b.bad = metadata;
                ak_buf_add(&b, "\n");
            }
        }
        free(a);
        free(n);
        ak_json_free(&before);
        ak_json_free(&next);
    }
    {
        apkg_status placed = ak_place_format(p, &b);
        if (placed && !b.bad)
            b.bad = placed;
    }
finish:
    ak_buf_add(&b, "\nCommit .apkg/state at generation %" PRIu64 "\n",
               p->view.generation + 1);
    apkg_status code = b.bad;
    if (!code) {
        *out = b.data;
        b.data = NULL;
    }
    free(b.data);
    ak_json_free(&changes);
    ak_json_free(&state);
    return code;
}
apkg_status apkg_client_folder(const char *root, const char *name, char **out,
                               apkg_error **e) {
    apkg_ctx *c = NULL;
    apkg_snapshot *s = NULL;
    apkg_status code;
    char path[AK_PATH];
    size_t i;
    if (e)
        *e = NULL;
    if (!out)
        return APKG_INVALID;
    *out = NULL;
    if (!name || !ak_valid_name(name))
        return APKG_INVALID;
    code = open_root(root, APKG_READ, NULL, &c, e);
    if (code)
        goto done;
    code = apkg_snapshot_read(c, &s, e);
    if (code)
        goto done;
    if (s->view.state != APKG_ROOT_READY) {
        code = s->view.state == APKG_ROOT_PENDING ? APKG_RECOVERY_REQUIRED
                                                  : APKG_POLICY;
        goto done;
    }
    size_t matches = 0;
    for (i = 0; i < s->nrows; i++)
        if (!strcmp(name, s->rows[i].name.value.data))
            matches++;
    if (matches != 1) {
        code = matches ? APKG_CONFLICT : APKG_NOT_FOUND;
        goto done;
    }
    {
        /* A system package has no folder of its own: its files are in the
         * root. */
        apkg_package *installed = NULL;
        int system = 0;
        for (i = 0; i < s->nrows; i++)
            if (!strcmp(name, s->rows[i].name.value.data)) {
                code = ak_verified_entry(c, s->records[i], &installed);
                if (code)
                    goto done;
                system = ak_package_system(installed);
                apkg_package_free(installed);
            }
        if (system) {
            *out = ak_copy(c->root, strlen(c->root));
            code = *out ? APKG_OK : APKG_NOMEM;
            goto done;
        }
    }
    if (ak_path(path, c->root, name) || pkg_fs_path_is_link(path) != 0) {
        code = APKG_INVALID;
        goto done;
    }
    {
        char canonical[AK_PATH];
        if (pkg_fs_canonical_dir(path, canonical, sizeof canonical) ||
            strcmp(canonical, path)) {
            code = APKG_IO;
            goto done;
        }
    }
    *out = ak_copy(path, strlen(path));
    code = *out ? APKG_OK : APKG_NOMEM;
done:
    apkg_snapshot_free(s);
    apkg_close(c);
    return code;
}
/* The installed package is a container; authoring may put the application
 * inside its named drawer. Select only a unique declared application record,
 * never an undeclared live file or the first result of a directory scan. */
static apkg_status launch_folder(const apkg_snapshot *snapshot,
                                 const char *name, const char *container,
                                 char **out, apkg_error **error) {
    apkg_inspection *inspection = NULL;
    ak_json descriptor = {0};
    char selected[AK_PATH] = "", path[AK_PATH], absolute[AK_PATH];
    size_t matches = 0, index = 0, applications = 0;
    apkg_status code = APKG_NOT_FOUND;
    *out = NULL;
    for (size_t i = 0; i < snapshot->nrows; i++)
        if (!strcmp(snapshot->rows[i].name.value.data, name)) {
            matches++;
            index = i;
        }
    if (matches != 1)
        return matches ? APKG_CONFLICT : APKG_NOT_FOUND;
    code = apkg_snapshot_inspect(snapshot, index, &inspection, error);
    if (code)
        goto done;
    const apkg_inspection_view *view = apkg_inspection_get(inspection);
    int parsed = ak_json_parse(view->descriptor.data, view->descriptor.size,
                               &descriptor);
    if (parsed) {
        code = parsed == -2 ? APKG_NOMEM : APKG_INVALID;
        goto done;
    }
    int body = ak_member(&descriptor, 0, "body");
    int files = ak_member(&descriptor, body, "files");
    if (files < 0 || descriptor.tokens[files].type != '[') {
        code = APKG_INVALID;
        goto done;
    }
    for (size_t i = (size_t)files + 1; i < descriptor.tokens[files].next;
         i = descriptor.tokens[i].next) {
        if (!ak_equal(&descriptor, ak_member(&descriptor, (int)i, "type"),
                       "file"))
            continue;
        if (ak_string(&descriptor, ak_member(&descriptor, (int)i, "path"),
                       path, sizeof path)) {
            code = APKG_LIMIT;
            goto done;
        }
        char *leaf = strrchr(path, '/');
        if (strcmp(leaf ? leaf + 1 : path, "application.json"))
            continue;
        if (++applications > 1) {
            code = ak_fail(error, APKG_CONFLICT,
                           "installed package declares multiple application roots",
                           name);
            goto done;
        }
        if (ak_path(absolute, container, path)) {
            code = APKG_LIMIT;
            goto done;
        }
        struct stat st;
        if (pkg_fs_path_is_link(absolute) != 0 || lstat(absolute, &st) ||
            !S_ISREG(st.st_mode)) {
            code = ak_fail(error, APKG_INVALID,
                           "declared application record is missing or linked", name);
            goto done;
        }
        if (leaf) {
            *leaf = 0;
            if (ak_path(selected, container, path)) {
                code = APKG_LIMIT;
                goto done;
            }
        } else
            strcpy(selected, container);
    }
    if (!applications) {
        code = ak_fail(error, APKG_NOT_FOUND,
                       "installed package declares no application.json", name);
        goto done;
    }
    if (pkg_fs_canonical_dir(selected, absolute, sizeof absolute) ||
        strcmp(selected, absolute)) {
        code = ak_fail(error, APKG_INVALID,
                       "application folder is missing or contains a link", name);
        goto done;
    }
    *out = ak_copy(selected, strlen(selected));
    code = *out ? APKG_OK : APKG_NOMEM;
done:
    ak_json_free(&descriptor);
    apkg_inspection_free(inspection);
    return code;
}
apkg_status apkg_client_run(const char *root, const char *name,
                            apkg_error **e) {
    char *folder = NULL, *application = NULL;
    apkg_ctx *c = NULL;
    apkg_snapshot *s = NULL;
    apkg_status code = apkg_client_folder(root, name, &folder, e);
    if (code)
        return code;
    code = open_root(root, APKG_READ, NULL, &c, e);
    if (!code)
        code = apkg_snapshot_read(c, &s, e);
    if (!code && s->view.state != APKG_ROOT_READY)
        code = APKG_RECOVERY_REQUIRED;
    if (!code)
        code = launch_folder(s, name, folder, &application, e);
    if (!code)
        code = apkg_bundle_run(application, s->target, e);
    apkg_snapshot_free(s);
    apkg_close(c);
    free(folder);
    free(application);
    return code;
}
