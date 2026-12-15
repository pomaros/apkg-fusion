/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 John Knipper
 * Common journal participants for package-tree changes. Included by execute.c
 * to share locking, publication, durable markers, results and event ownership.
 */
static size_t change_limit(apkg_ctx *c) {
    return c->object_max < c->memory_max / 32 ? c->object_max
                                              : c->memory_max / 32;
}
static int change_path(char *out, const char *txn, const char *prefix,
                       size_t i) {
    char leaf[64];
    snprintf(leaf, sizeof leaf, "%s-%zu", prefix, i);
    return ak_path(out, txn, leaf);
}
static int tree_matches(apkg_ctx *c, const char *path, const char *expected,
                        uint64_t dev, uint64_t ino) {
    ak_identity st = {0};
    char *got = NULL;
    apkg_status status = ak_tree_read(path, change_limit(c), &got, &st);
    int bad = status != APKG_OK;
    char *normalized = NULL;
    if (!bad) {
        status = ak_tree_normalize(expected, &normalized);
        if (status)
            bad = 1;
    }
    if (!bad)
        bad =
            strcmp(got, normalized) ||
            (ino && ((uint64_t)st.st_ino != ino || (uint64_t)st.st_dev != dev));
    free(normalized);
    free(got);
    if (status == APKG_NOMEM)
        errno = ENOMEM;
    return bad;
}
static int new_identity(const char *txn, size_t i, const char *tree,
                        int write) {
    char p[AK_PATH], text[96];
    ak_identity st;
    unsigned char *bytes = NULL;
    size_t n;
    int len, bad;
    if (change_path(p, txn, "new-id", i) || ak_stat(tree, &st) ||
        !ak_identity_known(&st))
        return -1;
    len =
        snprintf(text, sizeof text, "%llu:%llu", (unsigned long long)st.st_dev,
                 (unsigned long long)st.st_ino);
    if (write)
        return ak_write(p, text, (size_t)len, 1);
    if (ak_read(p, &bytes, &n, sizeof text))
        return -1;
    bad = n != (size_t)len || memcmp(bytes, text, n);
    free(bytes);
    return bad;
}
static int inventory_stage(apkg_ctx *c, const char *tree, const char *raw,
                           const char *fallback) {
    ak_json j = {0};
    size_t i;
    int arr, bad = 0;
    uint64_t mode;
    if (ak_json_parse(raw, strlen(raw), &j))
        return -1;
    if (mkdir(tree, 0700) || stage_package(c, tree, &j, fallback)) {
        bad = 1;
        goto done;
    }
    arr = ak_member(&j, 0, "files");
    /* Set directory modes after all descendants have been written. */
    for (i = (size_t)arr + 1; i < j.tokens[arr].next; i = j.tokens[i].next) {
        char rel[AK_PATH], path[AK_PATH];
        if (!ak_equal(&j, ak_member(&j, (int)i, "type"), "directory"))
            continue;
        if (ak_string(&j, ak_member(&j, (int)i, "path"), rel, sizeof rel) ||
            !ak_valid_path(rel) || ak_path(path, tree, rel) ||
            ak_u64(&j, ak_member(&j, (int)i, "mode"), &mode) || mode > 0777 ||
            chmod(path, (mode_t)mode) ||
            stage_attributes(path, &j, (int)i, mode)) {
            bad = 1;
            goto done;
        }
    }
    if (ak_u64(&j, ak_member(&j, 0, "mode"), &mode) || mode > 0777 ||
        chmod(tree, (mode_t)mode) || stage_attributes(tree, &j, 0, mode) ||
        sync_tree(tree))
        bad = 1;
done:
    ak_json_free(&j);
    if (!bad)
        bad = tree_matches(c, tree, raw, 0, 0);
    return bad;
}
static int changes_validate(apkg_ctx *c, const ak_json *plan, int *array) {
    int b = ak_member(plan, 0, "body");
    uint64_t dev, ino;
    char hex[AK_PATH * 2 + 1], expected[AK_PATH * 2 + 1];
    size_t i, x;
    static const char *const fields[] = {"action", "anchor_dev", "anchor_ino",
                                         "before", "changes",    "generation",
                                         "kind",   "new_state",  "root_path"};
    char legacy[AK_PATH];
    if (ak_path(legacy, c->root, "db") || ak_exists(legacy) != 0 ||
        ak_path(legacy, c->root, ".pkg") || ak_exists(legacy) != 0)
        return -1;
    if (!ak_fields_optional(plan, b, fields, 9,
                            (const char *const[]){"origins", "requirements",
                                                  "system"},
                            3) ||
        !ak_place_records_valid(plan, ak_member(plan, b, "system")) ||
        !ak_origins_valid(plan, ak_member(plan, b, "origins")) ||
        !ak_requirements_valid(plan, ak_member(plan, b, "requirements")) ||
        ak_u64(plan, ak_member(plan, b, "anchor_dev"), &dev) ||
        ak_u64(plan, ak_member(plan, b, "anchor_ino"), &ino) || !ino ||
        dev != (uint64_t)c->binding.st_dev ||
        ino != (uint64_t)c->binding.st_ino ||
        !ak_physical(c->anchor, &c->binding))
        return -1;
    ak_tohex((unsigned char *)c->root, strlen(c->root), expected);
    if (ak_string(plan, ak_member(plan, b, "root_path"), hex, sizeof hex) ||
        strcmp(hex, expected))
        return -1;
    *array = ak_member(plan, b, "changes");
    if (*array < 0 || plan->tokens[*array].type != '[')
        return -1;
    for (i = (size_t)*array + 1; i < plan->tokens[*array].next;
         i = plan->tokens[i].next) {
        char name[256];
        static const char *const f[] = {"before", "dev", "ino", "name", "next"};
        if (!ak_fields(plan, (int)i, f, 5) ||
            ak_string(plan, ak_member(plan, (int)i, "name"), name,
                      sizeof name) ||
            !ak_valid_name(name) ||
            ak_u64(plan, ak_member(plan, (int)i, "dev"), &dev) ||
            ak_u64(plan, ak_member(plan, (int)i, "ino"), &ino))
            return -1;
        for (x = (size_t)*array + 1; x < i; x = plan->tokens[x].next)
            if (ak_equal(plan, ak_member(plan, (int)x, "name"), name))
                return -1;
    }
    return 0;
}
static apkg_status recover_changes_locked(apkg_ctx *c, apkg_result *r,
                                          const char *txn, const ak_json *plan,
                                          const apkg_observer *o,
                                          apkg_error **e) {
    unsigned char *old = NULL, *next = NULL, *id = NULL;
    size_t on = 0, nn = 0, idn = 0, i, index = 0;
    int arr, decision, b = ak_member(plan, 0, "body");
    char state[AK_PATH], dummy[AK_PATH], hex[65], before[65];
    apkg_digest h;
    apkg_status code = APKG_RECOVERY_REQUIRED;
    if (changes_validate(c, plan, &arr) || paths(c, dummy, state) ||
        has(txn, "ready") != 1 ||
        read_in_limit(txn, "old-state", &old, &on, change_limit(c)) ||
        read_in_limit(txn, "new-state", &next, &nn, change_limit(c)) ||
        read_in_limit(txn, "archive-id", &id, &idn, 32) || idn != 32 ||
        ak_hex((char *)id, r->view.operation_id.bytes, 16))
        goto done;
    {
        int t = ak_member(plan, b, "new_state");
        if (t < 0 || plan->tokens[t].end - plan->tokens[t].start != nn ||
            memcmp(plan->text + plan->tokens[t].start, next, nn))
            goto done;
    }
    ak_hash(old, on, &h);
    ak_tohex(h.bytes, 32, hex);
    if (ak_string(plan, ak_member(plan, b, "before"), before, sizeof before) ||
        strcmp(before, hex))
        goto done;
    decision = has(txn, "decision");
    if (decision < 0 || ak_fault(6))
        goto done;
    if (decision) {
        if (exact_state(state, old, on) && exact_state(state, next, nn))
            goto done;
    } else if (exact_state(state, old, on))
        goto done;
    /* First validate every participant before recovery touches any of them. */
    for (i = (size_t)arr + 1; i < plan->tokens[arr].next;
         i = plan->tokens[i].next, index++) {
        char name[256], live[AK_PATH], backup[AK_PATH], *was = NULL, *to = NULL;
        uint64_t dev, ino;
        int bad = 0, held;
        ak_string(plan, ak_member(plan, (int)i, "name"), name, sizeof name);
        ak_u64(plan, ak_member(plan, (int)i, "dev"), &dev);
        ak_u64(plan, ak_member(plan, (int)i, "ino"), &ino);
        was = ak_slice(plan, ak_member(plan, (int)i, "before"));
        to = ak_slice(plan, ak_member(plan, (int)i, "next"));
        if (!was || !to || ak_path(live, c->root, name) ||
            change_path(backup, txn, "old", index)) {
            free(was);
            free(to);
            goto done;
        }
        held = ak_exists(backup);
        if (decision)
            bad = tree_matches(c, live, to, 0, 0) ||
                  (strcmp(to, "null") && new_identity(txn, index, live, 0)) ||
                  (strcmp(was, "null") && held != 1) ||
                  (held == 1 && tree_matches(c, backup, was, dev, ino));
        else if (held == 1)
            bad = tree_matches(c, backup, was, dev, ino) ||
                  (ak_exists(live) != 0 && (tree_matches(c, live, to, 0, 0) ||
                                            new_identity(txn, index, live, 0)));
        else if (held == 0) {
            if (!strcmp(was, "null") && ak_exists(live) == 1)
                bad = tree_matches(c, live, to, 0, 0) ||
                      new_identity(txn, index, live, 0);
            else
                bad = tree_matches(c, live, was, dev, ino);
        } else
            bad = 1;
        free(was);
        free(to);
        if (bad)
            goto done;
    }
    if (!decision) {
        index = 0;
        for (i = (size_t)arr + 1; i < plan->tokens[arr].next;
             i = plan->tokens[i].next, index++) {
            char name[256], live[AK_PATH], backup[AK_PATH], restored[AK_PATH];
            int oldtok = ak_member(plan, (int)i, "before");
            int was_absent = plan->tokens[oldtok].type == 'n';
            ak_string(plan, ak_member(plan, (int)i, "name"), name, sizeof name);
            if (ak_path(live, c->root, name) ||
                change_path(backup, txn, "old", index) ||
                change_path(restored, txn, "restored", index))
                goto done;
            int held_old = ak_exists(backup), present = ak_exists(live);
            if (held_old < 0 || present < 0)
                goto done;
            if (held_old == 1) {
                if (present == 1 &&
                    (ak_publish(live, restored) || ak_sync_dir(c->root) ||
                     ak_sync_dir(txn)))
                    goto done;
                if (ak_publish(backup, live) || ak_sync_dir(c->root) ||
                    ak_sync_dir(txn))
                    goto done;
            } else if (was_absent && present == 1) {
                if (ak_publish(live, restored) || ak_sync_dir(c->root) ||
                    ak_sync_dir(txn))
                    goto done;
            }
            if (ak_fault(106))
                goto done;
        }
    } else {
        if (exact_state(state, next, nn)) {
            /* The state is published last: until it holds the new record,
             * system files may be partly placed. Finish them forward; a
             * file that already holds its signed bytes is done. */
            uint64_t sequence = 0;
            ak_place_progress placing = {o, r, &sequence, APKG_PHASE_RECOVER};
            /* Started from another system and interrupted: the system
             * booted from the half-placed root does not finish it itself. */
            if (ak_place_offline(c, plan, 1307, e))
                goto done;
            if (ak_place_apply(c, plan, old, on, txn, o ? &placing : NULL,
                               e) ||
                state_publish(state, txn, change_limit(c)))
                goto done;
        }
        if (aside_clear(state))
            goto done;
    }
    if (ak_sync_dir(c->root) || ak_fault(7))
        goto done;
    {
        char archived[AK_PATH], parent[AK_PATH];
        if (snprintf(archived, sizeof archived, "%s.apkg-history.%s", c->root,
                     id) >= (int)sizeof archived ||
            ak_publish(txn, archived) || ak_parent(c->root, parent) ||
            ak_sync_dir(parent))
            goto done;
        strcpy(r->record, archived);
        r->view.record.data = (unsigned char *)r->record;
        r->view.record.size = strlen(archived);
    }
    result_set(r, APKG_OK, decision ? APKG_COMMITTED : APKG_RESTORED);
    code = APKG_OK;
    /* A placed system has no rollback, and after it nothing earlier can be
     * rolled back either: the store keeps only what the installed versions
     * list. A failure here leaves a larger store, nothing else. */
    if (decision && ak_member(plan, b, "system") >= 0)
        (void)ak_store_prune(c, NULL, NULL);
done:
    free(old);
    free(next);
    free(id);
    if (code)
        result_set(r, code, APKG_NEEDS_RECOVERY);
    return code;
}
static int changes_preflight(apkg_ctx *c, const apkg_plan *p, const ak_json *j,
                             int arr, int after) {
    size_t i, index = 0;
    char txn[AK_PATH], state[AK_PATH];
    char legacy[AK_PATH];
    if (ak_path(legacy, c->root, "db") || ak_exists(legacy) != 0 ||
        ak_path(legacy, c->root, ".pkg") || ak_exists(legacy) != 0)
        return -1;
    errno = 0;
    if (!ak_physical(c->anchor, &c->binding) || paths(c, txn, state) ||
        exact_file(state, (const unsigned char *)p->before_state,
                   strlen(p->before_state)))
        return -1;
    for (i = (size_t)arr + 1; i < j->tokens[arr].next;
         i = j->tokens[i].next, index++) {
        char name[256], path[AK_PATH], *raw;
        uint64_t dev = 0, ino = 0;
        int bad;
        if (ak_string(j, ak_member(j, (int)i, "name"), name, sizeof name) ||
            ak_path(path, c->root, name))
            return -1;
        if (!after) {
            ak_u64(j, ak_member(j, (int)i, "dev"), &dev);
            ak_u64(j, ak_member(j, (int)i, "ino"), &ino);
        }
        raw = ak_slice(j, ak_member(j, (int)i, after ? "next" : "before"));
        if (!raw)
            return -1;
        bad = tree_matches(c, path, raw, dev, ino);
        if (!bad && after && strcmp(raw, "null"))
            bad = new_identity(txn, index, path, 0);
        if (!bad && after) {
            char backup[AK_PATH];
            char *old = ak_slice(j, ak_member(j, (int)i, "before"));
            ak_u64(j, ak_member(j, (int)i, "dev"), &dev);
            ak_u64(j, ak_member(j, (int)i, "ino"), &ino);
            if (!old || change_path(backup, txn, "old", index))
                bad = 1;
            else
                bad = tree_matches(c, backup, old, dev, ino);
            free(old);
        }
        free(raw);
        if (bad)
            return -1;
    }
    return 0;
}
/* Refuse while something holds the live tree of participant i, which the
 * change would rename into the journal. 0 free or nothing to move. */
