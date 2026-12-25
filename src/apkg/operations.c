/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 John Knipper */
#include "internal.h"
#include "pkg_fs.h"
#include <errno.h>
#include <dirent.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
/* A root's leaf name, ".apkg-history." or ".apkg-pruned.", and 32 digits. */
#define AK_HISTORY_NAME 320
static int files(const ak_json *j) {
    int b = ak_member(j, 0, "body");
    return ak_member(j, b < 0 ? 0 : b, "files");
}
/* The paths of one file list, sorted once and looked up by binary search:
 * every per-path step of the merge below is then O(log n), not O(n). */
typedef struct {
    ak_tree_row *rows;
    size_t count;
} file_index;
static int row_compare(const void *a, const void *b) {
    return strcmp(((const ak_tree_row *)a)->path,
                  ((const ak_tree_row *)b)->path);
}
static void index_free(file_index *x) {
    for (size_t i = 0; i < x->count; i++)
        free(x->rows[i].path);
    free(x->rows);
    x->rows = NULL;
    x->count = 0;
}
static apkg_status index_build(const ak_json *j, file_index *x) {
    int a = j->count ? files(j) : -1;
    size_t n = 0, i;
    x->rows = NULL;
    x->count = 0;
    if (a < 0)
        return APKG_OK;
    for (i = (size_t)a + 1; i < j->tokens[a].next; i = j->tokens[i].next)
        n++;
    x->rows = calloc(n ? n : 1, sizeof *x->rows);
    if (!x->rows)
        return APKG_NOMEM;
    for (i = (size_t)a + 1; i < j->tokens[a].next; i = j->tokens[i].next) {
        char path[AK_PATH];
        if (ak_string(j, ak_member(j, (int)i, "path"), path, sizeof path)) {
            index_free(x);
            return APKG_INVALID;
        }
        x->rows[x->count].path = ak_copy(path, strlen(path));
        if (!x->rows[x->count].path) {
            index_free(x);
            return APKG_NOMEM;
        }
        x->rows[x->count++].token = (int)i;
    }
    if (x->count > 1)
        qsort(x->rows, x->count, sizeof *x->rows, row_compare);
    return APKG_OK;
}
/* First row of `rows` not ordered before `key`. */
static size_t rows_lower(const ak_tree_row *rows, size_t n, const char *key) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strcmp(rows[mid].path, key) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}
static int find_file(const file_index *x, const char *path) {
    size_t at = rows_lower(x->rows, x->count, path);
    return at < x->count && !strcmp(x->rows[at].path, path) ? x->rows[at].token
                                                             : -1;
}
/* Whether a row of the sorted `rows` lies below drawer `path`. */
static int rows_below(const ak_tree_row *rows, size_t n, const char *path) {
    char prefix[AK_PATH];
    size_t len = strlen(path);
    if (len + 1 >= sizeof prefix)
        return 0;
    memcpy(prefix, path, len);
    prefix[len] = '/';
    prefix[len + 1] = 0;
    size_t at = rows_lower(rows, n, prefix);
    return at < n && !strncmp(rows[at].path, prefix, len + 1);
}
static int row_case_compare(const void *a, const void *b) {
    return strcasecmp(((const ak_tree_row *)a)->path,
                      ((const ak_tree_row *)b)->path);
}
static int same_file(const ak_json *a, int x, const ak_json *b, int y) {
    char type[20], hash[65], mode[24];
    if (x < 0 || y < 0 ||
        ak_string(a, ak_member(a, x, "type"), type, sizeof type) ||
        !ak_equal(b, ak_member(b, y, "type"), type))
        return 0;
    if (!strcmp(type, "directory")) {
        char other[24] = "448";
        if (ak_string(a, ak_member(a, x, "mode"), mode, sizeof mode))
            strcpy(mode, "448");
        if (ak_member(b, y, "mode") >= 0)
            ak_string(b, ak_member(b, y, "mode"), other, sizeof other);
        return !strcmp(mode, other);
    }
    return !ak_string(a, ak_member(a, x, "sha256"), hash, sizeof hash) &&
           ak_equal(b, ak_member(b, y, "sha256"), hash) &&
           !ak_string(a, ak_member(a, x, "mode"), mode, sizeof mode) &&
           ak_equal(b, ak_member(b, y, "mode"), mode);
}
static int pathcmp(const void *a, const void *b) {
    return strcmp(((const ak_tree_row *)a)->path,
                  ((const ak_tree_row *)b)->path);
}
/* Three-way merge: signed old, signed new, actual tree. Unknown/edited bytes
 * survive uninstall/update; repair replaces non-config damage from signed data.
 */
