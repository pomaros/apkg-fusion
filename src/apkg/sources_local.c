/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Tomasz Staniak */
/* Software Sources: the local side of the root's source list.
 *
 * The list itself belongs to root state and changes only through approved
 * plans (sources.c). What is kept here is local and unsigned, beside the root
 * in ROOT.apkg-sources, like the object and archive stores:
 *
 *   settings       {"disabled":[NAME...],"system":{...}}: canonical JSON
 *   s<HEX16>.idx   the last verified signed snapshot of one source, in the
 *                  source profile format of source_config.c
 *   s<HEX16>.at    when it was fetched and what it said (informational)
 *
 * HEX16 is the start of the SHA-256 of the source name, so every file name
 * stays within the 30 characters of an FFS volume. A kept snapshot grants
 * nothing: every use reads it again under the root's current policy and
 * replay floor, exactly as a channel fetched now is read. */
#include "apkg_client.h"
#include "internal.h"
#include "pkg_fs.h"
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define SETTINGS_MAX (AK_SOURCES * 70u + AK_PATH + 512u)
#define IMPORT_MAX (256u * 1024u)

static int local_dir(const char *root, char out[AK_PATH]) {
    return snprintf(out, AK_PATH, "%s.apkg-sources", root) >= AK_PATH ? -1
                                                                       : 0;
}
static int local_file(const char *root, const char *leaf, char out[AK_PATH]) {
    char dir[AK_PATH];
    return local_dir(root, dir) || ak_path(out, dir, leaf);
}
static int source_file(const char *root, const char *name, const char *suffix,
                       char out[AK_PATH]) {
    char hex[65], leaf[32];
    pkg_sha256_hex(name, strlen(name), hex);
    snprintf(leaf, sizeof leaf, "s%.16s%s", hex, suffix);
    return local_file(root, leaf, out);
}
static int make_dir(const char *root) {
    char dir[AK_PATH];
    if (local_dir(root, dir) || pkg_fs_path_is_link(dir) > 0)
        return -1;
    return pkg_fs_mkdirs(dir);
}
static apkg_status io_status(void) {
    return errno == ENOMEM ? APKG_NOMEM
           : errno == EFBIG ? APKG_LIMIT
           : errno == ENOENT ? APKG_NOT_FOUND
                            : APKG_IO;
}

/* ---- settings --------------------------------------------------------- */

static int package_valid(const char *p) {
    size_t n = strlen(p);
    if (!n || n > 127 || !isalnum((unsigned char)p[0]))
        return 0;
    for (size_t i = 0; i < n; i++)
        if (!isalnum((unsigned char)p[i]) && !strchr("._+-", p[i]))
            return 0;
    return 1;
}
void ak_sources_local_free(ak_sources_local *l) {
    if (l) {
        free(l->disabled);
        memset(l, 0, sizeof *l);
    }
}
apkg_status ak_sources_local_read(const char *root, ak_sources_local *l) {
    char path[AK_PATH];
    unsigned char *bytes = NULL;
    size_t size = 0;
    ak_json j = {0};
    apkg_status code = APKG_OK;
    memset(l, 0, sizeof *l);
    l->disabled = calloc(AK_SOURCES, sizeof *l->disabled);
    if (!l->disabled)
        return APKG_NOMEM;
    if (local_file(root, "settings", path))
        return APKG_LIMIT;
    int present = ak_exists(path);
    if (present < 0)
        return APKG_IO;
    if (!present)
        return APKG_OK;
    if (ak_read(path, &bytes, &size, SETTINGS_MAX))
        return io_status();
    int parsed = ak_json_parse(bytes, size, &j);
    free(bytes);
    /* Local and unsigned: a damaged file is reported, never guessed at. */
    if (parsed)
        return parsed == -2 ? APKG_NOMEM : APKG_INVALID;
    static const char *const fields[] = {"disabled", "system"};
    int disabled = ak_member(&j, 0, "disabled"),
        system = ak_member(&j, 0, "system");
    if (!ak_fields_optional(&j, 0, NULL, 0, fields, 2))
        code = APKG_INVALID;
    if (!code && disabled >= 0) {
        if (j.tokens[disabled].type != '[')
            code = APKG_INVALID;
        for (size_t i = (size_t)disabled + 1;
             !code && i < j.tokens[disabled].next; i = j.tokens[i].next) {
            if (l->ndisabled == AK_SOURCES ||
                ak_string(&j, (int)i, l->disabled[l->ndisabled],
                          sizeof l->disabled[0]) ||
                !ak_source_name_valid(l->disabled[l->ndisabled]))
                code = APKG_INVALID;
            else
                l->ndisabled++;
        }
    }
    if (!code && system >= 0) {
        static const char *const required[] = {"channel", "endpoint",
                                               "package"};
        static const char *const optional[] = {"name"};
        int named = ak_member(&j, system, "name");
        if (!ak_fields_optional(&j, system, required, 3, optional, 1) ||
            ak_string(&j, ak_member(&j, system, "channel"), l->system_id,
                      sizeof l->system_id) ||
            ak_string(&j, ak_member(&j, system, "endpoint"),
                      l->system_endpoint, sizeof l->system_endpoint) ||
            ak_string(&j, ak_member(&j, system, "package"), l->system_package,
                      sizeof l->system_package) ||
            (named >= 0 && (ak_string(&j, named, l->system_name,
                                      sizeof l->system_name) ||
                            !ak_source_name_valid(l->system_name))) ||
            !ak_source_id_valid(l->system_id) ||
            !ak_source_endpoint_valid(l->system_endpoint) ||
            !package_valid(l->system_package))
            code = APKG_INVALID;
        else
            l->system = 1;
    }
    ak_json_free(&j);
    return code;
}
apkg_status ak_sources_local_write(const char *root,
                                   const ak_sources_local *l) {
    ak_buf b = {0};
    char path[AK_PATH];
    apkg_status code = APKG_OK;
    b.max = SETTINGS_MAX;
    ak_buf_add(&b, "{");
    if (l->ndisabled) {
        ak_buf_add(&b, "\"disabled\":[");
        for (size_t i = 0; i < l->ndisabled; i++)
            ak_buf_add(&b, "%s\"%s\"", i ? "," : "", l->disabled[i]);
        ak_buf_add(&b, "]");
    }
    if (l->system) {
        ak_buf_add(&b, "%s\"system\":{\"channel\":\"%s\",\"endpoint\":\"%s\",",
                   l->ndisabled ? "," : "", l->system_id, l->system_endpoint);
        if (*l->system_name)
            ak_buf_add(&b, "\"name\":\"%s\",", l->system_name);
        ak_buf_add(&b, "\"package\":\"%s\"}", l->system_package);
    }
    ak_buf_add(&b, "}");
    if (b.bad)
        code = (apkg_status)b.bad;
    else if (make_dir(root) || local_file(root, "settings", path))
        code = APKG_IO;
    else if (pkg_fs_path_is_link(path) > 0 ||
             pkg_fs_write_private(path, b.data, b.size))
        code = APKG_IO;
    free(b.data);
    return code;
}
int ak_source_disabled(const ak_sources_local *l, const char *name) {
    for (size_t i = 0; i < l->ndisabled; i++)
        if (!strcmp(l->disabled[i], name))
            return 1;
    return 0;
}
apkg_status ak_source_set_enabled(ak_sources_local *l, const char *name,
                                  int enabled) {
    size_t k = 0;
    for (size_t i = 0; i < l->ndisabled; i++)
        if (strcmp(l->disabled[i], name))
            memmove(l->disabled[k++], l->disabled[i], sizeof l->disabled[0]);
    l->ndisabled = k;
    if (!enabled) {
        if (l->ndisabled == AK_SOURCES)
            return APKG_LIMIT;
        strcpy(l->disabled[l->ndisabled++], name);
    }
    return APKG_OK;
}

