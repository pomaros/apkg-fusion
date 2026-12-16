/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Tomasz Staniak
 * Copyright (c) 2026 John Knipper
 *
 * A new identity for a copied root.
 *
 * A distribution medium carries registered roots, and every installation
 * copied from it starts with the same root_id. Renewal replaces that id with
 * a fresh random one through an ordinary state-only plan: the same journal,
 * approval and recovery as a trust policy or source list change, with the
 * installed records, policy, channel floors, observations and sources kept
 * byte for byte. Only the plan kind is new; recovery does not read it.
 *
 * Rollback binds a retained transaction to the root through root_id. The
 * renewals in the root's own history say which identities it carried
 * before, so a transaction committed under one of them can still be rolled
 * back (ak_lineage_read). */
#define _POSIX_C_SOURCE 200809L
#include "apkg_client.h"
#include "internal.h"
#include "pkg_fs.h"
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

/* Retained transactions examined at most, as rollback-last does. */
#define LINEAGE_CANDIDATES 4096u
#define LINEAGE_ENTRIES 100000u

static int lineage_add(ak_lineage *l, const char *hex) {
    if (ak_lineage_has(l, hex))
        return 0;
    if (l->count == l->capacity) {
        size_t next = l->capacity ? l->capacity * 2 : 8;
        char(*ids)[33] = realloc(l->ids, next * sizeof *ids);
        if (!ids)
            return -1;
        l->ids = ids;
        l->capacity = next;
    }
    memcpy(l->ids[l->count++], hex, 33);
    return 0;
}
int ak_lineage_has(const ak_lineage *l, const char *hex) {
    for (size_t i = 0; i < l->count; i++)
        if (!strcmp(l->ids[i], hex))
            return 1;
    return 0;
}
void ak_lineage_free(ak_lineage *l) {
    free(l->ids);
    free(l->edges);
    memset(l, 0, sizeof *l);
}
static int root_id_of(const char *text, size_t n, char out[33]) {
    ak_json j = {0};
    int parsed = ak_json_parse(text, n, &j);
    if (parsed)
        return parsed == -2 ? -2 : -1;
    int bad = !ak_object(&j, "root") ||
              ak_string(&j, ak_member(&j, ak_member(&j, 0, "body"), "root_id"),
                        out, 33) ||
              strlen(out) != 32;
    ak_json_free(&j);
    return bad ? -1 : 0;
}
/* One retained transaction: a committed renewal adds the edge old -> new.
 * Anything else, or a record that does not verify, adds nothing. */