static apkg_status desired(const char *observed, const ak_json *old,
                           const ak_json *nw, const char *guard_record,
                           apkg_plan_kind kind, size_t max, char **out) {
    ak_json live = {0}, guards = {0};
    ak_tree_row *rows = NULL, *folded = NULL;
    file_index old_index = {0}, live_index = {0}, new_index = {0};
    size_t count = 0, k = 0, i;
    int arrays[2], pass, code = APKG_OK;
    ak_buf b = {0};
    char mode[24] = "448";
    *out = NULL;
    b.max = max;
    if (ak_json_parse(observed, strlen(observed), &live))
        return errno == ENOMEM ? APKG_NOMEM : APKG_INVALID;
    if (strcmp(observed, "null") &&
        ak_string(&live, ak_member(&live, 0, "mode"), mode, sizeof mode)) {
        code = APKG_INVALID;
        goto done;
    }
    if (guard_record &&
        ak_json_parse(guard_record, strlen(guard_record), &guards)) {
        code = errno == ENOMEM ? APKG_NOMEM : APKG_INVALID;
        goto done;
    }
    if ((code = index_build(old, &old_index)) != APKG_OK ||
        (code = index_build(&live, &live_index)) != APKG_OK ||
        (code = index_build(nw, &new_index)) != APKG_OK)
        goto done;
    arrays[0] = files(nw);
    arrays[1] = files(&live);
    for (pass = 0; pass < 2; pass++) {
        const ak_json *j = pass ? &live : nw;
        int arr = arrays[pass];
        if (arr < 0)
            continue;
        for (i = (size_t)arr + 1; i < j->tokens[arr].next;
             i = j->tokens[i].next)
            count++;
    }
    if (count > max / sizeof *rows) {
        code = APKG_LIMIT;
        goto done;
    }
    rows = calloc(count ? count : 1, sizeof *rows);
    if (!rows) {
        code = APKG_NOMEM;
        goto done;
    }
    for (pass = 0; pass < 2; pass++) {
        const ak_json *j = pass ? &live : nw;
        int arr = arrays[pass];
        if (arr < 0)
            continue;
        for (i = (size_t)arr + 1; i < j->tokens[arr].next;
             i = j->tokens[i].next) {
            char path[AK_PATH];
            int o, l, n, keep = 0;
            if (ak_string(j, ak_member(j, (int)i, "path"), path, sizeof path)) {
                code = APKG_INVALID;
                goto done;
            }
            int protected =
                guard_record && ak_adoption_protected(&guards, path);
            o = find_file(&old_index, path);
            l = find_file(&live_index, path);
            n = find_file(&new_index, path);
            if (pass && n >= 0)
                continue;
            if (!pass) {
                if (protected && l >= 0) {
                    char type[20];
                    ak_string(&live, ak_member(&live, l, "type"), type,
                              sizeof type);
                    if (!ak_equal(nw, ak_member(nw, n, "type"), type)) {
                        code = APKG_CONFLICT;
                        goto done;
                    }
                    rows[k].token = -l - 2;
                    goto selected;
                }
                if (l >= 0 && o < 0 && !same_file(&live, l, nw, n)) {
                    code = APKG_CONFLICT;
                    goto done;
                }
                if (l >= 0 && o >= 0 && !same_file(&live, l, old, o) &&
                    (kind != APKG_PLAN_REPAIR ||
                     ak_equal(old, ak_member(old, o, "config"), "preserve"))) {
                    /* Type changes with edited content need an explicit
                     * takeover. */
                    char type[20];
                    ak_string(&live, ak_member(&live, l, "type"), type,
                              sizeof type);
                    if (!ak_equal(nw, ak_member(nw, n, "type"), type)) {
                        code = APKG_CONFLICT;
                        goto done;
                    }
                    keep = 1;
                }
                rows[k].token = keep ? -l - 2 : n;
            } else {
                if (!protected && o >= 0 && same_file(&live, l, old, o)) {
                    int equal = ak_attributes_equal(&live, l, old, o);
                    if (equal < 0) {
                        code = APKG_NOMEM;
                        goto done;
                    }
                    if (equal)
                        continue;
                }
                rows[k].token = -l - 2;
            }
        selected:
            rows[k].path = ak_copy(path, strlen(path));
            if (!rows[k].path) {
                code = APKG_NOMEM;
                goto done;
            }
            k++;
        }
    }
    /* Add old directories needed by preserved descendants. A directory
     * added here is itself below any directory it would make needed, so
     * looking only at the rows selected above decides the same. */
    if (k > 1)
        qsort(rows, k, sizeof *rows, pathcmp);
    {
        int arr = files(&live);
        size_t selected = k;
        if (arr >= 0)
            for (i = (size_t)arr + 1; i < live.tokens[arr].next;
                 i = live.tokens[i].next) {
                char path[AK_PATH];
                if (!ak_equal(&live, ak_member(&live, (int)i, "type"),
                              "directory"))
                    continue;
                ak_string(&live, ak_member(&live, (int)i, "path"), path,
                          sizeof path);
                size_t at = rows_lower(rows, selected, path);
                int present = at < selected && !strcmp(rows[at].path, path);
                if (!present && rows_below(rows, selected, path)) {
                    rows[k].path = ak_copy(path, strlen(path));
                    if (!rows[k].path) {
                        code = APKG_NOMEM;
                        goto done;
                    }
                    rows[k++].token = -(int)i - 2;
                }
            }
    }
    if (k > 1)
        qsort(rows, k, sizeof *rows, pathcmp);
    /* Names that differ only by case collide on AROS; adjacent once sorted
     * without case. */
    folded = calloc(k ? k : 1, sizeof *folded);
    if (!folded) {
        code = APKG_NOMEM;
        goto done;
    }
    memcpy(folded, rows, k * sizeof *rows);
    if (k > 1)
        qsort(folded, k, sizeof *folded, row_case_compare);
    for (size_t x = 1; x < k; x++)
        if (!strcasecmp(folded[x].path, folded[x - 1].path)) {
            code = APKG_CONFLICT;
            goto done;
        }
    /* Only a directory may hold another selected path. */
    for (size_t y = 0; y < k; y++)
        if (rows_below(rows, k, rows[y].path)) {
            int t = rows[y].token;
            const ak_json *j = t < 0 ? &live : nw;
            if (t < 0)
                t = -t - 2;
            if (!ak_equal(j, ak_member(j, t, "type"), "directory")) {
                code = APKG_CONFLICT;
                goto done;
            }
        }

    if (!k && kind == APKG_PLAN_REMOVE && !guard_record &&
        ak_member(&live, 0, "amiga") < 0) {
        *out = ak_copy("null", 4);
        code = *out ? APKG_OK : APKG_NOMEM;
        goto done;
    }
    ak_buf_add(&b, "{");
    int root_attributes = ak_member(&live, 0, "amiga");
    if (root_attributes >= 0) {
        char *attributes = ak_slice(&live, root_attributes);
        if (!attributes) {
            code = APKG_NOMEM;
            goto done;
        }
        ak_buf_add(&b, "\"amiga\":%s,", attributes);
        free(attributes);
    }
    ak_buf_add(&b, "\"files\":[");
    for (i = 0; i < k; i++) {
        int t = rows[i].token;
        const ak_json *j = t < 0 ? &live : nw;
        if (t < 0)
            t = -t - 2;
        uint64_t entrymode = 0700;
        if (ak_member(j, t, "mode") >= 0)
            ak_u64(j, ak_member(j, t, "mode"), &entrymode);
        char *attributes = NULL;
        if (guard_record && ak_adoption_protected(&guards, rows[i].path) &&
            t >= 0 && j == &live) {
            int at = ak_member(j, t, "amiga");
            if (at >= 0) {
                attributes = ak_slice(j, at);
                if (!attributes)
                    code = APKG_NOMEM;
            }
        } else
            code = ak_attributes_merge(old, find_file(&old_index, rows[i].path),
                                       nw, find_file(&new_index, rows[i].path),
                                       &live,
                                       find_file(&live_index, rows[i].path),
                                       entrymode, &attributes);
        if (code)
            goto done;
        ak_buf_add(&b, "%s{", i ? "," : "");
        if (attributes)
            ak_buf_add(&b, "\"amiga\":%s,", attributes);
        free(attributes);
        if (ak_equal(j, ak_member(j, t, "type"), "directory")) {
            char dm[24] = "448";
            int mt = ak_member(j, t, "mode");
            if (mt >= 0)
                ak_string(j, mt, dm, sizeof dm);
            ak_buf_add(
                &b, "\"mode\":\"%s\",\"path\":\"%s\",\"type\":\"directory\"}",
                dm, rows[i].path);
        } else {
            /* Configuration policy belongs to signed metadata, not observed
             * bytes. */
            char sha[65], sz[24], fm[24];
            ak_string(j, ak_member(j, t, "sha256"), sha, sizeof sha);
            ak_string(j, ak_member(j, t, "size"), sz, sizeof sz);
            ak_string(j, ak_member(j, t, "mode"), fm, sizeof fm);
            int data = ak_member(j, t, "data");
            if (data >= 0) {
                char *bytes = ak_slice(j, data);
                if (!bytes) {
                    code = APKG_NOMEM;
                    goto done;
                }
                ak_buf_add(
                    &b,
                    "\"data\":%s,\"mode\":\"%s\",\"path\":\"%s\",\"sha256\":"
                    "\"%s\",\"size\":\"%s\",\"type\":\"file\"}",
                    bytes, fm, rows[i].path, sha, sz);
                free(bytes);
            } else
                ak_buf_add(
                    &b,
                    "\"blob\":\"%s\",\"mode\":\"%s\",\"path\":\"%s\","
                    "\"sha256\":\"%s\",\"size\":\"%s\",\"type\":\"file\"}",
                    sha, fm, rows[i].path, sha, sz);
        }
    }
    ak_buf_add(&b, "],\"mode\":\"%s\"}", mode);
    code = b.bad;
    if (!code) {
        *out = b.data;
        b.data = NULL;
    }
done:
    if (rows)
        for (i = 0; i < count; i++)
            free(rows[i].path);
    free(rows);
    free(folded);
    index_free(&old_index);
    index_free(&live_index);
    index_free(&new_index);
    free(b.data);
    ak_json_free(&live);
    ak_json_free(&guards);
    return code;
}
apkg_status ak_verified_entry(apkg_ctx *c, const char *entry,
                              apkg_package **out) {
    ak_json j = {0};
    char *d = NULL, *s = NULL, *adoption = NULL;
    apkg_status code = APKG_OK;
    int unsigned_entry;
    if (ak_json_parse(entry, strlen(entry), &j))
        return errno == ENOMEM ? APKG_NOMEM : APKG_INVALID;
    /* Take what the entry holds, then let its parse go before the
     * descriptor is parsed again: for a large file list each parse is the
     * largest allocation of the operation. */
    d = ak_slice(&j, ak_member(&j, 0, "descriptor"));
    s = ak_slice(&j, ak_member(&j, 0, "signature"));
    unsigned_entry = ak_entry_unsigned(&j, 0);
    if (!d || !s)
        code = APKG_NOMEM;
    else if (unsigned_entry) {
        errno = 0;
        if (!ak_unsigned_entry_valid(&j, 0))
            code = errno == ENOMEM ? APKG_NOMEM : APKG_INVALID;
    }
    int a = ak_member(&j, 0, "adoption");
    if (!code && a >= 0) {
        errno = 0;
        if (!ak_adoption_valid(&j, a, NULL))
            code = errno == ENOMEM ? APKG_NOMEM : APKG_INVALID;
        else if (!(adoption = ak_slice(&j, a)))
            code = APKG_NOMEM;
    }
    ak_json_free(&j);
    if (!code) {
        apkg_bytes db = {(unsigned char *)d, strlen(d)},
                   sb = {(unsigned char *)s, strlen(s)};
        code = unsigned_entry ? ak_unsigned_package(c, db, out)
                              : apkg_package_read(c, db, sb, out, NULL);
        if (!code && adoption) {
            (*out)->adoption = adoption;
            adoption = NULL;
        }
    }
    free(adoption);
    free(d);
    free(s);
    return code;
}
/* Candidate records are signed entries. This is also the multi-package planner
 * used by dependency resolution: one generation, one approval, one journal. */