/* ---- kept indexes ----------------------------------------------------- */

static void utc(long long t, char out[24]) {
    time_t when = (time_t)t;
    struct tm *tm = t >= 0 ? gmtime(&when) : NULL;
    if (!tm || !strftime(out, 24, "%Y-%m-%dT%H:%M:%SZ", tm))
        strcpy(out, "-");
}
static void published_of(const apkg_channel_view *v, char out[16]) {
    if (v->published_on.size && v->published_on.size < 16) {
        memcpy(out, v->published_on.data, v->published_on.size);
        out[v->published_on.size] = 0;
    } else
        strcpy(out, "-");
}
void ak_source_kept_facts(const char *root, const ak_source *r,
                          ak_source_kept_info *info) {
    char path[AK_PATH];
    unsigned char *bytes = NULL;
    size_t size = 0;
    apkg_source_config *config = NULL;
    memset(info, 0, sizeof *info);
    info->fetched = -1;
    strcpy(info->published, "-");
    if (source_file(root, r->name, ".idx", path) ||
        apkg_source_config_read(path, &config, NULL))
        return;
    const apkg_source_config_view *v = apkg_source_config_get(config);
    apkg_id id;
    /* A file kept for an earlier source of the same name does not count. */
    if (v->observation.size && !ak_hex(r->id, id.bytes, 16) &&
        !memcmp(id.bytes, v->id.bytes, 16) &&
        v->endpoint.size == strlen(r->endpoint) &&
        !memcmp(v->endpoint.data, r->endpoint, v->endpoint.size))
        info->present = 1;
    apkg_source_config_free(config);
    if (!info->present || source_file(root, r->name, ".at", path) ||
        ak_read(path, &bytes, &size, 1024))
        return;
    char text[1025], published[16] = "-";
    long long fetched = -1;
    unsigned long long sequence = 0;
    memcpy(text, bytes, size);
    text[size] = 0;
    free(bytes);
    if (sscanf(text,
               "fetched=%lld\nsequence=%llu\npublished=%15s\nsnapshot=%64s",
               &fetched, &sequence, published, info->snapshot) == 4) {
        info->fetched = fetched;
        info->sequence = sequence;
        strcpy(info->published, published);
    } else
        info->snapshot[0] = 0;
}
apkg_status ak_source_keep(const char *root, const ak_source *r,
                           const apkg_channel *channel) {
    char path[AK_PATH], meta[AK_PATH], text[256], snapshot[65], published[16];
    const apkg_channel_view *v = apkg_channel_get(channel);
    apkg_id id;
    apkg_status code;
    if (ak_hex(r->id, id.bytes, 16) || memcmp(id.bytes, v->id.bytes, 16))
        return APKG_CONFLICT;
    if (make_dir(root) || source_file(root, r->name, ".idx", path) ||
        source_file(root, r->name, ".at", meta))
        return APKG_IO;
    code = apkg_source_config_save(path, r->endpoint, &id, channel, NULL);
    if (code)
        return code;
    published_of(v, published);
    ak_tohex(v->snapshot_digest.bytes, 32, snapshot);
    int n = snprintf(text, sizeof text,
                     "fetched=%lld\nsequence=%" PRIu64
                     "\npublished=%s\nsnapshot=%s\n",
                     (long long)time(NULL), v->sequence, published, snapshot);
    if (pkg_fs_path_is_link(meta) > 0 ||
        pkg_fs_write_private(meta, text, (size_t)n))
        return APKG_IO;
    return APKG_OK;
}
apkg_status ak_source_kept(apkg_ctx *c, const ak_source *r,
                           apkg_channel **out, ak_source_kept_info *info) {
    char path[AK_PATH], snapshot[65];
    apkg_source_config *config = NULL;
    apkg_status code;
    *out = NULL;
    ak_source_kept_facts(c->root, r, info);
    if (!info->present)
        return APKG_NOT_FOUND;
    if (source_file(c->root, r->name, ".idx", path))
        return APKG_LIMIT;
    code = apkg_source_config_read(path, &config, NULL);
    if (!code) {
        const apkg_source_config_view *v = apkg_source_config_get(config);
        code = apkg_channel_read(c, &v->id, 0, v->observation, v->signature,
                                 out, NULL);
    }
    apkg_source_config_free(config);
    if (code) {
        /* Damaged, or not valid under this policy and floor: not usable. */
        info->present = 0;
        return code == APKG_NOMEM ? code : APKG_NOT_FOUND;
    }
    const apkg_channel_view *v = apkg_channel_get(*out);
    ak_tohex(v->snapshot_digest.bytes, 32, snapshot);
    if (strcmp(snapshot, info->snapshot)) {
        /* The facts file is from another fetch; the snapshot itself wins. */
        info->fetched = -1;
        info->sequence = v->sequence;
        strcpy(info->snapshot, snapshot);
        published_of(v, info->published);
    }
    return APKG_OK;
}
void ak_source_forget(const char *root, const char *name) {
    char path[AK_PATH];
    ak_sources_local local;
    if (!source_file(root, name, ".idx", path))
        pkg_fs_unlink(path);
    if (!source_file(root, name, ".at", path))
        pkg_fs_unlink(path);
    if (!ak_sources_local_read(root, &local) &&
        ak_source_disabled(&local, name) &&
        !ak_source_set_enabled(&local, name, 1))
        ak_sources_local_write(root, &local);
    ak_sources_local_free(&local);
}

/* ---- output ------------------------------------------------------------ */

/* A JSON string of arbitrary bytes: quotes, backslashes and controls
 * escaped, everything else as it is. */