static apkg_status lineage_entry(const char *path, size_t max, ak_lineage *l) {
    char file[AK_PATH], sha[65], before[65], from[33], to[33];
    unsigned char *intent = NULL, *digest = NULL, *old = NULL;
    size_t in = 0, dn = 0, on = 0;
    ak_json plan = {0};
    apkg_digest h;
    apkg_status code = APKG_OK;
    uint64_t kind;
    errno = 0;
    if (ak_path(file, path, "decision") || ak_exists(file) != 1 ||
        ak_path(file, path, "plan") || ak_read(file, &intent, &in, max) ||
        ak_path(file, path, "plan-sha") || ak_read(file, &digest, &dn, 64) ||
        dn != 64) {
        code = errno == ENOMEM ? APKG_NOMEM : APKG_OK;
        goto done;
    }
    ak_hash(intent, in, &h);
    ak_tohex(h.bytes, 32, sha);
    if (memcmp(digest, sha, 64))
        goto done;
    int parsed = ak_json_parse(intent, in, &plan);
    if (parsed) {
        code = parsed == -2 ? APKG_NOMEM : APKG_OK;
        goto done;
    }
    int body = ak_member(&plan, 0, "body"), kt = ak_member(&plan, body, "kind"),
        ns = ak_member(&plan, body, "new_state");
    if (!ak_object(&plan, "plan") || kt < 0 || ak_u64(&plan, kt, &kind) ||
        kind != APKG_PLAN_ROOT_RENEW || ns < 0 ||
        ak_string(&plan, ak_member(&plan, body, "before"), before,
                  sizeof before))
        goto done;
    if (ak_path(file, path, "old-state") || ak_read(file, &old, &on, max)) {
        code = errno == ENOMEM ? APKG_NOMEM : APKG_OK;
        goto done;
    }
    ak_hash(old, on, &h);
    ak_tohex(h.bytes, 32, sha);
    if (strcmp(sha, before))
        goto done;
    parsed = root_id_of((const char *)old, on, from);
    if (!parsed)
        parsed = root_id_of(plan.text + plan.tokens[ns].start,
                            plan.tokens[ns].end - plan.tokens[ns].start, to);
    if (parsed == -2) {
        code = APKG_NOMEM;
        goto done;
    }
    if (parsed || !strcmp(from, to))
        goto done;
    if (l->edge_count == l->edge_capacity) {
        size_t next = l->edge_capacity ? l->edge_capacity * 2 : 8;
        char(*edges)[2][33] = realloc(l->edges, next * sizeof *edges);
        if (!edges) {
            code = APKG_NOMEM;
            goto done;
        }
        l->edges = edges;
        l->edge_capacity = next;
    }
    memcpy(l->edges[l->edge_count][0], from, 33);
    memcpy(l->edges[l->edge_count][1], to, 33);
    l->edge_count++;
done:
    free(intent);
    free(digest);
    free(old);
    ak_json_free(&plan);
    return code;
}
apkg_status ak_lineage_read(apkg_ctx *c, const apkg_snapshot *s,
                            ak_lineage *out) {
    char parent[AK_PATH], prefix[AK_PATH], path[AK_PATH], current[33];
    size_t seen = 0, candidates = 0;
    apkg_status code = APKG_OK;
    memset(out, 0, sizeof *out);
    ak_tohex(s->view.root_id.bytes, 16, current);
    if (lineage_add(out, current))
        return APKG_NOMEM;
    if (ak_parent(c->root, parent))
        return APKG_OK;
    const char *leaf = strrchr(c->root, '/');
    if (!leaf)
        leaf = strrchr(c->root, ':');
    leaf = leaf ? leaf + 1 : c->root;
    if (snprintf(prefix, sizeof prefix, "%s.apkg-history.", leaf) >=
        (int)sizeof prefix)
        return APKG_LIMIT;
    size_t length = strlen(prefix),
           max = ak_object_limit(c);
    DIR *directory = opendir(parent);
    if (!directory)
        return errno == ENOENT ? APKG_OK : APKG_IO;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(directory);
        unsigned char id[16];
        if (!entry) {
            if (errno)
                code = APKG_IO;
            break;
        }
        if (++seen > LINEAGE_ENTRIES) {
            code = APKG_LIMIT;
            break;
        }
        if (strncmp(entry->d_name, prefix, length) ||
            strlen(entry->d_name) != length + 32 ||
            ak_hex(entry->d_name + length, id, 16))
            continue;
        if (++candidates > LINEAGE_CANDIDATES) {
            code = APKG_LIMIT;
            break;
        }
        if (ak_path(path, parent, entry->d_name) ||
            pkg_fs_path_is_link(path) != 0)
            continue;
        code = lineage_entry(path, max, out);
        if (code)
            break;
    }
    if (closedir(directory) && !code)
        code = APKG_IO;
    /* Walk back from the current identity: each renewal whose new identity
     * this root has carried adds the one it replaced. */
    for (int grown = 1; !code && grown;) {
        grown = 0;
        for (size_t i = 0; i < out->edge_count; i++)
            if (ak_lineage_has(out, out->edges[i][1]) &&
                !ak_lineage_has(out, out->edges[i][0])) {
                if (lineage_add(out, out->edges[i][0])) {
                    code = APKG_NOMEM;
                    break;
                }
                grown = 1;
            }
    }
    if (code)
        ak_lineage_free(out);
    return code;
}