apkg_status ak_plan_records_heads(apkg_ctx *c, const apkg_snapshot *s,
                                  const char *entries, apkg_plan_kind kind,
                                  const char *focus, const char *heads,
                                  const char *qualifications,
                                  const char *policy, const char *sources,
                                  apkg_plan **out, apkg_error **e) {
    return ak_plan_state(c, s, entries, kind, focus, heads, qualifications,
                         policy, sources, NULL, out, e);
}
apkg_status ak_plan_state(apkg_ctx *c, const apkg_snapshot *s,
                          const char *entries, apkg_plan_kind kind,
                          const char *focus, const char *heads,
                          const char *qualifications, const char *policy,
                          const char *sources, const char *root_id,
                          apkg_plan **out, apkg_error **e) {
    /* Channel acceptance, policy, source list and identity changes rewrite
     * root state only. */
    int state_only = kind == APKG_PLAN_CHANNEL_ACCEPT ||
                     kind == APKG_PLAN_POLICY || kind == APKG_PLAN_SOURCES ||
                     kind == APKG_PLAN_ROOT_RENEW;
    char *sources_field = NULL;
    if ((policy != NULL) != (kind == APKG_PLAN_POLICY) ||
        (sources != NULL) != (kind == APKG_PLAN_SOURCES) ||
        (root_id != NULL) != (kind == APKG_PLAN_ROOT_RENEW)) {
        if (out)
            *out = NULL;
        return APKG_INVALID;
    }
    if (!policy)
        policy = s ? s->policy : NULL;
    apkg_snapshot *current = NULL;
    ak_json list = {0};
    char *placed = NULL, *placed_installed = NULL;
    ak_buf state = {0}, changes = {0}, raw = {0};
    char id[33], roothex[AK_PATH * 2 + 1], before[65];
    apkg_plan *p = NULL;
    apkg_package **packages = NULL;
    size_t n = 0, i, k;
    apkg_status code = APKG_INVALID;
    if (e)
        *e = NULL;
    if (!out)
        return APKG_INVALID;
    *out = NULL;
    if (!c || !s || !entries)
        return APKG_INVALID;
    if (!pkg_fs_atomic_replace_supported())
        return APKG_UNSUPPORTED;
    if (s->view.state != APKG_ROOT_READY)
        return s->view.state == APKG_ROOT_PENDING ? APKG_RECOVERY_REQUIRED
                                                  : APKG_POLICY;
    if (!heads || !qualifications)
        return APKG_INVALID;
    if (!c->binding.st_ino || strcmp(c->anchor, s->anchor) ||
        c->binding.st_dev != s->binding.st_dev ||
        c->binding.st_ino != s->binding.st_ino ||
        !ak_physical(c->anchor, &c->binding))
        return APKG_STALE;
    code = apkg_snapshot_read(c, &current, e);
    if (code)
        return code;
    if (current->view.state != APKG_ROOT_READY ||
        memcmp(current->view.snapshot_digest.bytes,
               s->view.snapshot_digest.bytes, 32))
        code = APKG_STALE;
    apkg_snapshot_free(current);
    if (code)
        return code;
    if (s->view.generation.value == UINT64_MAX)
        return APKG_LIMIT;
    if (strlen(entries) > ak_object_limit(c))
        return ak_limit_fail(c, e, "the installed list", c->root);
    if (ak_json_parse(entries, strlen(entries), &list) ||
        list.tokens[0].type != '[') {
        code = errno == ENOMEM ? APKG_NOMEM : APKG_INVALID;
        goto done;
    }
    for (i = 1; i < list.tokens[0].next; i = list.tokens[i].next)
        n++;
    if (state_only) {
        if (n != s->nrows) {
            code = APKG_INVALID;
            goto done;
        }
        size_t index = 0;
        for (size_t token = 1; token < list.tokens[0].next;
             token = list.tokens[token].next, index++) {
            size_t size = list.tokens[token].end - list.tokens[token].start;
            if (strlen(s->records[index]) != size ||
                memcmp(s->records[index], list.text + list.tokens[token].start,
                       size)) {
                code = APKG_INVALID;
                goto done;
            }
        }
    } else {
        packages = calloc(n ? n : 1, sizeof *packages);
        if (!packages) {
            code = APKG_NOMEM;
            goto done;
        }
        k = 0;
        for (i = 1; i < list.tokens[0].next; i = list.tokens[i].next) {
            char *entry = ak_slice(&list, (int)i);
            if (!entry) {
                code = APKG_NOMEM;
                goto done;
            }
            code = ak_verified_entry(c, entry, &packages[k]);
            free(entry);
            if (code)
                goto done;
            for (size_t x = 0; x < k; x++)
                if (!strcmp(packages[x]->name, packages[k]->name)) {
                    code = APKG_CONFLICT;
                    goto done;
                }
            k++;
        }
        code = ak_relations_check(packages, n);
        if (code)
            goto done;
    }
    if (sources && !(sources_field = ak_sources_field(sources))) {
        code = APKG_NOMEM;
        goto done;
    }
    if (!state_only) {
        /* System packages are placed per file; their decisions, and the
         * directories recorded as created, come from the live root. */
        ak_json before = {0};
        int parsed = ak_json_parse(s->raw, s->view.source_record.size, &before);
        if (parsed) {
            code = parsed == -2 ? APKG_NOMEM : APKG_INVALID;
            goto done;
        }
        ak_installed was = {&before, ak_member(&before,
                                               ak_member(&before, 0, "body"),
                                               "installed")},
                     next = {&list, 0};
        code = ak_place_plan(c, was, next, policy, kind, focus, NULL, -1,
                             &placed, &placed_installed, e);
        ak_json_free(&before);
        if (code)
            goto done;
    }
    state.max = changes.max = raw.max =
        ak_object_limit(c);
    if (root_id)
        snprintf(id, sizeof id, "%s", root_id);
    else
        ak_tohex(s->view.root_id.bytes, 16, id);
    ak_buf_add(&state,
               "{\"body\":{\"channel_heads\":%s,\"generation\":\"%" PRIu64
               "\",\"installed\":%s,\"package_generation\":\"%" PRIu64
               "\",\"policy\":%s,\"qualification_records\":%s,\"root_id\":\"%"
               "s\"%s,\"target\":"
               "\"%s\"},\"format\":\"apkg-json-1\",\"requires\":[],\"schema\":"
               "\"1\",\"type\":\"root\"}",
               heads, s->view.generation.value + 1,
               placed_installed ? placed_installed : entries,
               s->package_generation + !state_only, policy, qualifications,
               id, sources_field ? sources_field : s->sources_field, s->target);
    ak_buf_add(&changes, "[");
    k = 0;
    /* Existing entries first, followed by newly selected packages. */
    for (i = 0; !state_only && i < s->nrows + n; i++) {
        const char *name;
        const apkg_package *nw = NULL;
        apkg_package *old = NULL;
        char *live = NULL, *next = NULL;
        char path[AK_PATH];
        ak_identity binding = {0};
        size_t x;
        if (i < s->nrows) {
            name = s->rows[i].name.value.data;
            for (x = 0; x < n; x++)
                if (!strcmp(packages[x]->name, name))
                    nw = packages[x];
            if (nw && !strcmp(s->records[i], "")) {
                code = APKG_INVALID;
                goto done;
            }
            /* Unchanged signed entry needs no payload operation, except repair.
             */
            if (nw &&
                (kind != APKG_PLAN_REPAIR || (focus && strcmp(name, focus)))) {
                ak_json oldentry = {0};
                char *d, *sg;
                int identical = 0;
                if (ak_json_parse(s->records[i], strlen(s->records[i]),
                                  &oldentry)) {
                    code = errno == ENOMEM ? APKG_NOMEM : APKG_INVALID;
                    goto done;
                }
                d = ak_slice(&oldentry, ak_member(&oldentry, 0, "descriptor"));
                sg = ak_slice(&oldentry, ak_member(&oldentry, 0, "signature"));
                if (!d || !sg) {
                    free(d);
                    free(sg);
                    ak_json_free(&oldentry);
                    code = APKG_NOMEM;
                    goto done;
                }
                if (d && sg)
                    identical =
                        !strcmp(d, nw->raw) && !strcmp(sg, nw->signature);
                free(d);
                free(sg);
                ak_json_free(&oldentry);
                if (identical)
                    continue;
            }
            code = ak_verified_entry(c, s->records[i], &old);
            if (code)
                goto done;
            if (nw && strcmp(old->authority, nw->authority)) {
                if (ak_package_unsigned(old))
                    ak_fail(e, APKG_TRUST,
                            "the installed package was migrated from the "
                            "classic client and is not authenticated; a "
                            "signed package of the same name does not "
                            "replace it",
                            name);
                apkg_package_free(old);
                code = APKG_TRUST;
                goto done;
            }
        } else {
            nw = packages[i - s->nrows];
            name = nw->name;
            for (x = 0; x < s->nrows; x++)
                if (!strcmp(s->rows[x].name.value.data, name))
                    break;
            if (x < s->nrows)
                continue;
        }
        if (ak_package_system(old) || ak_package_system(nw)) {
            /* No folder of its own, and only the objects of the files to
             * place are needed: see ak_place_plan above. */
            apkg_package_free(old);
            continue;
        }
        if (nw && ak_package_unsigned(nw)) {
            /* An unsigned entry holds no bytes. It enters state through
             * adoption only; no other plan may add or change one. */
            if (kind != APKG_PLAN_ADOPT) {
                apkg_package_free(old);
                code = APKG_TRUST;
                goto done;
            }
        } else if (nw) {
            code = ak_package_payload_check(c, nw);
            if (code) {
                apkg_package_free(old);
                goto done;
            }
        }
        if (ak_path(path, c->root, name)) {
            apkg_package_free(old);
            code = APKG_LIMIT;
            goto done;
        }
        code = ak_tree_read(path, state.max, &live, &binding);
        if (code) {
            apkg_package_free(old);
            goto done;
        }
        if (!old && strcmp(live, "null") && kind != APKG_PLAN_ADOPT &&
            kind != APKG_PLAN_ROLLBACK) {
            free(live);
            apkg_package_free(old);
            code = APKG_CONFLICT;
            goto done;
        }
        if (kind == APKG_PLAN_ROLLBACK && !old && nw) {
            /* Rollback replaces this provisional tree from verified retained
             * before/after inventories before exposing an approvable plan.
             * A removed bundle may still contain preserved personal files. */
            next = ak_copy(live, strlen(live));
            code = next ? APKG_OK : APKG_NOMEM;
        } else if (kind == APKG_PLAN_ADOPT && !old && nw && nw->adoption &&
                   strcmp(live, "null")) {
            ak_json empty = {0};
            code = desired(live, &empty, &empty, NULL, APKG_PLAN_ADOPT,
                           state.max, &next);
            if (!code && strcmp(live, next))
                code = APKG_UNSUPPORTED;
        } else {
            ak_json empty = {0};
            code = desired(live, old ? &old->json : &empty,
                           nw ? &nw->json : &empty, old ? old->adoption : NULL,
                           nw ? kind : APKG_PLAN_REMOVE, state.max, &next);
        }
        if (!code)
            ak_buf_add(
                &changes,
                "%s{\"before\":%s,\"dev\":\"%llu\",\"ino\":\"%llu\",\"name\":"
                "\"%s\",\"next\":%s}",
                k++ ? "," : "", live, (unsigned long long)binding.st_dev,
                (unsigned long long)binding.st_ino, name, next);
        free(live);
        free(next);
        apkg_package_free(old);
        if (code)
            goto done;
    }
    ak_buf_add(&changes, "]");
    if (state.bad || changes.bad) {
        code = state.bad ? state.bad : changes.bad;
        if (code == APKG_LIMIT)
            ak_limit_fail(c, e, state.bad ? "the plan's new root state"
                                          : "the plan's package changes",
                          c->root);
        goto done;
    }
    code = ak_make_plan(c, s, state.data, id, NULL, "", &p, e);
    if (code)
        goto done;
    p->before_state = ak_copy(s->raw, s->view.source_record.size);
    if (!p->before_state) {
        code = APKG_NOMEM;
        goto done;
    }
    p->view.kind = kind;
    p->changes = changes.data;
    changes.data = NULL;
    ak_tohex((unsigned char *)c->root, strlen(c->root), roothex);
    ak_tohex(s->view.snapshot_digest.bytes, 32, before);
    ak_buf_add(
        &raw,
        "{\"body\":{\"action\":\"changes\",\"anchor_dev\":\"%llu\",\"anchor_"
        "ino\":\"%llu\",\"before\":\"%s\",\"changes\":%s,\"generation\":"
        "\"%" PRIu64
        "\",\"kind\":\"%u\",\"new_state\":%s,\"root_path\":\"%s\"%s%s},"
        "\"format\":"
        "\"apkg-json-1\",\"requires\":[],\"schema\":\"1\",\"type\":\"plan\"}",
        (unsigned long long)c->binding.st_dev,
        (unsigned long long)c->binding.st_ino, before, p->changes,
        p->view.generation, (unsigned)kind, p->root_record, roothex,
        placed ? ",\"system\":" : "", placed ? placed : "");
    if (raw.bad) {
        code = raw.bad;
        if (code == APKG_LIMIT)
            ak_limit_fail(c, e, "the plan", c->root);
        goto done;
    }
    free(p->raw);
    p->raw = raw.data;
    raw.data = NULL;
    p->view.canonical.data = (unsigned char *)p->raw;
    p->view.canonical.size = strlen(p->raw);
    ak_hash(p->raw, p->view.canonical.size, &p->view.plan_digest);
    p->effects[0].kind = APKG_EFFECT_REPLACE;
    p->effects[0].destination.data =
        "Package tree changes (exact before/after records)";
    p->effects[0].destination.size = strlen(p->effects[0].destination.data);
    p->effects[0].record.data = (unsigned char *)p->changes;
    p->effects[0].record.size = strlen(p->changes);
    if (placed) {
        /* One more effect: the exact per-file records the digest covers. */
        apkg_effect_view *effects =
            calloc((size_t)p->view.effect_count + 1, sizeof *effects);
        static const char text[] =
            "System files placed in the root (per-file records)";
        char *label = ak_copy(text, sizeof text - 1);
        if (!effects || !label) {
            free(effects);
            free(label);
            code = APKG_NOMEM;
            goto done;
        }
        memcpy(effects, p->effects,
               (size_t)p->view.effect_count * sizeof *effects);
        free(p->effects);
        p->effects = effects;
        p->system = placed;
        placed = NULL;
        effects[p->view.effect_count].kind = APKG_EFFECT_REPLACE;
        effects[p->view.effect_count].destination.data = label;
        effects[p->view.effect_count].destination.size = strlen(label);
        effects[p->view.effect_count].record.data = (unsigned char *)p->system;
        effects[p->view.effect_count].record.size = strlen(p->system);
        p->view.effect_count++;
    }
    *out = p;
    p = NULL;
    code = APKG_OK;
done:
    free(placed);
    free(placed_installed);
    free(sources_field);
    for (i = 0; i < n; i++)
        if (packages)
            apkg_package_free(packages[i]);
    free(packages);
    ak_json_free(&list);
    free(state.data);
    free(changes.data);
    free(raw.data);
    apkg_plan_free(p);
    return code;
}