static void json_text(ak_buf *b, const char *s, size_t n) {
    ak_buf_add(b, "\"");
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == '"' || ch == '\\')
            ak_buf_add(b, "\\%c", ch);
        else if (ch < 0x20 || ch == 0x7f)
            ak_buf_add(b, "\\u%04x", ch);
        else
            ak_buf_add(b, "%c", ch);
    }
    ak_buf_add(b, "\"");
}
/* One text column: tabs and line ends would split the row. */
static void column(ak_buf *b, const char *s, size_t n) {
    if (!n) {
        ak_buf_add(b, "-");
        return;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        ak_buf_add(b, "%c", ch < 0x20 || ch == 0x7f ? ' ' : ch);
    }
}
static apkg_status open_read(const char *root, apkg_ctx **c,
                             apkg_snapshot **s, apkg_error **e) {
    apkg_open_options o = {0};
    o.contract_version = APKG_CONTRACT_VERSION;
    o.struct_size = sizeof o;
    ak_client_store(&o, NULL);
    o.mode = APKG_READ;
    o.root = (apkg_text){root, strlen(root)};
    apkg_status code = apkg_open(&o, c, e);
    if (!code)
        code = apkg_snapshot_read(*c, s, e);
    if (!code && (*s)->view.state != APKG_ROOT_READY)
        code = (*s)->view.state == APKG_ROOT_PENDING ? APKG_RECOVERY_REQUIRED
                                                     : APKG_POLICY;
    return code;
}
static void system_json(ak_buf *b, const ak_sources_local *l) {
    if (!l->system) {
        ak_buf_add(b, "null");
        return;
    }
    ak_buf_add(b, "{\"channel\":\"%s\",\"endpoint\":\"%s\",\"name\":",
               l->system_id, l->system_endpoint);
    if (*l->system_name)
        ak_buf_add(b, "\"%s\"", l->system_name);
    else
        ak_buf_add(b, "null");
    ak_buf_add(b, ",\"package\":\"%s\"}", l->system_package);
}
/* JSON values of a kept index's facts: quoted strings or null. Output is
 * canonical (sorted keys, numbers as strings) so that the engine's own
 * reader, and any strict one, takes it. */
typedef struct {
    char age[32], fetched[32], published[24], sequence[32];
} kept_values;
static void kept_json(const ak_source_kept_info *k, long long now,
                      kept_values *v) {
    char when[24];
    utc(k->present ? k->fetched : -1, when);
    strcpy(v->age, "null");
    strcpy(v->fetched, "null");
    strcpy(v->published, "null");
    strcpy(v->sequence, "null");
    if (k->present && k->fetched >= 0) {
        snprintf(v->fetched, sizeof v->fetched, "\"%s\"", when);
        snprintf(v->age, sizeof v->age, "\"%lld\"",
                 now > k->fetched ? now - k->fetched : 0);
    }
    if (k->present && strcmp(k->published, "-"))
        snprintf(v->published, sizeof v->published, "\"%s\"", k->published);
    if (k->present)
        snprintf(v->sequence, sizeof v->sequence, "\"%" PRIu64 "\"",
                 k->sequence);
}
static void kept_text(ak_buf *b, const ak_source_kept_info *k) {
    char fetched[24];
    utc(k->present ? k->fetched : -1, fetched);
    ak_buf_add(b, "%s\t%s\t", fetched, k->present ? k->published : "-");
    if (k->present)
        ak_buf_add(b, "%" PRIu64, k->sequence);
    else
        ak_buf_add(b, "-");
}
static apkg_status finish(ak_buf *b, char **out) {
    if (!b->data && !b->bad)
        b->data = ak_copy("", 0);
    if (b->bad || !b->data)
        return b->bad ? (apkg_status)b->bad : APKG_NOMEM;
    *out = b->data;
    b->data = NULL;
    return APKG_OK;
}

/* ---- client calls ------------------------------------------------------ */

apkg_status apkg_client_source_enable(const char *root, const char *name,
                                      int enabled, apkg_error **e) {
    apkg_ctx *c = NULL;
    apkg_snapshot *s = NULL;
    ak_source *rows = NULL;
    size_t count = 0;
    ak_sources_local local = {0};
    int found = 0;
    apkg_status code;
    if (e)
        *e = NULL;
    if (!root || !name || (enabled != 0 && enabled != 1))
        return APKG_INVALID;
    code = open_read(root, &c, &s, e);
    if (!code)
        code = ak_sources_rows(s->raw, &rows, &count, 0);
    for (size_t i = 0; !code && i < count; i++)
        found |= !strcmp(rows[i].name, name);
    if (!code && !found)
        code = ak_fail(e, APKG_NOT_FOUND, "the root lists no such source", name);
    if (!code)
        code = ak_sources_local_read(c->root, &local);
    if (!code && ak_source_disabled(&local, name) != !enabled) {
        code = ak_source_set_enabled(&local, name, enabled);
        if (!code)
            code = ak_sources_local_write(c->root, &local);
    }
    if (code && e && !*e)
        ak_fail(e, code, "the source's local settings cannot be changed", name);
    ak_sources_local_free(&local);
    free(rows);
    apkg_snapshot_free(s);
    apkg_close(c);
    return code;
}
static void list_into(apkg_ctx *c, const ak_source *rows, size_t count,
                      const ak_sources_local *local, int json, ak_buf *b) {
    long long now = (long long)time(NULL);
    if (json)
        ak_buf_add(b, "\"sources\":[");
    for (size_t i = 0; i < count; i++) {
        ak_source_kept_info k;
        int enabled = !ak_source_disabled(local, rows[i].name);
        ak_source_kept_facts(c->root, &rows[i], &k);
        if (json) {
            kept_values v;
            kept_json(&k, now, &v);
            ak_buf_add(b,
                       "%s{\"age_seconds\":%s,\"channel\":\"%s\",\"enabled\":%s,"
                       "\"endpoint\":\"%s\",\"fetched\":%s,\"index\":\"%s\","
                       "\"name\":\"%s\",\"order\":\"%zu\",\"published\":%s,"
                       "\"sequence\":%s}",
                       i ? "," : "", v.age, rows[i].id,
                       enabled ? "true" : "false", rows[i].endpoint, v.fetched,
                       k.present ? "kept" : "none", rows[i].name, i + 1,
                       v.published, v.sequence);
        } else {
            ak_buf_add(b, "%zu\t%s\t%s\t%s\t%s\t%s\t", i + 1, rows[i].name,
                       rows[i].id, rows[i].endpoint,
                       enabled ? "enabled" : "disabled",
                       k.present ? "kept" : "none");
            kept_text(b, &k);
            ak_buf_add(b, "\n");
        }
    }
    if (json)
        ak_buf_add(b, "]");
}
apkg_status apkg_client_source_list_format(const char *root, int json,
                                           char **text, apkg_error **e) {
    apkg_ctx *c = NULL;
    apkg_snapshot *s = NULL;
    ak_source *rows = NULL;
    size_t count = 0;
    ak_sources_local local = {0};
    ak_buf b = {0};
    apkg_status code;
    if (e)
        *e = NULL;
    if (!text)
        return APKG_INVALID;
    *text = NULL;
    if (!root || (json != 0 && json != 1))
        return APKG_INVALID;
    b.max = AK_MAX;
    code = open_read(root, &c, &s, e);
    if (!code)
        code = ak_sources_rows(s->raw, &rows, &count, 0);
    if (!code)
        code = ak_sources_local_read(c->root, &local);
    if (!code) {
        if (json)
            ak_buf_add(&b, "{");
        list_into(c, rows, count, &local, json, &b);
        if (json) {
            ak_buf_add(&b, ",\"system\":");
            system_json(&b, &local);
            ak_buf_add(&b, "}");
        }
        code = finish(&b, text);
    }
    if (code && e && !*e)
        ak_fail(e, code, "the source list cannot be read", root);
    free(b.data);
    ak_sources_local_free(&local);
    free(rows);
    apkg_snapshot_free(s);
    apkg_close(c);
    return code;
}