apkg_status apkg_plan_root_renew(apkg_ctx *c, const apkg_snapshot *s,
                                 apkg_plan **out, apkg_error **e) {
    ak_json root = {0};
    unsigned char random[16];
    char id[33], *entries;
    apkg_status code;
    if (e)
        *e = NULL;
    if (!out)
        return APKG_INVALID;
    *out = NULL;
    if (!c || !s)
        return APKG_INVALID;
    if (c->mode != APKG_WRITE)
        return APKG_POLICY;
    if (s->view.state != APKG_ROOT_READY)
        return s->view.state == APKG_ROOT_PENDING
                   ? ak_fail(e, APKG_RECOVERY_REQUIRED,
                             "the root has an unfinished transaction; recover "
                             "it first",
                             c->root)
               : s->view.state == APKG_ROOT_ABSENT
                   ? ak_fail(e, APKG_NOT_FOUND, "no package root here",
                             c->root)
                   : ak_fail(e, APKG_POLICY, "not a ready package root",
                             c->root);
    do {
        if (pkg_fs_random(random, sizeof random))
            return ak_fail(e, APKG_IO, "no random root identity", c->root);
    } while (!memcmp(random, s->view.root_id.bytes, 16));
    ak_tohex(random, 16, id);
    int parsed = ak_json_parse(s->raw, s->view.source_record.size, &root);
    if (parsed)
        return parsed == -2 ? APKG_NOMEM : APKG_INVALID;
    entries = ak_slice(&root, ak_member(&root, ak_member(&root, 0, "body"),
                                        "installed"));
    ak_json_free(&root);
    if (!entries)
        return APKG_NOMEM;
    code = ak_plan_state(c, s, entries, APKG_PLAN_ROOT_RENEW, NULL,
                         s->channel_heads, s->qualification_records, NULL,
                         NULL, id, out, e);
    free(entries);
    if (!code) {
        apkg_plan *p = *out;
        p->effects[0].kind = APKG_EFFECT_DATABASE;
        p->effects[0].destination.data = ".apkg/state#root_id";
        p->effects[0].destination.size = strlen(p->effects[0].destination.data);
        p->effects[0].record.data = (unsigned char *)p->root_record;
        p->effects[0].record.size = strlen(p->root_record);
    }
    if (code && e && !*e)
        ak_fail(e, code, "root identity renewal refused", c->root);
    return code;
}

/* ---- root-renew ROOT [--if-copied] [--stage-work WORK]
 *                     [--yes | --confirm DIGEST] ---------------------------
 *
 * Beside the root, ROOT.apkg-identity records the identity a renewal gave
 * and the physical root it gave it to. It is not root state: nothing reads
 * it but --if-copied, which renews only when the record is missing or
 * names another identity or another physical root, as a copy of a root
 * (and a medium built without renewal) has. On AROS the physical identity
 * mixes the volume name and creation date with the drawer's object key, so
 * a freshly formatted installation target never matches the medium. A
 * byte-for-byte copy of an already renewed volume does match and is not
 * detected; such images must be made before the first renewal. */
#define MARKER_MAX 256u

static int marker_path(const apkg_ctx *c, char out[AK_PATH]) {
    return snprintf(out, AK_PATH, "%s.apkg-identity", c->root) >= AK_PATH
               ? -1
               : 0;
}
static int marker_text(const apkg_ctx *c, const char *id, char *out,
                       size_t n) {
    int r = snprintf(out, n, "apkg-root-identity-1\nroot_id=%s\ndev=%llu\nino=%llu\n",
                     id, (unsigned long long)c->binding.st_dev,
                     (unsigned long long)c->binding.st_ino);
    return r < 0 || (size_t)r >= n ? -1 : r;
}
/* 1: this physical root was renewed to `id`; 0: it was not (or the record
 * says another identity or root); -1: the record could not be read. */
static int marker_matches(const apkg_ctx *c, const char *id) {
    char path[AK_PATH], expected[MARKER_MAX];
    unsigned char *bytes = NULL;
    size_t n = 0;
    int length = marker_text(c, id, expected, sizeof expected);
    if (length < 0 || marker_path(c, path))
        return -1;
    int present = ak_exists(path);
    if (present <= 0)
        return present;
    if (ak_read(path, &bytes, &n, MARKER_MAX))
        return errno == EFBIG ? 0 : -1;
    int same = n == (size_t)length && !memcmp(bytes, expected, n);
    free(bytes);
    return same;
}
static int marker_write(const apkg_ctx *c, const char *id) {
    char path[AK_PATH], parent[AK_PATH], text[MARKER_MAX];
    int length = marker_text(c, id, text, sizeof text);
    if (length < 0 || marker_path(c, path) || ak_parent(c->root, parent) ||
        pkg_fs_path_is_link(path) > 0)
        return -1;
    return pkg_fs_write_atomic(path, text, (size_t)length) ||
                   ak_sync_dir(parent)
               ? -1
               : 0;
}