apkg_status ak_plan_records(apkg_ctx *c, const apkg_snapshot *s,
                            const char *entries, apkg_plan_kind kind,
                            const char *focus, apkg_plan **out,
                            apkg_error **e) {
    return ak_plan_records_heads(c, s, entries, kind, focus,
                                 s ? s->channel_heads : NULL,
                                 s ? s->qualification_records : NULL, NULL,
                                 NULL, out, e);
}
apkg_status ak_plan_heads(apkg_ctx *c, const apkg_snapshot *s,
                          const char *heads, const char *qualifications,
                          apkg_plan **out, apkg_error **e) {
    ak_json j = {0};
    int parsed = ak_json_parse(s->raw, s->view.source_record.size, &j);
    if (parsed)
        return parsed == -2 ? APKG_NOMEM : APKG_INVALID;
    char *entries =
        ak_slice(&j, ak_member(&j, ak_member(&j, 0, "body"), "installed"));
    ak_json_free(&j);
    if (!entries)
        return APKG_NOMEM;
    apkg_status code =
        ak_plan_records_heads(c, s, entries, APKG_PLAN_CHANNEL_ACCEPT, NULL,
                              heads, qualifications, NULL, NULL, out, e);
    free(entries);
    if (!code) {
        apkg_plan *p = *out;
        p->effects[0].kind = APKG_EFFECT_DATABASE;
        p->effects[0].destination.data = ".apkg/state#observations";
        p->effects[0].destination.size = strlen(p->effects[0].destination.data);
        p->effects[0].record.data = (unsigned char *)p->root_record;
        p->effects[0].record.size = strlen(p->root_record);
    }
    return code;
}
static apkg_status one(apkg_ctx *c, const apkg_snapshot *s, apkg_text name,
                       const apkg_package *nw, apkg_plan_kind kind,
                       apkg_plan **out, apkg_error **e) {
    ak_buf entries = {0};
    size_t i, found = 0;
    apkg_status code;
    char key[256];
    if (e)
        *e = NULL;
    if (!out)
        return APKG_INVALID;
    *out = NULL;
    if (!c || !s || !name.data || !name.size || name.size >= sizeof key ||
        memchr(name.data, 0, name.size))
        return APKG_INVALID;
    memcpy(key, name.data, name.size);
    key[name.size] = 0;
    if (!ak_valid_name(key))
        return APKG_INVALID;
    size_t matches = 0;
    for (i = 0; i < s->nrows; i++)
        if (!strcmp(key, s->rows[i].name.value.data) && ++matches > 1)
            return APKG_CONFLICT;
    entries.max = c->object_max;
    ak_buf_add(&entries, "[");
    for (i = 0; i < s->nrows; i++) {
        if (!strcmp(key, s->rows[i].name.value.data)) {
            apkg_package *old = NULL;
            found = 1;
            if (nw) {
                code = ak_verified_entry(c, s->records[i], &old);
                if (code) {
                    free(entries.data);
                    return code;
                }
                if (ak_package_unsigned(old) &&
                    strcmp(old->authority, nw->authority)) {
                    apkg_package_free(old);
                    free(entries.data);
                    return ak_fail(
                        e, APKG_TRUST,
                        "the installed package was migrated from the classic "
                        "client and is not authenticated; a signed package "
                        "of the same name does not replace it",
                        key);
                }
                int cmp = ak_version_compare(old->version, nw->version);
                int newer =
                    cmp == -1 || (cmp == 0 && nw->revision > old->revision);
                if (!newer) {
                    apkg_package_free(old);
                    free(entries.data);
                    return APKG_POLICY;
                }
                ak_entry_write(
                    &entries, nw,
                    s->rows[i].reason == APKG_REASON_DEPENDENCY ? "dependency"
                    : s->rows[i].reason == APKG_REASON_RECOMMENDATION
                        ? "recommendation"
                    : s->rows[i].reason == APKG_REASON_UNKNOWN ? "unrecorded"
                                                               : "explicit",
                    old);
                apkg_package_free(old);
            } else if (kind == APKG_PLAN_REPAIR) {
                ak_json entry = {0};
                int unsigned_entry;
                if (ak_json_parse(s->records[i], strlen(s->records[i]),
                                  &entry)) {
                    free(entries.data);
                    return errno == ENOMEM ? APKG_NOMEM : APKG_INVALID;
                }
                unsigned_entry = ak_entry_unsigned(&entry, 0);
                ak_json_free(&entry);
                if (unsigned_entry) {
                    /* Nothing authenticated exists to restore from. */
                    free(entries.data);
                    return ak_fail(
                        e, APKG_POLICY,
                        "the package was migrated from the classic client; "
                        "its delivered files were never retained, so it "
                        "cannot be repaired",
                        key);
                }
                ak_buf_add(&entries, "%s%s", entries.size > 1 ? "," : "",
                           s->records[i]);
            }
        } else
            ak_buf_add(&entries, "%s%s", entries.size > 1 ? "," : "",
                       s->records[i]);
    }
    ak_buf_add(&entries, "]");
    if (!found)
        code = APKG_NOT_FOUND;
    else if (entries.bad)
        code = entries.bad;
    else
        code = ak_plan_records(c, s, entries.data, kind, key, out, e);
    free(entries.data);
    if (!code && nw) {
        code = ak_plan_bind(c, *out, &nw, 1, e);
        if (code) {
            apkg_plan_free(*out);
            *out = NULL;
        }
    }
    return code;
}
apkg_status apkg_plan_remove(apkg_ctx *c, const apkg_snapshot *s,
                             apkg_text name, apkg_plan **out, apkg_error **e) {
    return one(c, s, name, NULL, APKG_PLAN_REMOVE, out, e);
}
apkg_status apkg_plan_repair(apkg_ctx *c, const apkg_snapshot *s,
                             apkg_text name, apkg_plan **out, apkg_error **e) {
    return one(c, s, name, NULL, APKG_PLAN_REPAIR, out, e);
}
apkg_status apkg_plan_upgrade(apkg_ctx *c, const apkg_snapshot *s,
                              const apkg_package *p, apkg_plan **out,
                              apkg_error **e) {
    if (!p) {
        if (out)
            *out = NULL;
        return APKG_INVALID;
    }
    apkg_text n = {p->name, strlen(p->name)};
    return one(c, s, n, p, APKG_PLAN_UPGRADE, out, e);
}
/* Rollback consumes an immutable local archive, never a remote version hint. */
/* The root_id of a retained transaction is one this root has carried:
 * `lineage` holds them (see renew.c). */