/* ---- refresh ------------------------------------------------------------ */

typedef enum { R_UPDATED, R_UNCHANGED, R_OFFLINE, R_REFUSED, R_NONE } refresh_result;
static const char *const refresh_names[] = {"updated", "unchanged", "offline",
                                            "refused", "none"};
/* Read one source again, never below its kept snapshot. *status is APKG_OK
 * while the source has a usable index afterwards. */
static refresh_result refresh_one(apkg_ctx *c, const ak_source *r,
                                  const apkg_observer *observer,
                                  ak_source_kept_info *facts,
                                  apkg_status *status, char detail[160]) {
    apkg_channel *kept = NULL, *live = NULL;
    apkg_error *error = NULL;
    ak_source_kept_info info;
    refresh_result result;
    int have = ak_source_kept(c, r, &kept, &info) == APKG_OK;
    apkg_status code = ak_source_open(c, r, have ? info.sequence : 0, observer,
                                      &live, &error);
    *detail = 0;
    if (!code) {
        const apkg_channel_view *v = apkg_channel_get(live);
        if (have && v->sequence == info.sequence &&
            memcmp(apkg_channel_get(kept)->snapshot_digest.bytes,
                   v->snapshot_digest.bytes, 32)) {
            /* Two different snapshots at one sequence: keep the first. */
            code = APKG_CONFLICT;
            snprintf(detail, 160,
                     "the source serves other content at the kept sequence");
        } else if ((code = ak_source_keep(c->root, r, live)) != APKG_OK)
            snprintf(detail, 160, "the index cannot be kept locally");
        if (!code) {
            result = have && v->sequence == info.sequence ? R_UNCHANGED
                                                          : R_UPDATED;
            ak_source_kept_facts(c->root, r, facts);
            *status = APKG_OK;
            goto done;
        }
    } else {
        const apkg_error_view *ev = error ? apkg_error_get(error) : NULL;
        if (ev && ev->message.size)
            snprintf(detail, 160, "%.*s", (int)ev->message.size,
                     (const char *)ev->message.data);
        else
            snprintf(detail, 160, "status %d", (int)code);
    }
    *status = have ? APKG_OK : code;
    if (code == APKG_CANCELLED || code == APKG_NOMEM)
        *status = code;
    result = !have ? R_NONE
             : code == APKG_IO || code == APKG_NETWORK || code == APKG_NOT_FOUND
                 ? R_OFFLINE
                 : R_REFUSED;
    *facts = info;
done:
    apkg_error_free(error);
    apkg_channel_free(kept);
    apkg_channel_free(live);
    return result;
}
apkg_status apkg_client_source_refresh(const char *root, const char *name,
                                       int json, const apkg_observer *observer,
                                       char **report, apkg_error **e) {
    apkg_ctx *c = NULL;
    apkg_snapshot *s = NULL;
    ak_source *rows = NULL;
    size_t count = 0, done = 0;
    ak_sources_local local = {0};
    ak_buf b = {0};
    apkg_status code, first = APKG_OK;
    long long now = (long long)time(NULL);
    if (e)
        *e = NULL;
    if (!report)
        return APKG_INVALID;
    *report = NULL;
    if (!root || (json != 0 && json != 1))
        return APKG_INVALID;
    b.max = AK_MAX;
    code = open_read(root, &c, &s, e);
    if (!code)
        code = ak_sources_rows(s->raw, &rows, &count, 0);
    if (!code)
        code = ak_sources_local_read(c->root, &local);
    if (code) {
        if (e && !*e)
            ak_fail(e, code, "the source list cannot be read", root);
        goto out;
    }
    if (json)
        ak_buf_add(&b, "{\"sources\":[");
    for (size_t i = 0; i < count && !code; i++) {
        if (name ? strcmp(rows[i].name, name) != 0
                 : ak_source_disabled(&local, rows[i].name))
            continue;
        ak_source_kept_info facts;
        apkg_status status;
        char detail[160];
        refresh_result r =
            refresh_one(c, &rows[i], observer, &facts, &status, detail);
        if (status == APKG_CANCELLED || status == APKG_NOMEM)
            code = status;
        if (status && !first)
            first = status;
        if (json) {
            kept_values v;
            kept_json(&facts, now, &v);
            ak_buf_add(&b, "%s{\"age_seconds\":%s,\"detail\":", done ? "," : "",
                       v.age);
            json_text(&b, detail, strlen(detail));
            ak_buf_add(&b,
                       ",\"fetched\":%s,\"name\":\"%s\",\"published\":%s,"
                       "\"result\":\"%s\",\"sequence\":%s}",
                       v.fetched, rows[i].name, v.published, refresh_names[r],
                       v.sequence);
        } else {
            ak_buf_add(&b, "%s\t%s\t", rows[i].name, refresh_names[r]);
            kept_text(&b, &facts);
            ak_buf_add(&b, "\t");
            column(&b, detail, strlen(detail));
            ak_buf_add(&b, "\n");
        }
        done++;
    }
    if (json)
        ak_buf_add(&b, "]}");
    if (!code && name && !done) {
        code = ak_fail(e, APKG_NOT_FOUND, "the root lists no such source", name);
        goto out;
    }
    if (!code) {
        code = finish(&b, report);
        if (!code && first) {
            code = first;
            ak_fail(e, code,
                    "a source has no usable index; see the refresh report",
                    root);
        }
    }
out:
    free(b.data);
    ak_sources_local_free(&local);
    free(rows);
    apkg_snapshot_free(s);
    apkg_close(c);
    return code;
}

/* ---- search ------------------------------------------------------------ */