/* The system staging work drawer names the root it serves by root_id
 * (staging.c). A staged request is bound to the identity it was made for,
 * so renewal refuses while one waits; otherwise the drawer follows the
 * root to its new identity. */
typedef struct {
    char work[AK_PATH], owner[AK_PATH];
    void *lock;
    int rebind;
} stage_work;
static apkg_status work_open(stage_work *w, const char *given, const char *id,
                             apkg_ctx *c, const apkg_snapshot *s,
                             apkg_error **e) {
    char pending[AK_PATH], store[AK_PATH], mirror[AK_PATH];
    unsigned char *bytes = NULL;
    size_t n = 0;
    int busy = 0;
    if (pkg_fs_path_is_link(given) != 0 ||
        pkg_fs_canonical_dir(given, w->work, sizeof w->work))
        return ak_fail(e, APKG_NOT_FOUND, "no such work drawer", given);
    if (ak_path(w->owner, w->work, ".apkg-stage-root") ||
        ak_path(store, w->work, "Store") ||
        ak_path(mirror, w->work, "Mirror") ||
        ak_path(pending, w->work, "Pending"))
        return APKG_LIMIT;
#ifdef __AROS__
    w->lock = pkg_fs_lock_root(w->work, &busy);
#else
    w->lock = pkg_fs_lock_dir(w->work);
#endif
    if (!w->lock)
        return busy ? ak_fail(e, APKG_BUSY,
                              "another stage or boot command holds this work "
                              "drawer; let it finish, then repeat this one",
                              w->work)
                    : APKG_IO;
    int owner = ak_exists(w->owner);
    if (owner < 0 || pkg_fs_path_is_link(w->owner) > 0)
        return APKG_IO;
    int waiting = ak_exists(pending);
    if (waiting < 0)
        return APKG_IO;
    if (waiting)
        return ak_fail(e, APKG_CONFLICT,
                       "a staged system update is bound to the current "
                       "identity; start the system once to apply it, then "
                       "renew",
                       pending);
    if (!owner) {
        if (ak_exists(store) || ak_exists(mirror))
            return ak_fail(e, APKG_CONFLICT, "unbound staging data", w->work);
        return APKG_OK;
    }
    int present = ak_exists(store);
    if (present < 0)
        return APKG_IO;
    if (present) {
        apkg_status code = ak_store_check(store, c->root);
        if (code)
            return ak_fail(e, code, "cannot reuse this staging store for the root",
                           store);
    }
    if (ak_read(w->owner, &bytes, &n, 64))
        return APKG_IO;
    int same = n == 32 && !memcmp(bytes, id, 32);
    /* A reset may commit the new identity before the command can update
     * the drawer. Only a committed renewal in this root's own history
     * connects the old owner to the current identity. */
    if (!same && n == 32) {
        ak_lineage lineage = {0};
        apkg_status code = ak_lineage_read(c, s, &lineage);
        if (!code && !memchr(bytes, 0, n))
            same = ak_lineage_has(&lineage, (const char *)bytes);
        ak_lineage_free(&lineage);
        if (code) {
            free(bytes);
            return code;
        }
    }
    free(bytes);
    if (!same)
        return ak_fail(e, APKG_CONFLICT,
                       "the work drawer serves another root", w->work);
    w->rebind = 1;
    return APKG_OK;
}
static void work_close(stage_work *w) {
    if (!w->lock)
        return;
#ifdef __AROS__
    pkg_fs_unlock_root(w->lock);
#else
    pkg_fs_unlock_dir(w->lock);
#endif
    w->lock = NULL;
}