static apkg_status rollback_applicable(const apkg_snapshot *s,
                                       const ak_lineage *lineage,
                                       const char *after, size_t size) {
    ak_json j = {0}, current = {0};
    int parsed = ak_json_parse(after, size, &j);
    if (parsed)
        return parsed == -2 ? APKG_NOMEM : APKG_INVALID;
    apkg_status code = APKG_STALE;
    int b = ak_member(&j, 0, "body");
    uint64_t generation, package_generation;
    if (!ak_object(&j, "root") ||
        !ak_fields_optional(
            &j, b,
            (const char *const[]){"generation", "installed", "policy",
                                  "root_id", "target"},
            5,
            (const char *const[]){"channel_heads", "package_generation",
                                  "qualification_records", "sources"},
            4) ||
        !ak_sources_valid(&j, ak_member(&j, b, "sources")) ||
        ak_u64(&j, ak_member(&j, b, "generation"), &generation) ||
        !generation || generation > s->view.generation.value ||
        !ak_channel_heads_valid(&j, ak_member(&j, b, "channel_heads")))
        goto done;
    if (!ak_qualification_records_valid(
            &j, ak_member(&j, b, "qualification_records"))) {
        if (errno == ENOMEM)
            code = APKG_NOMEM;
        goto done;
    }
    package_generation = generation;
    int pg = ak_member(&j, b, "package_generation");
    if (pg >= 0 && (ak_u64(&j, pg, &package_generation) ||
                    !package_generation || package_generation > generation))
        goto done;
    if (package_generation != s->package_generation)
        goto done;
    parsed = ak_json_parse(s->raw, s->view.source_record.size, &current);
    if (parsed) {
        code = parsed == -2 ? APKG_NOMEM : APKG_INVALID;
        goto done;
    }
    int cb = ak_member(&current, 0, "body");
    {
        char id[33];
        if (ak_string(&j, ak_member(&j, b, "root_id"), id, sizeof id) ||
            !ak_lineage_has(lineage, id))
            goto done;
    }
    const char *fields[] = {"installed", "policy", "target"};
    for (size_t k = 0; k < 3; k++) {
        int a = ak_member(&j, b, fields[k]),
            x = ak_member(&current, cb, fields[k]);
        size_t n = j.tokens[a].end - j.tokens[a].start;
        if (n != current.tokens[x].end - current.tokens[x].start ||
            memcmp(j.text + j.tokens[a].start,
                   current.text + current.tokens[x].start, n))
            goto done;
    }
    code = APKG_OK;
done:
    ak_json_free(&j);
    ak_json_free(&current);
    return code;
}
/* 1 when a later package change has committed since this journal's result:
 * the package generation only grows, so rollback refuses the journal for
 * good. A result of the current generation can match the state again, after
 * a policy change is undone for instance, and one that cannot be read is not
 * judged: 0. -1 without memory. */