static int contains(const char *hay, size_t size, const char *needle) {
    size_t n = strlen(needle);
    if (!n)
        return 1;
    for (size_t i = 0; i + n <= size; i++) {
        size_t k = 0;
        while (k < n && tolower((unsigned char)hay[i + k]) ==
                            tolower((unsigned char)needle[k]))
            k++;
        if (k == n)
            return 1;
    }
    return 0;
}
typedef struct {
    size_t source;
    uint64_t index;
    const apkg_channel_entry_view *row;
    apkg_candidate_state state;
    int system;
} hit;
static int same(apkg_text a, apkg_text b) {
    return a.size == b.size && (!a.size || !memcmp(a.data, b.data, a.size));
}
static int text_cmp(apkg_text a, apkg_text b) {
    size_t n = a.size < b.size ? a.size : b.size;
    int r = n ? memcmp(a.data, b.data, n) : 0;
    return r ? r : a.size < b.size ? -1 : a.size > b.size;
}
static int hit_cmp(const void *x, const void *y) {
    const hit *a = x, *b = y;
    int r = text_cmp(a->row->name, b->row->name);
    if (!r)
        r = a->source < b->source ? -1 : a->source > b->source;
    if (!r)
        r = a->index < b->index ? -1 : a->index > b->index;
    return r;
}
/* 1 when a is newer than b, -1 older, 0 equal, 2 without a defined order. */
static int build_order(const apkg_channel_entry_view *a,
                       const apkg_channel_entry_view *b) {
    char x[256], y[256];
    if (a->version.size >= sizeof x || b->version.size >= sizeof y)
        return 2;
    memcpy(x, a->version.data, a->version.size);
    x[a->version.size] = 0;
    memcpy(y, b->version.data, b->version.size);
    y[b->version.size] = 0;
    int order = ak_version_compare(x, y);
    if (order == 0)
        order = a->revision > b->revision ? 1 : a->revision < b->revision ? -1
                                                                          : 0;
    return order;
}
/* The row install would choose for one name, and what that means here. */
static const char *search_state(const hit *group, size_t n, size_t *chosen) {
    const hit *best = NULL;
    int conflict = 0;
    for (size_t i = 0; i < n; i++) {
        const hit *h = &group[i];
        if (h->system || h->row->author_trust != APKG_TRUST_ACCEPTED ||
            !h->row->target_matches ||
            (h->state != APKG_CANDIDATE_NOT_INSTALLED &&
             h->state != APKG_CANDIDATE_NEWER))
            continue;
        if (!best) {
            best = h;
            continue;
        }
        if (!same(best->row->authority, h->row->authority))
            conflict = 1;
        int order = build_order(h->row, best->row);
        if (order == 2 ||
            (order == 0 && h->source == best->source &&
             memcmp(h->row->descriptor_digest.bytes,
                    best->row->descriptor_digest.bytes, 32)))
            conflict = 1;
        if (order == 1) /* equal versions stay with the earlier source */
            best = h;
    }
    if (best) {
        *chosen = (size_t)(best - group);
        return conflict ? "conflict"
               : best->state == APKG_CANDIDATE_NEWER ? "upgrade"
                                                     : "install";
    }
    static const struct {
        apkg_candidate_state state;
        const char *name;
    } fallback[] = {{APKG_CANDIDATE_CURRENT, "current"},
                    {APKG_CANDIDATE_OLDER, "older"},
                    {APKG_CANDIDATE_OTHER_AUTHORITY, "other-authority"},
                    {APKG_CANDIDATE_CONTENT_CONFLICT, "conflict"}};
    for (size_t f = 0; f < sizeof fallback / sizeof fallback[0]; f++)
        for (size_t i = 0; i < n; i++)
            if (!group[i].system && group[i].state == fallback[f].state &&
                group[i].row->author_trust == APKG_TRUST_ACCEPTED) {
                *chosen = i;
                return fallback[f].name;
            }
    for (size_t i = 0; i < n; i++)
        if (group[i].system) {
            *chosen = i;
            return "system";
        }
    *chosen = 0;
    return "unavailable";
}
static apkg_status collect(const apkg_snapshot *s, apkg_channel *channel,
                           size_t source, const char *text, hit **hits,
                           size_t *nhits, size_t *cap) {
    const apkg_channel_view *view = apkg_channel_get(channel);
    for (uint64_t i = 0; i < view->entry_count; i++) {
        const apkg_channel_entry_view *row;
        apkg_candidate_view state;
        char *summary = NULL;
        apkg_status code = apkg_channel_entry_at(channel, i, &row, NULL);
        if (code)
            return code;
        int match = contains(row->name.data, row->name.size, text);
        if (!match && !apkg_presentation_field(row->presentation, "summary",
                                               &summary, NULL))
            match = contains(summary, strlen(summary), text);
        apkg_client_text_free(summary);
        if (!match)
            continue;
        code = apkg_channel_compare(s, channel, i, &state, NULL);
        if (code)
            return code;
        if (*nhits == *cap) {
            size_t grow = *cap ? *cap * 2 : 64;
            hit *more = realloc(*hits, grow * sizeof **hits);
            if (!more)
                return APKG_NOMEM;
            *hits = more;
            *cap = grow;
        }
        ak_json j = {0};
        int parsed =
            ak_json_parse(row->descriptor.data, row->descriptor.size, &j);
        if (parsed)
            return parsed == -2 ? APKG_NOMEM : APKG_INVALID;
        hit *h = &(*hits)[(*nhits)++];
        h->system = ak_equal(
            &j, ak_member(&j, ak_member(&j, 0, "body"), "kind"), "system");
        ak_json_free(&j);
        h->source = source;
        h->index = i;
        h->row = row;
        h->state = state.state;
    }
    return APKG_OK;
}
static void emit_group(ak_buf *b, int json, const ak_source *rows,
                       const hit *group, size_t n, size_t emitted) {
    size_t chosen, also = 0;
    const char *state = search_state(group, n, &chosen);
    const hit *h = &group[chosen];
    char *summary = NULL;
    apkg_presentation_field(h->row->presentation, "summary", &summary, NULL);
    size_t slen = summary ? strlen(summary) : 0;
    if (json)
        ak_buf_add(b, "%s{\"also\":[", emitted ? "," : "");
    else {
        column(b, h->row->name.data, h->row->name.size);
        ak_buf_add(b, "\t");
        column(b, h->row->version.data, h->row->version.size);
        ak_buf_add(b, "-r%" PRIu64 "\t%s\t%s\t", h->row->revision,
                   rows[h->source].name, state);
    }
    /* Every other source that offers the name, once, with its newest. */
    for (size_t i = 0; i < n; i++) {
        const hit *o = &group[i], *pick = o;
        if (o->source == h->source || (i && group[i - 1].source == o->source))
            continue;
        for (size_t k = i + 1; k < n && group[k].source == o->source; k++)
            if (build_order(group[k].row, pick->row) == 1)
                pick = &group[k];
        if (json) {
            ak_buf_add(b,
                       "%s{\"revision\":\"%" PRIu64 "\",\"source\":\"%s\","
                       "\"version\":",
                       also ? "," : "", pick->row->revision,
                       rows[o->source].name);
            json_text(b, pick->row->version.data, pick->row->version.size);
            ak_buf_add(b, "}");
        } else {
            ak_buf_add(b, "%s%s=", also ? "," : "", rows[o->source].name);
            column(b, pick->row->version.data, pick->row->version.size);
            ak_buf_add(b, "-r%" PRIu64, pick->row->revision);
        }
        also++;
    }
    if (json) {
        ak_buf_add(b, "],\"authority\":");
        json_text(b, h->row->authority.data, h->row->authority.size);
        ak_buf_add(b, ",\"name\":");
        json_text(b, h->row->name.data, h->row->name.size);
        ak_buf_add(b,
                   ",\"revision\":\"%" PRIu64 "\",\"source\":\"%s\","
                   "\"state\":\"%s\",\"summary\":",
                   h->row->revision, rows[h->source].name, state);
        if (summary)
            json_text(b, summary, slen);
        else
            ak_buf_add(b, "null");
        ak_buf_add(b, ",\"version\":");
        json_text(b, h->row->version.data, h->row->version.size);
        ak_buf_add(b, "}");
    } else {
        ak_buf_add(b, "%s\t", also ? "" : "-");
        column(b, summary ? summary : "", slen);
        ak_buf_add(b, "\n");
    }
    apkg_client_text_free(summary);
}
apkg_status apkg_client_source_search(const char *root, const char *text,
                                      int json, char **result,
                                      apkg_error **e) {
    apkg_ctx *c = NULL;
    apkg_snapshot *s = NULL;
    ak_source *rows = NULL;
    size_t count = 0, nhits = 0, cap = 0, emitted = 0;
    ak_sources_local local = {0};
    apkg_channel **channels = NULL;
    hit *hits = NULL;
    ak_buf b = {0};
    apkg_status code;
    if (e)
        *e = NULL;
    if (!result)
        return APKG_INVALID;
    *result = NULL;
    if (!root || !text || (json != 0 && json != 1) || strlen(text) > 255)
        return APKG_INVALID;
    b.max = AK_MAX;
    code = open_read(root, &c, &s, e);
    if (!code)
        code = ak_sources_rows(s->raw, &rows, &count, 0);
    if (!code)
        code = ak_sources_local_read(c->root, &local);
    if (!code && !(channels = calloc(count ? count : 1, sizeof *channels)))
        code = APKG_NOMEM;
    /* Kept indexes only: a search reads no network. One source at a time is
     * read and searched; its channel stays open for the rows found in it. */
    for (size_t k = 0; !code && k < count; k++) {
        ak_source_kept_info info;
        if (ak_source_disabled(&local, rows[k].name))
            continue;
        if (ak_source_kept(c, &rows[k], &channels[k], &info) == APKG_NOMEM)
            code = APKG_NOMEM;
        else if (channels[k])
            code = collect(s, channels[k], k, text, &hits, &nhits, &cap);
    }
    if (!code && nhits > 1)
        qsort(hits, nhits, sizeof *hits, hit_cmp);
    if (!code && json)
        ak_buf_add(&b, "{\"results\":[");
    for (size_t g = 0; !code && g < nhits;) {
        size_t n = 1;
        while (g + n < nhits && same(hits[g].row->name, hits[g + n].row->name))
            n++;
        emit_group(&b, json, rows, hits + g, n, emitted++);
        g += n;
    }
    if (!code && json) {
        ak_buf_add(&b, "],");
        list_into(c, rows, count, &local, 1, &b);
        ak_buf_add(&b, "}");
    }
    if (!code)
        code = finish(&b, result);
    if (code && e && !*e)
        ak_fail(e, code, "the kept source indexes cannot be searched", root);
    free(b.data);
    free(hits);
    for (size_t k = 0; channels && k < count; k++)
        apkg_channel_free(channels[k]);
    free(channels);
    ak_sources_local_free(&local);
    free(rows);
    apkg_snapshot_free(s);
    apkg_close(c);
    return code;
}