static apkg_status change_in_use(apkg_ctx *c, const ak_json *j, size_t i,
                                 int point, apkg_error **e) {
    char name[256], live[AK_PATH], held[AK_PATH];
    int before = ak_member(j, (int)i, "before"), busy;
    if (before < 0 || j->tokens[before].type == 'n')
        return APKG_OK;
    if (ak_string(j, ak_member(j, (int)i, "name"), name, sizeof name) ||
        ak_path(live, c->root, name))
        return APKG_IO;
    busy = ak_in_use(live, held, sizeof held);
    if (!busy && ak_fault(point)) {
        snprintf(held, sizeof held, "%s", live);
        busy = 1;
    }
    if (busy < 0)
        return APKG_IO;
    if (!busy)
        return APKG_OK;
    return ak_fail(e, APKG_BUSY,
                   "in use; close what uses it and repeat the operation. If "
                   "no program using it is running, a library or driver may "
                   "still hold it; restarting the system releases it",
                   held);
}
static apkg_status execute_changes_locked(apkg_ctx *c, const apkg_plan *p,
                                          const apkg_snapshot *s,
                                          const apkg_observer *o,
                                          apkg_result *r, apkg_error **e) {
    ak_json j = {0};
    char txn[AK_PATH], active[AK_PATH], state[AK_PATH], hex[65], id[33];
    ak_identity preparation;
    size_t i, index = 0;
    int arr, ready = 0, decided = 0;
    uint64_t seq = 0;
    apkg_status code = APKG_IO;
    if (ak_json_parse(p->raw, p->view.canonical.size, &j)) {
        code = errno == ENOMEM ? APKG_NOMEM : APKG_INVALID;
        goto done;
    }
    if (changes_validate(c, &j, &arr) || paths(c, txn, state)) {
        code = APKG_STALE;
        goto done;
    }
    if (emit(o, r, &seq, APKG_PHASE_CHECK, 1, c->root)) {
        code = APKG_CANCELLED;
        goto done;
    }
    code = ak_plan_inputs_check(c, p, o);
    if (code)
        goto done;
    code = APKG_IO;
    if (changes_preflight(c, p, &j, arr, 0)) {
        code = errno == ENOMEM ? APKG_NOMEM : APKG_STALE;
        goto done;
    }
    code = ak_place_recheck(c, &j, s->raw, s->view.source_record.size);
    if (!code)
        code = ak_place_busy(c, &j, 1304, e);
    if (code)
        goto done;
    /* First check, before anything is written: a refusal leaves nothing. */
    for (i = (size_t)arr + 1; i < j.tokens[arr].next; i = j.tokens[i].next) {
        code = change_in_use(c, &j, i, 1301, e);
        if (code)
            goto done;
    }
    code = APKG_IO;
    if (preparation_start(c, r, txn, active, &preparation)) {
        code = errno == EEXIST || errno == ESTALE ? APKG_STALE
               : errno == ENAMETOOLONG            ? APKG_LIMIT
                                                  : APKG_IO;
        goto done;
    }
    if (ak_fault(1201))
        goto prepare_fail;
    ak_tohex(r->view.operation_id.bytes, 16, id);
    ak_tohex(p->view.plan_digest.bytes, 32, hex);
    if (write_in(txn, "archive-id", id, 32) ||
        write_in(txn, "plan", p->raw, p->view.canonical.size) ||
        write_in(txn, "plan-sha", hex, 64) ||
        write_in(txn, "old-state", s->raw, s->view.source_record.size) ||
        write_in(txn, "new-state", p->root_record, strlen(p->root_record)) ||
        ak_fault(1) || ak_fault(1202))
        goto prepare_fail;
    {
        int body = ak_member(&j, 0, "body"),
            state_token = ak_member(&j, body, "new_state"),
            installed =
                ak_member(&j, ak_member(&j, state_token, "body"), "installed");
        for (size_t row = (size_t)installed + 1; row < j.tokens[installed].next;
             row = j.tokens[row].next) {
            int desc = ak_member(&j, (int)row, "descriptor"),
                files = ak_member(&j, ak_member(&j, desc, "body"), "files");
            for (size_t file = (size_t)files + 1; file < j.tokens[files].next;
                 file = j.tokens[file].next) {
                apkg_status retained = ak_blob_inline(c, &j, (int)file);
                if (retained) {
                    code = retained;
                    goto prepare_fail;
                }
            }
        }
    }
    for (i = (size_t)arr + 1; i < j.tokens[arr].next;
         i = j.tokens[i].next, index++) {
        char staged[AK_PATH], origin[AK_PATH], name[256],
            *raw = ak_slice(&j, ak_member(&j, (int)i, "next"));
        if (ak_string(&j, ak_member(&j, (int)i, "name"), name, sizeof name) ||
            ak_path(origin, c->root, name)) {
            free(raw);
            goto prepare_fail;
        }
        if (!raw || change_path(staged, txn, "new", index)) {
            free(raw);
            goto prepare_fail;
        }
        {
            int before = ak_member(&j, (int)i, "before"),
                files = ak_member(&j, before, "files");
            if (files >= 0)
                for (size_t file = (size_t)files + 1;
                     file < j.tokens[files].next; file = j.tokens[file].next) {
                    char rel[AK_PATH], source[AK_PATH], sha[65];
                    uint64_t size;
                    if (!ak_equal(&j, ak_member(&j, (int)file, "type"), "file"))
                        continue;
                    if (ak_string(&j, ak_member(&j, (int)file, "path"), rel,
                                  sizeof rel) ||
                        ak_path(source, origin, rel) ||
                        ak_string(&j, ak_member(&j, (int)file, "sha256"), sha,
                                  sizeof sha) ||
                        ak_u64(&j, ak_member(&j, (int)file, "size"), &size)) {
                        free(raw);
                        goto prepare_fail;
                    }
                    apkg_status retained = ak_blob_retain(c, sha, size, source);
                    if (retained) {
                        free(raw);
                        errno = retained == APKG_NOMEM ? ENOMEM : EIO;
                        goto prepare_fail;
                    }
                }
        }
        if (strcmp(raw, "null") && (inventory_stage(c, staged, raw, origin) ||
                                    new_identity(txn, index, staged, 1))) {
            free(raw);
            goto prepare_fail;
        }
        free(raw);
    }
    char parent[AK_PATH];
    if (ak_fault(1203) || marker(txn, "ready") || ak_fault(1204) ||
        preparation_publish(txn, active, &preparation, r))
        goto prepare_fail;
    ready = 1;
    if (ak_parent(c->root, parent) || ak_fault(1205) || ak_sync_dir(parent))
        goto fail;
    if (ak_fault(2))
        goto fail;
    if (emit(o, r, &seq, APKG_PHASE_STAGE, 1, c->root)) {
        code = APKG_CANCELLED;
        goto fail;
    }
    code = ak_plan_inputs_check(c, p, o);
    if (code)
        goto fail;
    code = APKG_IO;
    if (changes_preflight(c, p, &j, arr, 0)) {
        code = errno == ENOMEM ? APKG_NOMEM : APKG_STALE;
        goto fail;
    }
    index = 0;
    for (i = (size_t)arr + 1; i < j.tokens[arr].next;
         i = j.tokens[i].next, index++) {
        char name[256], live[AK_PATH], backup[AK_PATH], staged[AK_PATH];
        int before = ak_member(&j, (int)i, "before"),
            next = ak_member(&j, (int)i, "next");
        ak_string(&j, ak_member(&j, (int)i, "name"), name, sizeof name);
        ak_path(live, c->root, name);
        change_path(backup, txn, "old", index);
        change_path(staged, txn, "new", index);
        /* Second check, right before this tree leaves its name. Trees
         * already moved go back through the journal. */
        code = change_in_use(c, &j, i, index ? 1303 : 1302, e);
        if (code)
            goto fail;
        code = APKG_IO;
        if (j.tokens[before].type != 'n' &&
            (ak_publish(live, backup) || ak_sync_dir(c->root) ||
             ak_sync_dir(txn)))
            goto fail;
        if (ak_fault(101))
            goto fail;
        if (j.tokens[next].type != 'n' &&
            (ak_publish(staged, live) || ak_sync_dir(c->root) ||
             ak_sync_dir(txn)))
            goto fail;
        if (ak_fault(102) || ak_fault(3))
            goto fail;
        if (emit(o, r, &seq, APKG_PHASE_APPLY, 1, name)) {
            code = APKG_CANCELLED;
            goto fail;
        }
    }
    code = ak_plan_inputs_check(c, p, o);
    if (code)
        goto fail;
    code = APKG_IO;
    if (changes_preflight(c, p, &j, arr, 1)) {
        code = errno == ENOMEM ? APKG_NOMEM : APKG_STALE;
        goto fail;
    }
    if (p->system) {
        /* System files are written after the decision and never taken
         * back: this is the last boundary where the live root is compared
         * with the approved records and a cancellation is honoured. */
        code = ak_place_recheck(c, &j, s->raw, s->view.source_record.size);
        if (!code)
            code = ak_place_ready(c, &j, e);
        if (!code)
            code = ak_place_busy(c, &j, 1305, e);
        if (code)
            goto fail;
        if (emit(o, r, &seq, APKG_PHASE_APPLY, 1, c->root)) {
            code = APKG_CANCELLED;
            goto fail;
        }
        code = APKG_IO;
    }
    decided = 1;
    if (marker(txn, "decision"))
        goto fail;
    emit(o, r, &seq, APKG_PHASE_COMMIT, 0, c->root);
    if (changes_preflight(c, p, &j, arr, 1) || ak_fault(4))
        goto fail;
    {
        ak_place_progress placing = {o, r, &seq, APKG_PHASE_APPLY};
        if (ak_place_apply(c, &j, s->raw, s->view.source_record.size, txn,
                           &placing, e))
            goto fail;
    }
    if (state_publish(state, txn, change_limit(c)) || ak_fault(5))
        goto fail;
    code = recover_changes_locked(c, r, txn, &j, NULL, NULL);
    if (!code) {
        r->view.committed_generation.state = APKG_KNOWN;
        r->view.committed_generation.value = p->view.generation + 1;
    }
    goto done;
prepare_fail:
    code = errno == ENOMEM    ? APKG_NOMEM
           : errno == EILSEQ  ? APKG_INTEGRITY
           : errno == ENOEXEC ? APKG_TARGET
           : errno == ENOENT  ? APKG_NOT_FOUND
                              : APKG_IO;
    if (errno == EEXIST || errno == ESTALE)
        code = APKG_STALE;
    char cleanup_parent[AK_PATH];
    if (ak_parent(c->root, cleanup_parent) ||
        preparation_discard(txn, &preparation, cleanup_parent))
        code = APKG_IO;
    result_set(r, code, APKG_UNCHANGED);
    goto done;
fail:
    if (!decided && ready) {
        apkg_status recovered =
            recover_changes_locked(c, r, txn, &j, NULL, NULL);
        if (!recovered)
            result_set(r, code, APKG_RESTORED);
        else {
            code = APKG_RECOVERY_REQUIRED;
            result_set(r, code, APKG_NEEDS_RECOVERY);
        }
    } else {
        code = APKG_RECOVERY_REQUIRED;
        result_set(r, code, APKG_NEEDS_RECOVERY);
    }
done:
    ak_json_free(&j);
    if (code && r->view.status == APKG_OK)
        result_set(r, code, APKG_UNCHANGED);
    return code;
}