static int history_dead(const apkg_snapshot *s, const char *after,
                        size_t size) {
    ak_json j = {0};
    uint64_t generation, package_generation;
    int dead = 0, b, pg, parsed = ak_json_parse(after, size, &j);
    if (parsed)
        return parsed == -2 ? -1 : 0;
    b = ak_member(&j, 0, "body");
    if (ak_object(&j, "root") &&
        !ak_u64(&j, ak_member(&j, b, "generation"), &generation) &&
        generation) {
        package_generation = generation;
        pg = ak_member(&j, b, "package_generation");
        if (pg < 0 || (!ak_u64(&j, pg, &package_generation) &&
                       package_generation &&
                       package_generation <= generation))
            dead = package_generation < s->package_generation;
    }
    ak_json_free(&j);
    return dead;
}
/* Removes a tree that no name reaches any more. The names of a drawer are
 * read before anything in it is removed: a DOS directory scan does not
 * survive deletions made under it. A file that forbids Delete is still the
 * engine's to remove. */
static int history_remove(const char *path, unsigned depth) {
    struct stat st;
    struct dirent *entry;
    char *names = NULL, *child;
    size_t used = 0, room = 0, at;
    int bad = 0;
    DIR *d;
    if (lstat(path, &st))
        return errno == ENOENT ? 0 : -1;
    pkg_fs_unprotect(path);
    if (!S_ISDIR(st.st_mode))
        return unlink(path);
    if (depth > 128)
        return -1;
    if ((st.st_mode & 0700) != 0700)
        (void)chmod(path, (st.st_mode & 0777) | 0700);
    d = opendir(path);
    if (!d)
        return -1;
    errno = 0;
    while ((entry = readdir(d))) {
        size_t n = strlen(entry->d_name) + 1;
        if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..")) {
            if (used + n > room) {
                size_t grown = room ? room * 2 : 4096;
                char *next;
                while (grown < used + n)
                    grown *= 2;
                next = realloc(names, grown);
                if (!next) {
                    bad = 1;
                    break;
                }
                names = next;
                room = grown;
            }
            memcpy(names + used, entry->d_name, n);
            used += n;
        }
        errno = 0;
    }
    if (errno)
        bad = 1;
    closedir(d);
    /* Everything that can go goes, whatever else refuses. */
    for (at = 0; at < used; at += strlen(names + at) + 1) {
        size_t n = strlen(path) + strlen(names + at) + 2;
        child = malloc(n);
        if (!child) {
            bad = 1;
            break;
        }
        snprintf(child, n, "%s/%s", path, names + at);
        if (history_remove(child, depth + 1))
            bad = 1;
        free(child);
    }
    free(names);
    return bad ? -1 : rmdir(path);
}
/* Caller holds the mutation lock and a READY snapshot. A journal that
 * rollback can never use again goes. One is first renamed out of the history
 * names, so that a removal cut short leaves no half journal where rollback
 * looks, and what such a removal left is finished here. A journal that cannot
 * be read stays, and so does one whose old tree something still holds: on
 * AROS a program started from a package keeps its drawer through the upgrade
 * that moved it here. One journal that refuses does not keep the others; the
 * first failure is the answer. */