/* One optional presentation field as a JSON value: its text, or null. */
static void field_json(ak_buf *b, apkg_bytes presentation, const char *field) {
    char *text = NULL;
    if (!apkg_presentation_field(presentation, field, &text, NULL) && text)
        json_text(b, text, strlen(text));
    else
        ak_buf_add(b, "null");
    apkg_client_text_free(text);
}
static void day_json(ak_buf *b, apkg_text day) {
    if (day.size)
        json_text(b, day.data, day.size);
    else
        ak_buf_add(b, "null");
}
static const char *signature_word(apkg_signature_state s) {
    return s == APKG_SIGNATURE_VALID     ? "valid"
           : s == APKG_SIGNATURE_INVALID ? "invalid"
           : s == APKG_SIGNATURE_ABSENT  ? "absent"
                                         : "unknown";
}
static const char *trust_word(apkg_trust_state t) {
    return t == APKG_TRUST_ACCEPTED   ? "accepted"
           : t == APKG_TRUST_REJECTED ? "rejected"
                                      : "unknown";
}
apkg_status apkg_client_source_details(const char *root, const char *name,
                                       char **result, apkg_error **e) {
    apkg_ctx *c = NULL;
    apkg_snapshot *s = NULL;
    ak_source *rows = NULL;
    size_t count = 0, nhits = 0, cap = 0, kept = 0, chosen = 0;
    ak_sources_local local = {0};
    apkg_channel **channels = NULL;
    hit *hits = NULL;
    ak_buf b = {0};
    apkg_status code;
    if (e)
        *e = NULL;
    if (!result)
        return APKG_INVALID;
    *result = NULL;
    if (!root || !name || !*name || strlen(name) > 255)
        return APKG_INVALID;
    b.max = AK_MAX;
    code = open_read(root, &c, &s, e);
    if (!code)
        code = ak_sources_rows(s->raw, &rows, &count, 0);
    if (!code)
        code = ak_sources_local_read(c->root, &local);
    if (!code && !(channels = calloc(count ? count : 1, sizeof *channels)))
        code = APKG_NOMEM;
    /* As search reads them: kept indexes of enabled sources, no network.
     * collect() matches names and summaries; only the exact name stays. */
    for (size_t k = 0; !code && k < count; k++) {
        ak_source_kept_info info;
        if (ak_source_disabled(&local, rows[k].name))
            continue;
        if (ak_source_kept(c, &rows[k], &channels[k], &info) == APKG_NOMEM)
            code = APKG_NOMEM;
        else if (channels[k])
            code = collect(s, channels[k], k, name, &hits, &nhits, &cap);
    }
    for (size_t i = 0; !code && i < nhits; i++)
        if (hits[i].row->name.size == strlen(name) &&
            !memcmp(hits[i].row->name.data, name, hits[i].row->name.size))
            hits[kept++] = hits[i];
    if (!code && !kept)
        code = ak_fail(e, APKG_NOT_FOUND,
                       "no enabled source with a kept index offers this name",
                       name);
    if (!code && kept > 1)
        qsort(hits, kept, sizeof *hits, hit_cmp);
    if (!code) {
        const char *state = search_state(hits, kept, &chosen);
        ak_buf_add(&b, "{\"name\":");
        json_text(&b, name, strlen(name));
        ak_buf_add(&b, ",\"offers\":[");
        for (size_t i = 0; i < kept; i++) {
            const apkg_channel_entry_view *r = hits[i].row;
            ak_buf_add(&b, "%s{\"app_first_added\":", i ? "," : "");
            day_json(&b, r->app_first_added);
            ak_buf_add(&b, ",\"archive_bytes\":\"%" PRIu64 "\",\"authority\":",
                       r->archive_bytes);
            json_text(&b, r->authority.data, r->authority.size);
            ak_buf_add(&b, ",\"category\":");
            field_json(&b, r->presentation, "category");
            ak_buf_add(&b, ",\"chosen\":%s,\"first_added\":",
                       i == chosen ? "true" : "false");
            day_json(&b, r->first_added);
            ak_buf_add(&b, ",\"license\":");
            field_json(&b, r->presentation, "license");
            ak_buf_add(&b, ",\"repository\":");
            field_json(&b, r->presentation, "repository");
            ak_buf_add(&b,
                       ",\"revision\":\"%" PRIu64 "\",\"signature\":\"%s\","
                       "\"source\":",
                       r->revision, signature_word(r->signature));
            json_text(&b, rows[hits[i].source].name,
                      strlen(rows[hits[i].source].name));
            ak_buf_add(&b, ",\"summary\":");
            field_json(&b, r->presentation, "summary");
            ak_buf_add(&b, ",\"system\":%s,\"target\":",
                       hits[i].system ? "true" : "false");
            json_text(&b, r->target.data, r->target.size);
            ak_buf_add(&b, ",\"target_matches\":%s,\"trust\":\"%s\","
                           "\"version\":",
                       r->target_matches ? "true" : "false",
                       trust_word(r->author_trust));
            json_text(&b, r->version.data, r->version.size);
            ak_buf_add(&b, "}");
        }
        ak_buf_add(&b, "],\"state\":\"%s\"}", state);
        code = finish(&b, result);
    }
    if (code && e && !*e)
        ak_fail(e, code, "the kept source indexes cannot be read", root);
    free(b.data);
    free(hits);
    for (size_t k = 0; channels && k < count; k++)
        apkg_channel_free(channels[k]);
    free(channels);
    ak_sources_local_free(&local);
    free(rows);
    apkg_snapshot_free(s);
    apkg_close(c);
    return code;
}