apkg_status ak_root_renew_command(int argc, char **argv) {
    const char *root = NULL, *work = NULL, *confirmation = NULL;
    int if_copied = 0, yes = 0;
    for (int i = 2; i < argc; i++) {
        if (!root && i == 2)
            root = argv[i];
        else if (!strcmp(argv[i], "--if-copied") && !if_copied)
            if_copied = 1;
        else if (!strcmp(argv[i], "--stage-work") && !work && i + 1 < argc)
            work = argv[++i];
        else if (!strcmp(argv[i], "--yes") && !yes && !confirmation)
            yes = 1;
        else if (!strcmp(argv[i], "--confirm") && !confirmation && !yes &&
                 i + 1 < argc)
            confirmation = argv[++i];
        else
            root = NULL, i = argc;
    }
    if (!root || !*root) {
        fputs("Usage: apkg root-renew ROOT [--if-copied] [--stage-work WORK] "
              "[--yes | --confirm DIGEST]\n",
              stderr);
        return APKG_INVALID;
    }
    apkg_open_options o = {0};
    apkg_ctx *c = NULL;
    apkg_snapshot *s = NULL;
    apkg_plan *p = NULL;
    apkg_approval *a = NULL;
    apkg_result *r = NULL;
    apkg_error *e = NULL;
    stage_work w = {0};
    char *text = NULL, old[33] = "", next[33] = "", digest[65];
    int renewed = 0;
    apkg_status code;
    o.contract_version = APKG_CONTRACT_VERSION;
    o.struct_size = sizeof o;
    ak_client_store(&o, NULL);
    o.root = (apkg_text){root, strlen(root)};
    o.mode = APKG_WRITE;
    code = apkg_open(&o, &c, &e);
    if (!code)
        code = apkg_snapshot_read(c, &s, &e);
    if (code)
        goto done;
    if (s->view.state != APKG_ROOT_READY) {
        code = apkg_plan_root_renew(c, s, &p, &e); /* says why it refuses */
        if (!code)
            code = APKG_POLICY;
        goto done;
    }
    ak_tohex(s->view.root_id.bytes, 16, old);
    if (if_copied) {
        int same = marker_matches(c, old);
        if (same < 0) {
            code = ak_fail(&e, APKG_IO, "cannot read the identity record", root);
            goto done;
        }
        if (same) {
            strcpy(next, old);
            goto done;
        }
    }
    if (work && (code = work_open(&w, work, old, c, s, &e)) != APKG_OK)
        goto done;
    code = apkg_plan_root_renew(c, s, &p, &e);
    if (!code)
        code = apkg_plan_format(p, &text);
    if (code)
        goto done;
    puts(text);
    ak_tohex(apkg_plan_get(p)->plan_digest.bytes, 32, digest);
    if (!yes && (!confirmation || strcmp(confirmation, digest))) {
        fprintf(stderr, "Confirmation required: repeat with --confirm %s\n",
                digest);
        code = APKG_CANCELLED;
        goto done;
    }
    code = apkg_plan_approve(c, p, &apkg_plan_get(p)->plan_digest, &a, &e);
    if (!code)
        code = apkg_execute(c, p, a, NULL, &r, &e);
    if (code)
        goto done;
    renewed = 1;
    ak_tohex(apkg_plan_get(p)->root_id.bytes, 16, next);
    if (w.rebind) {
        if (pkg_fs_write_atomic(w.owner, next, 32) || ak_sync_dir(w.work)) {
            code = ak_fail(&e, APKG_IO,
                           "the identity was renewed, but the work drawer "
                           "still names the earlier one; repeat with "
                           "--stage-work after correcting the drawer",
                           w.owner);
            goto done;
        }
    }
    /* Publish the first-boot completion marker last. A retry must still
     * inspect the work binding after interruption. */
    if (marker_write(c, next)) {
        code = ak_fail(&e, APKG_IO,
                       "the identity was renewed, but its record could not "
                       "be written; --if-copied would renew it again",
                       root);
        goto done;
    }
done:
    work_close(&w);
    if (e) {
        const apkg_error_view *v = apkg_error_get(e);
        fprintf(stderr, "%.*s: %.*s\n", (int)v->message.size,
                v->message.data ? v->message.data : "", (int)v->subject.size,
                v->subject.data ? v->subject.data : "");
    }
    printf("status=%d outcome=%d\n", (int)code,
           r ? (int)apkg_result_get(r)->outcome : APKG_UNCHANGED);
    if (r && apkg_result_get(r)->record.size)
        printf("record=%.*s\n", (int)apkg_result_get(r)->record.size,
               apkg_result_get(r)->record.data);
    if (*next)
        printf("root_id=%s\nrenewed=%s\n", next, renewed ? "yes" : "no");
    apkg_client_text_free(text);
    apkg_error_free(e);
    apkg_result_free(r);
    apkg_approval_free(a);
    apkg_plan_free(p);
    apkg_snapshot_free(s);
    apkg_close(c);
    return code;
}