apkg_status ak_history_prune(apkg_ctx *c, const apkg_snapshot *s,
                             uint64_t *journals) {
    char parent[AK_PATH], history[AK_PATH], pruned[AK_PATH], path[AK_PATH],
        file[AK_PATH], (*names)[AK_HISTORY_NAME] = NULL;
    size_t count = 0, capacity = 0, seen = 0, hn, pn;
    size_t max = ak_object_limit(c);
    struct dirent *entry;
    apkg_status code = APKG_OK;
    DIR *d;
    const char *leaf = strrchr(c->root, '/');
    if (!leaf)
        leaf = strrchr(c->root, ':');
    leaf = leaf ? leaf + 1 : c->root;
    if (ak_parent(c->root, parent))
        return APKG_UNSUPPORTED;
    if (snprintf(history, sizeof history, "%s.apkg-history.", leaf) >=
            AK_HISTORY_NAME - 32 ||
        snprintf(pruned, sizeof pruned, "%s.apkg-pruned.", leaf) >=
            AK_HISTORY_NAME - 32)
        return APKG_LIMIT;
    hn = strlen(history);
    pn = strlen(pruned);
    d = opendir(parent);
    if (!d)
        return APKG_IO;
    errno = 0;
    /* A directory too large to read through is pruned as far as it was read. */
    while (!code && ++seen <= 100000 && count < 4096 && (entry = readdir(d))) {
        unsigned char id[16];
        size_t n = strlen(entry->d_name);
        if ((n == hn + 32 && !strncmp(entry->d_name, history, hn) &&
             !ak_hex(entry->d_name + hn, id, 16)) ||
            (n == pn + 32 && !strncmp(entry->d_name, pruned, pn) &&
             !ak_hex(entry->d_name + pn, id, 16))) {
            if (count == capacity) {
                size_t grown = capacity ? capacity * 2 : 64;
                char (*next)[AK_HISTORY_NAME] = calloc(grown, AK_HISTORY_NAME);
                if (!next) {
                    code = APKG_NOMEM;
                    break;
                }
                if (count)
                    memcpy(next, names, count * AK_HISTORY_NAME);
                free(names);
                names = next;
                capacity = grown;
            }
            strcpy(names[count++], entry->d_name);
        }
        errno = 0;
    }
    if (!code && errno)
        code = APKG_IO;
    closedir(d);
    for (size_t i = 0; i < count && code != APKG_NOMEM; i++) {
        struct stat st;
        if (ak_path(path, parent, names[i])) {
            if (!code)
                code = APKG_LIMIT;
            continue;
        }
        if (lstat(path, &st) || !S_ISDIR(st.st_mode) ||
            pkg_fs_path_is_link(path) != 0)
            continue;
        if (!strncmp(names[i], history, hn)) {
            unsigned char *after = NULL;
            size_t size = 0;
            char aside[AK_PATH], name[AK_HISTORY_NAME], held[AK_PATH];
            int dead;
            errno = 0;
            if (ak_path(file, path, "new-state") ||
                ak_read(file, &after, &size, max)) {
                if (errno == ENOMEM)
                    code = APKG_NOMEM;
                continue;
            }
            dead = history_dead(s, (const char *)after, size);
            free(after);
            if (dead < 0)
                code = APKG_NOMEM;
            if (dead <= 0 || ak_held(path, held, sizeof held) != 0)
                continue;
            snprintf(name, sizeof name, "%s%s", pruned, names[i] + hn);
            if (ak_path(aside, parent, name)) {
                if (!code)
                    code = APKG_LIMIT;
                continue;
            }
            if (ak_exists(aside) != 0 || rename(path, aside) ||
                ak_sync_dir(parent)) {
                if (!code)
                    code = APKG_IO;
                continue;
            }
            strcpy(path, aside);
        }
        if (history_remove(path, 0)) {
            if (!code)
                code = APKG_IO;
        } else if (journals)
            ++*journals;
    }
    free(names);
    if (count && ak_sync_dir(parent) && !code)
        code = APKG_IO;
    return code;
}
apkg_status apkg_plan_rollback(apkg_ctx *c, const apkg_snapshot *s,
                               apkg_text history, apkg_plan **out,
                               apkg_error **e) {
    char path[AK_PATH], prefix[AK_PATH], file[AK_PATH], sha[65], before[65];
    unsigned char *intent = NULL, *digest = NULL, *old = NULL, *after = NULL;
    size_t in = 0, dn = 0, on = 0, an = 0;
    ak_json plan = {0}, root = {0};
    apkg_plan *p = NULL;
    apkg_digest h;
    apkg_status code = APKG_INVALID;
    char *entries = NULL;
    ak_lineage lineage = {0};
    ak_buf changes = {0}, raw = {0};
    size_t i, index = 0;
    int b, arr;
    if (e)
        *e = NULL;
    if (!out)
        return APKG_INVALID;
    *out = NULL;
    if (!c || !s || !history.data || !history.size ||
        history.size >= sizeof path || memchr(history.data, 0, history.size))
        return APKG_INVALID;
    memcpy(path, history.data, history.size);
    path[history.size] = 0;
    {
        char canonical[AK_PATH];
        /* A journal that a later package change ended is removed: the name
         * of one of this root's journals says what it was. */
        if (ak_exists(path) == 0) {
            char folder[AK_PATH], name[AK_PATH];
            const char *last = strrchr(path, '/');
            unsigned char decoded[16];
            size_t n;
            if (!last)
                last = strrchr(path, ':');
            if (last && !ak_parent(path, folder) &&
                !pkg_fs_canonical_dir(folder, canonical, sizeof canonical) &&
                !ak_path(name, canonical, last + 1) &&
                snprintf(prefix, sizeof prefix, "%s.apkg-history.", c->root) <
                    (int)sizeof prefix &&
                (n = strlen(prefix)) && !strncmp(name, prefix, n) &&
                strlen(name) == n + 32 && !ak_hex(name + n, decoded, 16))
                return APKG_STALE;
            return APKG_INVALID;
        }
        errno = 0;
        if (pkg_fs_path_is_link(path) != 0 ||
            pkg_fs_canonical_dir(path, canonical, sizeof canonical))
            return errno == ENOMEM ? APKG_NOMEM : APKG_INVALID;
        strcpy(path, canonical);
    }
    if (snprintf(prefix, sizeof prefix, "%s.apkg-history.", c->root) >=
        (int)sizeof prefix)
        return APKG_LIMIT;
    if (strncmp(path, prefix, strlen(prefix)) ||
        strlen(path) != strlen(prefix) + 32 ||
        ak_hex(path + strlen(prefix), h.bytes, 16) ||
        pkg_fs_path_is_link(path) != 0)
        return APKG_INVALID;
    size_t max =
        ak_object_limit(c);
    changes.max = raw.max = max;
    errno = 0;
    if (ak_path(file, path, "plan") || ak_read(file, &intent, &in, max) ||
        ak_path(file, path, "plan-sha") || ak_read(file, &digest, &dn, 64) ||
        dn != 64 || ak_path(file, path, "old-state") ||
        ak_read(file, &old, &on, max) || ak_path(file, path, "new-state") ||
        ak_read(file, &after, &an, max) || ak_path(file, path, "decision") ||
        ak_exists(file) != 1) {
        code = errno == ENOMEM ? APKG_NOMEM : APKG_RECOVERY_REQUIRED;
        goto done;
    }
    code = ak_lineage_read(c, s, &lineage);
    if (!code)
        code = rollback_applicable(s, &lineage, (char *)after, an);
    if (code)
        goto done;
    ak_hash(intent, in, &h);
    ak_tohex(h.bytes, 32, sha);
    if (memcmp(digest, sha, 64)) {
        code = APKG_INTEGRITY;
        goto done;
    }
    if (ak_json_parse(intent, in, &plan) || !ak_object(&plan, "plan") ||
        ak_json_parse(old, on, &root) || !ak_object(&root, "root")) {
        code = errno == ENOMEM ? APKG_NOMEM : APKG_INVALID;
        goto done;
    }
    b = ak_member(&plan, 0, "body");
    uint64_t historical_kind;
    int kind_token = ak_member(&plan, b, "kind");
    if (kind_token >= 0 && !ak_u64(&plan, kind_token, &historical_kind) &&
        (historical_kind == APKG_PLAN_CHANNEL_ACCEPT ||
         historical_kind == APKG_PLAN_POLICY ||
         historical_kind == APKG_PLAN_SOURCES ||
         historical_kind == APKG_PLAN_ROOT_RENEW)) {
        code = APKG_POLICY;
        goto done;
    }
    if (ak_member(&plan, b, "system") >= 0) {
        /* Placement kept no before-image: there is nothing to go back to. */
        code = ak_fail(e, APKG_UNSUPPORTED,
                       "a system package transaction cannot be rolled back",
                       path);
        goto done;
    }
    int recorded_after = ak_member(&plan, b, "new_state");
    if (recorded_after < 0 ||
        plan.tokens[recorded_after].end - plan.tokens[recorded_after].start !=
            an ||
        memcmp(plan.text + plan.tokens[recorded_after].start, after, an)) {
        code = APKG_INTEGRITY;
        goto done;
    }
    ak_hash(old, on, &h);
    ak_tohex(h.bytes, 32, sha);
    if (ak_string(&plan, ak_member(&plan, b, "before"), before,
                  sizeof before) ||
        strcmp(sha, before)) {
        code = APKG_INTEGRITY;
        goto done;
    }
    {
        char id[33], target[32], *policy = NULL;
        int rb = ak_member(&root, 0, "body");
        policy = ak_slice(&root, ak_member(&root, rb, "policy"));
        if (!policy) {
            code = APKG_NOMEM;
            goto done;
        }
        int bad = ak_string(&root, ak_member(&root, rb, "root_id"), id,
                            sizeof id) ||
                  !ak_lineage_has(&lineage, id) ||
                  ak_string(&root, ak_member(&root, rb, "target"), target,
                            sizeof target) ||
                  strcmp(target, s->target) || strcmp(policy, s->policy);
        free(policy);
        if (bad) {
            code = APKG_POLICY;
            goto done;
        }
        entries = ak_slice(&root, ak_member(&root, rb, "installed"));
    }
    if (!entries) {
        code = APKG_NOMEM;
        goto done;
    }
    code = ak_plan_records(c, s, entries, APKG_PLAN_ROLLBACK, NULL, &p, e);
    if (code)
        goto done;
    arr = ak_member(&plan, b, "changes");
    if (arr >= 0) {
        ak_buf_add(&changes, "[");
        for (i = (size_t)arr + 1; i < plan.tokens[arr].next;
             i = plan.tokens[i].next, index++) {
            char name[256], livepath[AK_PATH], backup[AK_PATH], leaf[64],
                *live = NULL, *was = NULL, *next = NULL, *desired_tree = NULL;
            ak_json wasj = {0}, nextj = {0};
            ak_identity binding = {0};
            if (ak_string(&plan, ak_member(&plan, (int)i, "name"), name,
                          sizeof name) ||
                !ak_valid_name(name) || ak_path(livepath, c->root, name)) {
                code = APKG_INVALID;
                goto done;
            }
            was = ak_slice(&plan, ak_member(&plan, (int)i, "before"));
            next = ak_slice(&plan, ak_member(&plan, (int)i, "next"));
            if (!was || !next) {
                code = APKG_NOMEM;
                free(was);
                free(next);
                goto done;
            }
            /* Old payloads must still be retained and match the approved
             * archive. */
            if (strcmp(was, "null")) {
                char *retained = NULL;
                ak_identity held;
                snprintf(leaf, sizeof leaf, "old-%zu", index);
                if (ak_path(backup, path, leaf)) {
                    code = APKG_LIMIT;
                } else
                    code = ak_tree_read(backup, max, &retained, &held);
                if (!code && strcmp(retained, was))
                    code = APKG_INTEGRITY;
                free(retained);
                if (code) {
                    free(was);
                    free(next);
                    goto done;
                }
            }
            code = ak_tree_read(livepath, max, &live, &binding);
            if (!code && (ak_json_parse(was, strlen(was), &wasj) ||
                          ak_json_parse(next, strlen(next), &nextj)))
                code = errno == ENOMEM ? APKG_NOMEM : APKG_INVALID;
            if (!code)
                code = desired(live, &nextj, &wasj, NULL,
                               !strcmp(was, "null") ? APKG_PLAN_REMOVE
                                                    : APKG_PLAN_ROLLBACK,
                               max, &desired_tree);
            if (!code)
                ak_buf_add(
                    &changes,
                    "%s{\"before\":%s,\"dev\":\"%llu\",\"ino\":\"%llu\","
                    "\"name\":\"%s\",\"next\":%s}",
                    index ? "," : "", live, (unsigned long long)binding.st_dev,
                    (unsigned long long)binding.st_ino, name, desired_tree);
            free(live);
            free(was);
            free(next);
            free(desired_tree);
            ak_json_free(&wasj);
            ak_json_free(&nextj);
            if (code)
                goto done;
        }
        ak_buf_add(&changes, "]");
        if (changes.bad) {
            code = changes.bad;
            goto done;
        }
        /* Replace only the changes token, retaining all other canonical bytes.
         */
        ak_json generated = {0};
        if (ak_json_parse(p->raw, p->view.canonical.size, &generated)) {
            code = APKG_NOMEM;
            goto done;
        }
        int ct =
            ak_member(&generated, ak_member(&generated, 0, "body"), "changes");
        ak_buf_add(&raw, "%.*s%s%s", (int)generated.tokens[ct].start, p->raw,
                   changes.data, p->raw + generated.tokens[ct].end);
        ak_json_free(&generated);
        if (raw.bad) {
            code = raw.bad;
            goto done;
        }
        free(p->raw);
        p->raw = raw.data;
        raw.data = NULL;
        free(p->changes);
        p->changes = changes.data;
        changes.data = NULL;
        p->view.canonical.data = (unsigned char *)p->raw;
        p->view.canonical.size = strlen(p->raw);
        ak_hash(p->raw, p->view.canonical.size, &p->view.plan_digest);
        p->effects[0].record.data = (unsigned char *)p->changes;
        p->effects[0].record.size = strlen(p->changes);
    } else if (!ak_equal(&plan, ak_member(&plan, b, "action"), "install")) {
        code = APKG_UNSUPPORTED;
        goto done;
    }
    *out = p;
    p = NULL;
    code = APKG_OK;
done:
    free(intent);
    free(digest);
    free(old);
    free(after);
    free(entries);
    ak_lineage_free(&lineage);
    free(changes.data);
    free(raw.data);
    ak_json_free(&plan);
    ak_json_free(&root);
    apkg_plan_free(p);
    return code;
}