/* ---- distribution defaults ---------------------------------------------- */

/* The import file is written by people: whitespace and any key order are
 * accepted. Only what the format uses is read: objects, arrays, strings
 * (escapes \" \\ \/ only), true and false. */
typedef struct {
    const char *p, *end;
} reader;
static void skip(reader *r) {
    while (r->p < r->end && strchr(" \t\r\n", *r->p))
        r->p++;
}
static int literal(reader *r, const char *word) {
    size_t n = strlen(word);
    skip(r);
    if ((size_t)(r->end - r->p) < n || memcmp(r->p, word, n))
        return 0;
    r->p += n;
    return 1;
}
static int string(reader *r, char *out, size_t size) {
    size_t n = 0;
    skip(r);
    if (r->p >= r->end || *r->p != '"')
        return -1;
    r->p++;
    while (r->p < r->end && *r->p != '"') {
        char ch = *r->p++;
        if (ch == '\\') {
            if (r->p >= r->end || !strchr("\"\\/", *r->p))
                return -1;
            ch = *r->p++;
        }
        if ((unsigned char)ch < 0x20 || n + 1 >= size)
            return -1;
        out[n++] = ch;
    }
    if (r->p >= r->end)
        return -1;
    r->p++;
    out[n] = 0;
    return 0;
}
typedef struct {
    ak_source row;
    int enabled;
} import_row;
typedef struct {
    int present, named;
    char source[64], endpoint[AK_PATH], channel[33], package[128];
} import_system;
static int read_source(reader *r, import_row *out) {
    char key[16];
    int seen = 0;
    memset(out, 0, sizeof *out);
    out->enabled = 1;
    if (!literal(r, "{") || literal(r, "}"))
        return -1;
    do {
        if (string(r, key, sizeof key) || !literal(r, ":"))
            return -1;
        if (!strcmp(key, "name") && !(seen & 1)) {
            if (string(r, out->row.name, sizeof out->row.name))
                return -1;
            seen |= 1;
        } else if (!strcmp(key, "endpoint") && !(seen & 2)) {
            if (string(r, out->row.endpoint, sizeof out->row.endpoint))
                return -1;
            seen |= 2;
        } else if (!strcmp(key, "channel") && !(seen & 4)) {
            if (string(r, out->row.id, sizeof out->row.id))
                return -1;
            seen |= 4;
        } else if (!strcmp(key, "enabled") && !(seen & 8)) {
            if (literal(r, "true"))
                out->enabled = 1;
            else if (literal(r, "false"))
                out->enabled = 0;
            else
                return -1;
            seen |= 8;
        } else
            return -1;
    } while (literal(r, ","));
    return !literal(r, "}") || (seen & 7) != 7 ||
                   !ak_source_name_valid(out->row.name) ||
                   !ak_source_endpoint_valid(out->row.endpoint) ||
                   !ak_source_id_valid(out->row.id)
               ? -1
               : 0;
}
static int read_system(reader *r, import_system *out) {
    char key[16];
    int seen = 0;
    if (!literal(r, "{") || literal(r, "}"))
        return -1;
    strcpy(out->package, "aros-base");
    do {
        if (string(r, key, sizeof key) || !literal(r, ":"))
            return -1;
        if (!strcmp(key, "source") && !(seen & 1)) {
            if (string(r, out->source, sizeof out->source))
                return -1;
            seen |= 1;
        } else if (!strcmp(key, "endpoint") && !(seen & 2)) {
            if (string(r, out->endpoint, sizeof out->endpoint))
                return -1;
            seen |= 2;
        } else if (!strcmp(key, "channel") && !(seen & 4)) {
            if (string(r, out->channel, sizeof out->channel))
                return -1;
            seen |= 4;
        } else if (!strcmp(key, "package") && !(seen & 8)) {
            if (string(r, out->package, sizeof out->package))
                return -1;
            seen |= 8;
        } else
            return -1;
    } while (literal(r, ","));
    if (!literal(r, "}") || !package_valid(out->package))
        return -1;
    out->present = 1;
    out->named = (seen & 1) != 0;
    if (out->named)
        return (seen & 6) || !ak_source_name_valid(out->source) ? -1 : 0;
    return (seen & 6) != 6 || !ak_source_endpoint_valid(out->endpoint) ||
                   !ak_source_id_valid(out->channel)
               ? -1
               : 0;
}
static int read_import(const char *text, size_t size, import_row *rows,
                       size_t *count, import_system *system) {
    reader r = {text, text + size};
    char key[16];
    int seen = 0;
    *count = 0;
    memset(system, 0, sizeof *system);
    if (!literal(&r, "{") || literal(&r, "}"))
        return -1;
    do {
        if (string(&r, key, sizeof key) || !literal(&r, ":"))
            return -1;
        if (!strcmp(key, "sources") && !(seen & 1)) {
            if (!literal(&r, "["))
                return -1;
            if (!literal(&r, "]")) {
                do {
                    if (*count == AK_SOURCES)
                        return -2;
                    if (read_source(&r, &rows[*count]))
                        return -1;
                    for (size_t k = 0; k < *count; k++)
                        if (!strcmp(rows[k].row.name, rows[*count].row.name))
                            return -1;
                    (*count)++;
                } while (literal(&r, ","));
                if (!literal(&r, "]"))
                    return -1;
            }
            seen |= 1;
        } else if (!strcmp(key, "system") && !(seen & 2)) {
            if (read_system(&r, system))
                return -1;
            seen |= 2;
        } else
            return -1;
    } while (literal(&r, ","));
    if (!literal(&r, "}"))
        return -1;
    skip(&r);
    return r.p == r.end && (seen & 1) ? 0 : -1;
}
static apkg_status select_system(const char *root, const ak_source *rows,
                                 size_t count, const char *source,
                                 const char *endpoint, const char *identity,
                                 const char *package, int only_if_unset,
                                 apkg_error **e) {
    ak_sources_local local = {0};
    apkg_status code = ak_sources_local_read(root, &local);
    if (!code && !(only_if_unset && local.system)) {
        local.system_name[0] = 0;
        if (source) {
            size_t i = 0;
            while (i < count && strcmp(rows[i].name, source))
                i++;
            if (i == count)
                code = ak_fail(e, APKG_NOT_FOUND,
                               "the root lists no such source", source);
            else {
                strcpy(local.system_name, rows[i].name);
                strcpy(local.system_endpoint, rows[i].endpoint);
                strcpy(local.system_id, rows[i].id);
            }
        } else {
            strcpy(local.system_endpoint, endpoint);
            strcpy(local.system_id, identity);
        }
        if (!code) {
            strcpy(local.system_package, package ? package : "aros-base");
            local.system = 1;
            code = ak_sources_local_write(root, &local);
        }
    }
    ak_sources_local_free(&local);
    return code;
}
apkg_status apkg_client_source_import(const char *root, const char *file,
                                      apkg_confirm_fn confirm, void *user,
                                      const apkg_observer *observer,
                                      apkg_result **out, apkg_error **e) {
    unsigned char *bytes = NULL;
    size_t size = 0, count = 0, listed = 0, n = 0;
    import_row *wanted = NULL;
    import_system system;
    ak_source *rows = NULL, *add = NULL;
    int *enabled = NULL;
    apkg_ctx *c = NULL;
    apkg_snapshot *s = NULL;
    char base[AK_PATH];
    apkg_status code;
    if (e)
        *e = NULL;
    if (out)
        *out = NULL;
    if (!root || !file || !confirm || !out)
        return APKG_INVALID;
    if (ak_read(file, &bytes, &size, IMPORT_MAX))
        return ak_fail(e, io_status(), "the source file cannot be read", file);
    wanted = calloc(AK_SOURCES, sizeof *wanted);
    if (!wanted) {
        free(bytes);
        return APKG_NOMEM;
    }
    int read = read_import((const char *)bytes, size, wanted, &count, &system);
    if (read == -2)
        code = ak_fail(e, APKG_LIMIT,
                       "a source list holds at most 256 sources in 64 KiB",
                       file);
    else if (read)
        code = ak_fail(e, APKG_INVALID,
                       "the source file is not a valid source list", file);
    else
        code = open_read(root, &c, &s, e);
    free(bytes);
    if (!code) {
        strcpy(base, c->root);
        code = ak_sources_rows(s->raw, &rows, &listed, 0);
    }
    apkg_snapshot_free(s);
    apkg_close(c);
    s = NULL;
    c = NULL;
    if (!code) {
        add = calloc(count ? count : 1, sizeof *add);
        enabled = calloc(count ? count : 1, sizeof *enabled);
        if (!add || !enabled)
            code = APKG_NOMEM;
    }
    for (size_t k = 0; !code && k < count; k++) {
        const ak_source *w = &wanted[k].row;
        int listed_already = 0;
        for (size_t i = 0; !code && i < listed && !listed_already; i++) {
            if (!strcmp(rows[i].id, w->id) &&
                !strcmp(rows[i].endpoint, w->endpoint))
                listed_already = 1; /* perhaps under a name of its own */
            else if (!strcmp(rows[i].name, w->name))
                code = ak_fail(e, APKG_CONFLICT,
                               "the root lists this name for another source",
                               w->name);
        }
        if (!code && !listed_already) {
            add[n] = *w;
            enabled[n++] = wanted[k].enabled;
        }
    }
    if (!code && n)
        code = ak_sources_add_rows(root, add, enabled, n, confirm, user,
                                   observer, out, e);
    else if (!code) {
        apkg_result *r = calloc(1, sizeof *r);
        if (!r)
            code = APKG_NOMEM;
        else {
            r->view.status = APKG_OK;
            r->view.outcome = APKG_UNCHANGED;
            *out = r;
        }
    }
    if (!code && system.present) {
        /* The list now holds the new sources; a named one resolves there. */
        ak_source *after = NULL;
        size_t total = 0;
        code = open_read(root, &c, &s, e);
        if (!code)
            code = ak_sources_rows(s->raw, &after, &total, 0);
        if (!code)
            code = select_system(base, after, total,
                                 system.named ? system.source : NULL,
                                 system.endpoint, system.channel,
                                 system.package, 1, e);
        free(after);
        if (code && e && !*e)
            ak_fail(e, code, "the system source cannot be selected", root);
    }
    apkg_snapshot_free(s);
    apkg_close(c);
    free(wanted);
    free(rows);
    free(add);
    free(enabled);
    return code;
}

/* ---- system source ------------------------------------------------------ */

apkg_status apkg_client_system_source_set(const char *root, const char *source,
                                          const char *identity,
                                          const char *package,
                                          apkg_error **e) {
    apkg_ctx *c = NULL;
    apkg_snapshot *s = NULL;
    ak_source *rows = NULL;
    size_t count = 0;
    apkg_status code;
    if (e)
        *e = NULL;
    if (!root || !source || (package && !package_valid(package)) ||
        (identity ? !ak_source_id_valid(identity) ||
                        !ak_source_endpoint_valid(source)
                  : !ak_source_name_valid(source)))
        return APKG_INVALID;
    code = open_read(root, &c, &s, e);
    if (!code)
        code = ak_sources_rows(s->raw, &rows, &count, 0);
    if (!code)
        code = select_system(c->root, rows, count, identity ? NULL : source,
                             source, identity, package, 0, e);
    if (code && e && !*e)
        ak_fail(e, code, "the system source cannot be selected", source);
    free(rows);
    apkg_snapshot_free(s);
    apkg_close(c);
    return code;
}
apkg_status ak_system_source(const char *root, char endpoint[AK_PATH],
                             char id[33], char package[128]) {
    char resolved[AK_PATH];
    ak_identity identity;
    ak_sources_local local;
    /* The path an opened context binds, so that both find one file. */
    if (strlen(root) >= AK_PATH)
        return APKG_INVALID;
    if (ak_resolve(root, resolved, &identity))
        strcpy(resolved, root);
    apkg_status code = ak_sources_local_read(resolved, &local);
    if (!code && !local.system)
        code = APKG_NOT_FOUND;
    if (!code) {
        strcpy(endpoint, local.system_endpoint);
        strcpy(id, local.system_id);
        strcpy(package, local.system_package);
    }
    ak_sources_local_free(&local);
    return code;
}
apkg_status apkg_client_system_source_get(const char *root, int json,
                                          char **text, apkg_error **e) {
    apkg_ctx *c = NULL;
    apkg_snapshot *s = NULL;
    ak_sources_local local = {0};
    ak_buf b = {0};
    apkg_status code;
    if (e)
        *e = NULL;
    if (!text)
        return APKG_INVALID;
    *text = NULL;
    if (!root || (json != 0 && json != 1))
        return APKG_INVALID;
    b.max = 2 * AK_PATH;
    code = open_read(root, &c, &s, e);
    if (!code)
        code = ak_sources_local_read(c->root, &local);
    if (!code && !local.system)
        code = ak_fail(e, APKG_NOT_FOUND, "the root has no system source", root);
    if (!code) {
        if (json)
            system_json(&b, &local);
        else
            ak_buf_add(&b, "%s\t%s\t%s\t%s\n",
                       *local.system_name ? local.system_name : "-",
                       local.system_endpoint, local.system_id,
                       local.system_package);
        code = finish(&b, text);
    }
    if (code && e && !*e)
        ak_fail(e, code, "the system source cannot be read", root);
    free(b.data);
    ak_sources_local_free(&local);
    apkg_snapshot_free(s);
    apkg_close(c);
    return code;
}