/* Select by validated package generation/content, never filename order, mtime
 * or an older transaction merely mentioning the requested package. */
apkg_status apkg_plan_rollback_last(apkg_ctx *c, const apkg_snapshot *s,
                                    apkg_text name, apkg_plan **out,
                                    apkg_error **error) {
    if (error) *error = NULL;
    if (!out) return APKG_INVALID;
    *out = NULL;
    if (!c || !s || name.size >= 256 || (name.size &&
        (!name.data || memchr(name.data, 0, name.size)))) return APKG_INVALID;
    char wanted[256] = "";
    if (name.size) {
        memcpy(wanted, name.data, name.size);
        if (!ak_valid_name(wanted)) return APKG_INVALID;
    }
    if (c->mode != APKG_WRITE) return APKG_POLICY;
    if (s->view.state != APKG_ROOT_READY)
        return s->view.state == APKG_ROOT_PENDING ? APKG_RECOVERY_REQUIRED : APKG_POLICY;
    if (!ak_same_snapshot(c, s)) return APKG_STALE;
    char parent[AK_PATH], prefix[AK_PATH], path[AK_PATH], file[AK_PATH],
         selected[AK_PATH] = "";
    if (ak_parent(c->root, parent)) return APKG_UNSUPPORTED;
    const char *leaf = strrchr(c->root, '/');
    if (!leaf) leaf = strrchr(c->root, ':');
    leaf = leaf ? leaf + 1 : c->root;
    if (snprintf(prefix, sizeof prefix, "%s.apkg-history.", leaf) >= (int)sizeof prefix)
        return APKG_LIMIT;
    DIR *directory = opendir(parent);
    if (!directory) return APKG_IO;
    size_t max = ak_object_limit(c);
    size_t seen = 0, candidates = 0, applicable = 0;
    int selected_matches = 0;
    ak_lineage lineage;
    apkg_status code = ak_lineage_read(c, s, &lineage);
    if (code) {
        closedir(directory);
        return code;
    }
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(directory);
        if (!entry) { if (errno) code = APKG_IO; break; }
        if (++seen > 100000) { code = APKG_LIMIT; break; }
        size_t length = strlen(prefix);
        apkg_digest digest;
        if (strncmp(entry->d_name, prefix, length) ||
            strlen(entry->d_name) != length + 32 ||
            ak_hex(entry->d_name + length, digest.bytes, 16)) continue;
        if (++candidates > 4096) { code = APKG_LIMIT; break; }
        unsigned char *after = NULL, *intent = NULL, *hash = NULL;
        size_t after_size = 0, intent_size = 0, hash_size = 0;
        ak_json plan = {0};
        if (ak_path(path, parent, entry->d_name) || pkg_fs_path_is_link(path) != 0 ||
            ak_path(file, path, "new-state") || ak_read(file, &after, &after_size, max)) {
            code = errno == ENOMEM ? APKG_NOMEM : errno == EFBIG ? APKG_LIMIT : APKG_RECOVERY_REQUIRED;
            goto candidate_done;
        }
        code = rollback_applicable(s, &lineage, (const char *)after,
                                   after_size);
        if (code == APKG_STALE) { code = APKG_OK; goto candidate_done; }
        if (code) goto candidate_done;
        if (ak_path(file, path, "plan") || ak_read(file, &intent, &intent_size, max) ||
            ak_path(file, path, "plan-sha") || ak_read(file, &hash, &hash_size, 64) ||
            ak_path(file, path, "decision") || ak_exists(file) != 1) {
            code = errno == ENOMEM ? APKG_NOMEM : errno == EFBIG ? APKG_LIMIT : APKG_RECOVERY_REQUIRED;
            goto candidate_done;
        }
        char expected[65];
        ak_hash(intent, intent_size, &digest);
        ak_tohex(digest.bytes, 32, expected);
        if (hash_size != 64 || memcmp(hash, expected, 64)) {
            code = APKG_INTEGRITY; goto candidate_done;
        }
        int parsed = ak_json_parse(intent, intent_size, &plan);
        if (parsed || !ak_object(&plan, "plan")) {
            code = parsed == -2 ? APKG_NOMEM : APKG_INVALID; goto candidate_done;
        }
        int body = ak_member(&plan, 0, "body");
        int token = ak_member(&plan, body, "kind");
        uint64_t kind = APKG_PLAN_INSTALL;
        if (token >= 0) {
            if (ak_u64(&plan, token, &kind) || kind > APKG_PLAN_ROOT_RENEW) {
                code = APKG_UNSUPPORTED; goto candidate_done;
            }
        } else if (ak_equal(&plan, ak_member(&plan, body, "action"), "initialize"))
            kind = APKG_PLAN_INITIALIZE;
        else if (!ak_equal(&plan, ak_member(&plan, body, "action"), "install")) {
            code = APKG_UNSUPPORTED; goto candidate_done;
        }
        if (kind == APKG_PLAN_INITIALIZE || kind == APKG_PLAN_CHANNEL_ACCEPT ||
            kind == APKG_PLAN_POLICY || kind == APKG_PLAN_SOURCES ||
            kind == APKG_PLAN_ROOT_RENEW) goto candidate_done;
        if (++applicable > 1) { code = APKG_CONFLICT; goto candidate_done; }
        strcpy(selected, path);
        selected_matches = !*wanted;
        int changes = ak_member(&plan, body, "changes");
        if (changes >= 0 && plan.tokens[changes].type == '[') {
            for (size_t i = (size_t)changes + 1; i < plan.tokens[changes].next; i = plan.tokens[i].next)
                if (ak_equal(&plan, ak_member(&plan, (int)i, "name"), wanted)) selected_matches = 1;
            /* A system package takes part through its placement records;
             * naming it finds the transaction, which then refuses. */
            int placed = ak_member(&plan, body, "system");
            if (placed >= 0 && plan.tokens[placed].type == '[')
                for (size_t i = (size_t)placed + 1; i < plan.tokens[placed].next; i = plan.tokens[i].next)
                    if (ak_equal(&plan, ak_member(&plan, (int)i, "name"), wanted)) selected_matches = 1;
        } else {
            int package = ak_member(&plan, body, "package");
            int pb = ak_member(&plan, package, "body");
            if (ak_equal(&plan, ak_member(&plan, body, "name"), wanted) ||
                ak_equal(&plan, ak_member(&plan, body, "target_path"), wanted) ||
                ak_equal(&plan, ak_member(&plan, pb, "name"), wanted)) selected_matches = 1;
        }
candidate_done:
        free(after); free(intent); free(hash); ak_json_free(&plan);
        if (code) break;
    }
    if (closedir(directory) && !code) code = APKG_IO;
    ak_lineage_free(&lineage);
    if (!code && (!applicable || !selected_matches)) code = APKG_NOT_FOUND;
    if (!code) {
        apkg_text history = {selected, strlen(selected)};
        code = apkg_plan_rollback(c, s, history, out, error);
    }
    if (code && error && !*error)
        code = ak_fail(error, code, "latest package rollback is unavailable, ambiguous or invalid", wanted);
    return code;
}
