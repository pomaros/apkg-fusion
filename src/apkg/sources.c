/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 John Knipper */
/* The root's own ordered list of named sources.
 *
 * A machine that installs from the same places every day names them once.
 * The list belongs to the root, as pkg's channel list did, and changes only
 * through a plan the operator approves; adding a source grants no key, so a
 * source whose channel the policy does not trust cannot be added. Install by
 * name reads every source in order: the newest trusted candidate wins, an
 * equal version goes to the earlier source, dependencies are pooled across
 * the list, and each package is prepared from the source that offers it. */
#include "apkg_client.h"
#include "internal.h"
#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* A source name is what users see in lists ("AROS Packages"): letters,
 * digits, "._-" and single spaces between words; it starts and ends with a
 * letter or digit. */
static int name_valid(const char *n) {
    size_t len = strlen(n);
    if (!len || len > 63 || !isalnum((unsigned char)n[0]) ||
        !isalnum((unsigned char)n[len - 1]))
        return 0;
    for (size_t i = 0; i < len; i++)
        if (!isalnum((unsigned char)n[i]) && !strchr("._-", n[i]) &&
            !(n[i] == ' ' && n[i + 1] != ' '))
            return 0;
    return 1;
}
/* Printable ASCII, so the canonical encoding needs no escapes. */
static int endpoint_valid(const char *e) {
    size_t len = strlen(e);
    if (!len || len >= AK_PATH)
        return 0;
    for (size_t i = 0; i < len; i++)
        if (e[i] < 0x20 || e[i] > 0x7e || e[i] == '"' || e[i] == '\\')
            return 0;
    return 1;
}
static int id_valid(const char *id) {
    if (strlen(id) != 32)
        return 0;
    for (size_t i = 0; i < 32; i++)
        if (!isdigit((unsigned char)id[i]) && !(id[i] >= 'a' && id[i] <= 'f'))
            return 0;
    return 1;
}
typedef ak_source source;
int ak_source_name_valid(const char *n) { return n && name_valid(n); }
int ak_source_endpoint_valid(const char *e) { return e && endpoint_valid(e); }
int ak_source_id_valid(const char *id) { return id && id_valid(id); }
/* Entries of a list array, without reading them. */
static size_t list_length(const ak_json *j, int array) {
    size_t n = 0;
    if (array < 0 || j->tokens[array].type != '[')
        return 0;
    for (size_t i = (size_t)array + 1; i < j->tokens[array].next;
         i = j->tokens[i].next)
        n++;
    return n;
}
/* Reads a list into rows (room for `room`); -1 on an invalid list, one over
 * AK_SOURCES entries or over AK_SOURCES_BYTES. An absent list is empty. */
static int read_list(const ak_json *j, int array, source *rows, size_t room,
                     size_t *count) {
    *count = 0;
    if (array < 0)
        return 0;
    if (j->tokens[array].type != '[' ||
        j->tokens[array].end - j->tokens[array].start > AK_SOURCES_BYTES)
        return -1;
    for (size_t i = (size_t)array + 1; i < j->tokens[array].next;
         i = j->tokens[i].next) {
        source *r = &rows[*count];
        if (*count == AK_SOURCES || *count == room ||
            !ak_fields(j, (int)i, (const char *const[]){"endpoint", "id", "name"},
                       3) ||
            ak_string(j, ak_member(j, (int)i, "endpoint"), r->endpoint,
                      sizeof r->endpoint) ||
            ak_string(j, ak_member(j, (int)i, "id"), r->id, sizeof r->id) ||
            ak_string(j, ak_member(j, (int)i, "name"), r->name, sizeof r->name) ||
            !endpoint_valid(r->endpoint) || !id_valid(r->id) ||
            !name_valid(r->name))
            return -1;
        for (size_t k = 0; k < *count; k++)
            if (!strcmp(rows[k].name, r->name) ||
                (!strcmp(rows[k].id, r->id) &&
                 !strcmp(rows[k].endpoint, r->endpoint)))
                return -1;
        (*count)++;
    }
    return 0;
}
int ak_sources_valid(const ak_json *j, int array) {
    source *rows;
    size_t count, room;
    int ok;
    if (array < 0)
        return 1;
    room = list_length(j, array);
    if (room > AK_SOURCES)
        return 0;
    rows = malloc((room ? room : 1) * sizeof *rows);
    if (!rows) {
        errno = ENOMEM;
        return 0;
    }
    /* A stored list is never empty: no list is its canonical form. */
    ok = !read_list(j, array, rows, room, &count) && count;
    free(rows);
    return ok;
}
char *ak_sources_field(const char *array) {
    static const char prefix[] = ",\"sources\":";
    if (!strcmp(array, "[]"))
        return ak_copy("", 0);
    size_t n = strlen(array);
    char *out = malloc(sizeof prefix + n);
    if (out) {
        memcpy(out, prefix, sizeof prefix - 1);
        memcpy(out + sizeof prefix - 1, array, n + 1);
    }
    return out;
}
static const char *list_of(const apkg_snapshot *s) {
    return *s->sources_field ? s->sources_field + strlen(",\"sources\":") : "[]";
}
static char *format_list(const source *rows, size_t count) {
    ak_buf b = {0};
    b.max = AK_SOURCES * (AK_PATH + 160);
    ak_buf_add(&b, "[");
    for (size_t i = 0; i < count; i++)
        ak_buf_add(&b, "%s{\"endpoint\":\"%s\",\"id\":\"%s\",\"name\":\"%s\"}",
                   i ? "," : "", rows[i].endpoint, rows[i].id, rows[i].name);
    ak_buf_add(&b, "]");
    if (b.bad) {
        free(b.data);
        return NULL;
    }
    return b.data;
}
apkg_status ak_sources_rows(const char *state, source **out, size_t *count,
                            size_t extra) {
    ak_json j = {0};
    apkg_status code = APKG_OK;
    *out = NULL;
    *count = 0;
    int parsed = ak_json_parse(state, strlen(state), &j);
    if (parsed)
        return parsed == -2 ? APKG_NOMEM : APKG_INVALID;
    int array = ak_member(&j, ak_member(&j, 0, "body"), "sources");
    size_t room = list_length(&j, array);
    if (room > AK_SOURCES)
        code = APKG_INVALID;
    else if (!(*out = malloc((room + extra ? room + extra : 1) * sizeof **out)))
        code = APKG_NOMEM;
    else if (read_list(&j, array, *out, room, count))
        code = APKG_INVALID;
    ak_json_free(&j);
    if (code) {
        free(*out);
        *out = NULL;
        *count = 0;
    }
    return code;
}
apkg_status ak_sources_delta(const char *before_state, const char *after_state,
                             ak_buf *out) {
    source *old = NULL, *now = NULL;
    size_t on, nn;
    apkg_status code = ak_sources_rows(before_state, &old, &on, 0);
    if (!code)
        code = ak_sources_rows(after_state, &now, &nn, 0);
    if (code) {
        free(old);
        free(now);
        return code;
    }
    for (size_t i = 0; i < nn; i++) {
        size_t k;
        for (k = 0; k < on; k++)
            if (!strcmp(old[k].name, now[i].name) &&
                !strcmp(old[k].id, now[i].id) &&
                !strcmp(old[k].endpoint, now[i].endpoint))
                break;
        if (k == on)
            ak_buf_add(out, "Add source %s: channel %s at %s\n", now[i].name,
                       now[i].id, now[i].endpoint);
    }
    for (size_t k = 0; k < on; k++) {
        size_t i;
        for (i = 0; i < nn; i++)
            if (!strcmp(old[k].name, now[i].name) &&
                !strcmp(old[k].id, now[i].id) &&
                !strcmp(old[k].endpoint, now[i].endpoint))
                break;
        if (i == nn)
            ak_buf_add(out, "Remove source %s: channel %s at %s\n", old[k].name,
                       old[k].id, old[k].endpoint);
    }
    ak_buf_add(out, nn ? "Source order:\n" : "No sources remain.\n");
    for (size_t i = 0; i < nn; i++)
        ak_buf_add(out, "  %zu. %s\n", i + 1, now[i].name);
    ak_buf_add(out, "No key is granted; installed packages are unchanged.\n");
    free(old);
    free(now);
    return out->bad ? (apkg_status)out->bad : APKG_OK;
}
apkg_status apkg_plan_sources(apkg_ctx *c, const apkg_snapshot *s,
                              apkg_bytes list, apkg_plan **out,
                              apkg_error **e) {
    ak_json j = {0}, root = {0};
    source *rows = NULL;
    size_t count;
    char *text = NULL, *entries = NULL;
    apkg_status code;
    if (e)
        *e = NULL;
    if (!out)
        return APKG_INVALID;
    *out = NULL;
    if (!c || !s || !list.data || !list.size)
        return APKG_INVALID;
    if (c->mode != APKG_WRITE)
        return APKG_POLICY;
    if (s->view.state != APKG_ROOT_READY)
        return s->view.state == APKG_ROOT_PENDING ? APKG_RECOVERY_REQUIRED
                                                  : APKG_POLICY;
    if (list.size > AK_SOURCES_BYTES)
        return ak_fail(e, APKG_LIMIT,
                       "a source list holds at most 256 sources in 64 KiB",
                       "");
    {
        int parsed = ak_json_parse(list.data, list.size, &j);
        size_t room = parsed ? 0 : list_length(&j, 0);
        if (!parsed && room > AK_SOURCES) {
            ak_json_free(&j);
            return ak_fail(e, APKG_LIMIT,
                           "a source list holds at most 256 sources in 64 KiB",
                           "");
        }
        rows = parsed ? NULL : malloc((room ? room : 1) * sizeof *rows);
        if (!parsed && !rows) {
            ak_json_free(&j);
            return APKG_NOMEM;
        }
        if (parsed || read_list(&j, 0, rows, room, &count)) {
            ak_json_free(&j);
            free(rows);
            return parsed == -2 ? APKG_NOMEM
                                : ak_fail(e, APKG_INVALID,
                                          "invalid source list", "");
        }
    }
    ak_json_free(&j);
    free(rows);
    text = ak_copy(list.data, list.size);
    if (!text)
        return APKG_NOMEM;
    if (!strcmp(text, list_of(s))) {
        free(text);
        return ak_fail(e, APKG_INVALID, "the source list is unchanged", "");
    }
    {
        int parsed = ak_json_parse(s->raw, s->view.source_record.size, &root);
        if (parsed) {
            free(text);
            return parsed == -2 ? APKG_NOMEM : APKG_INVALID;
        }
    }
    entries = ak_slice(&root,
                       ak_member(&root, ak_member(&root, 0, "body"), "installed"));
    ak_json_free(&root);
    if (!entries) {
        free(text);
        return APKG_NOMEM;
    }
    code = ak_plan_records_heads(c, s, entries, APKG_PLAN_SOURCES, NULL,
                                 s->channel_heads, s->qualification_records,
                                 NULL, text, out, e);
    free(entries);
    free(text);
    if (!code) {
        apkg_plan *p = *out;
        p->effects[0].kind = APKG_EFFECT_DATABASE;
        p->effects[0].destination.data = ".apkg/state#sources";
        p->effects[0].destination.size = strlen(p->effects[0].destination.data);
        p->effects[0].record.data = (unsigned char *)p->root_record;
        p->effects[0].record.size = strlen(p->root_record);
    }
    if (code && e && !*e)
        ak_fail(e, code, "source list change refused", "");
    return code;
}

/* ---- client operations ---------------------------------------------- */

static apkg_status open_root(const char *root, apkg_mode mode,
                             const char *store, apkg_ctx **c,
                             apkg_snapshot **s, apkg_error **e) {
    apkg_open_options o = {0};
    o.contract_version = APKG_CONTRACT_VERSION;
    o.struct_size = sizeof o;
    ak_client_store(&o, store);
    o.mode = mode;
    o.root = (apkg_text){root, strlen(root)};
    apkg_status code = apkg_open(&o, c, e);
    if (!code)
        code = apkg_snapshot_read(*c, s, e);
    if (!code && (*s)->view.state != APKG_ROOT_READY)
        code = (*s)->view.state == APKG_ROOT_PENDING ? APKG_RECOVERY_REQUIRED
                                                     : APKG_POLICY;
    return code;
}
apkg_status ak_source_open(apkg_ctx *c, const source *r, uint64_t floor,
                           const apkg_observer *observer, apkg_channel **out,
                           apkg_error **e) {
    apkg_id id;
    apkg_text endpoint = {r->endpoint, strlen(r->endpoint)};
    if (ak_hex(r->id, id.bytes, 16))
        return APKG_INVALID;
    return ak_http_url(r->endpoint)
               ? apkg_channel_open_http(c, endpoint, &id, floor, observer, out,
                                        e)
               : apkg_channel_open_file(c, endpoint, &id, floor, out, e);
}
static apkg_status open_channel(apkg_ctx *c, const source *r,
                                const apkg_observer *observer,
                                apkg_channel **out, apkg_error **e) {
    return ak_source_open(c, r, 0, observer, out, e);
}
static apkg_status apply_list(apkg_ctx *c, const apkg_snapshot *s,
                              const source *rows, size_t count,
                              apkg_confirm_fn confirm, void *user,
                              const apkg_observer *observer, apkg_result **out,
                              apkg_error **e) {
    apkg_plan *p = NULL;
    apkg_approval *a = NULL;
    char *text = NULL, *list = format_list(rows, count);
    apkg_status code = list ? APKG_OK : APKG_NOMEM;
    if (!code)
        code = apkg_plan_sources(c, s, (apkg_bytes){(unsigned char *)list,
                                                    strlen(list)},
                                 &p, e);
    if (!code)
        code = apkg_plan_format(p, &text);
    if (!code && (!confirm(user, p, text) || ak_cancelled(observer)))
        code = APKG_CANCELLED;
    if (!code)
        code = apkg_plan_approve(c, p, &p->view.plan_digest, &a, e);
    if (!code)
        code = apkg_execute(c, p, a, observer, out, e);
    free(list);
    apkg_client_text_free(text);
    apkg_approval_free(a);
    apkg_plan_free(p);
    return code;
}
static apkg_status list_full(apkg_error **e) {
    return ak_fail(e, APKG_LIMIT,
                   "a source list holds at most 256 sources in 64 KiB", "");
}
/* After an approved list change: a new source starts enabled with the index
 * read when it was verified; a removed one leaves no local state. Local
 * state is a convenience, so failing to write it changes no outcome. */
static void settle_added(const char *root, const source *r,
                         const apkg_channel *channel, int enabled) {
    ak_sources_local local;
    if (!ak_sources_local_read(root, &local)) {
        if (!ak_source_set_enabled(&local, r->name, enabled))
            ak_sources_local_write(root, &local);
        ak_sources_local_free(&local);
    }
    if (channel)
        ak_source_keep(root, r, channel);
}
apkg_status ak_sources_add_rows(const char *root, const source *add,
                                const int *enabled, size_t n,
                                apkg_confirm_fn confirm, void *user,
                                const apkg_observer *observer,
                                apkg_result **out, apkg_error **e) {
    apkg_ctx *c = NULL;
    apkg_snapshot *s = NULL;
    apkg_channel **channels = NULL;
    source *rows = NULL;
    size_t count = 0;
    apkg_status code;
    if (n > AK_SOURCES)
        return list_full(e);
    channels = calloc(n ? n : 1, sizeof *channels);
    if (!channels)
        return APKG_NOMEM;
    code = open_root(root, APKG_WRITE, NULL, &c, &s, e);
    if (!code)
        code = ak_sources_rows(s->raw, &rows, &count, n);
    /* The bounds first, before any source is read. */
    if (!code) {
        size_t bytes = 2;
        for (size_t i = 0; i < count + n; i++) {
            const source *r = i < count ? &rows[i] : &add[i - count];
            bytes += strlen(r->endpoint) + strlen(r->name) + 66;
        }
        if (count + n > AK_SOURCES || bytes > AK_SOURCES_BYTES)
            code = list_full(e);
    }
    for (size_t k = 0; !code && k < n; k++) {
        for (size_t i = 0; !code && i < count; i++)
            if (!strcmp(rows[i].name, add[k].name) ||
                (!strcmp(rows[i].id, add[k].id) &&
                 !strcmp(rows[i].endpoint, add[k].endpoint)))
                code = ak_fail(e, APKG_CONFLICT,
                               "the root already lists this source",
                               rows[i].name);
        if (!code && count == AK_SOURCES)
            code = list_full(e);
        if (!code) {
            rows[count] = add[k];
            /* The channel must open and verify under the current policy:
             * adding a source never stands in for granting its key. */
            code = open_channel(c, &rows[count], observer, &channels[k], e);
            if (code && e && !*e)
                ak_fail(e, code, "the source cannot be read", add[k].name);
            count++;
        }
    }
    if (!code)
        code = apply_list(c, s, rows, count, confirm, user, observer, out, e);
    if (!code)
        for (size_t k = 0; k < n; k++)
            settle_added(c->root, &add[k], channels[k],
                         enabled ? enabled[k] : 1);
    for (size_t k = 0; k < n; k++)
        apkg_channel_free(channels[k]);
    free(channels);
    apkg_snapshot_free(s);
    apkg_close(c);
    free(rows);
    return code;
}
apkg_status apkg_client_source_add(const char *root, const char *name,
                                   const char *endpoint, const char *identity,
                                   apkg_confirm_fn confirm, void *user,
                                   const apkg_observer *observer,
                                   apkg_result **out, apkg_error **e) {
    source row;
    if (e)
        *e = NULL;
    if (out)
        *out = NULL;
    if (!root || !name || !endpoint || !identity || !confirm || !out)
        return APKG_INVALID;
    if (!name_valid(name))
        return ak_fail(e, APKG_INVALID,
                       "a source name has letters, digits, \"._-\" and single "
                       "spaces, starts and ends with a letter or digit, and "
                       "has at most 63 characters",
                       name);
    if (!endpoint_valid(endpoint))
        return ak_fail(e, APKG_INVALID,
                       "a source address is a drawer or an https:// URL in "
                       "printable ASCII",
                       endpoint);
    if (!id_valid(identity))
        return ak_fail(e, APKG_INVALID,
                       "a channel id has 32 lowercase hexadecimal digits",
                       identity);
    strcpy(row.name, name);
    strcpy(row.id, identity);
    strcpy(row.endpoint, endpoint);
    return ak_sources_add_rows(root, &row, NULL, 1, confirm, user, observer,
                               out, e);
}
apkg_status apkg_client_source_remove(const char *root, const char *name,
                                      apkg_confirm_fn confirm, void *user,
                                      const apkg_observer *observer,
                                      apkg_result **out, apkg_error **e) {
    apkg_ctx *c = NULL;
    apkg_snapshot *s = NULL;
    source *rows = NULL;
    size_t count = 0, k = 0;
    int found = 0;
    apkg_status code;
    if (e)
        *e = NULL;
    if (out)
        *out = NULL;
    if (!root || !name || !confirm || !out)
        return APKG_INVALID;
    code = open_root(root, APKG_WRITE, NULL, &c, &s, e);
    if (!code)
        code = ak_sources_rows(s->raw, &rows, &count, 0);
    for (size_t i = 0; !code && i < count; i++) {
        if (!strcmp(rows[i].name, name)) {
            found = 1;
            continue;
        }
        rows[k++] = rows[i];
    }
    if (!code && !found)
        code = ak_fail(e, APKG_NOT_FOUND, "the root lists no such source", name);
    if (!code)
        code = apply_list(c, s, rows, k, confirm, user, observer, out, e);
    if (!code)
        ak_source_forget(c->root, name);
    apkg_snapshot_free(s);
    apkg_close(c);
    free(rows);
    return code;
}
apkg_status apkg_client_source_list(const char *root, char **text,
                                    apkg_error **e) {
    return apkg_client_source_list_format(root, 0, text, e);
}
static int text_equal(apkg_text t, const char *s) {
    return t.size == strlen(s) && !memcmp(t.data, s, t.size);
}
static int row_system(const apkg_channel_entry_view *row) {
    ak_json j = {0};
    int system;
    if (ak_json_parse(row->descriptor.data, row->descriptor.size, &j))
        return -1;
    system = ak_equal(&j, ak_member(&j, ak_member(&j, 0, "body"), "kind"),
                      "system");
    ak_json_free(&j);
    return system;
}
/* Install or upgrade `name` from the opened channels, in precedence order.
 * A NULL confirm approves the plan as made: the caller is unattended and has
 * fixed its inputs (source, policy, takeover) beforehand. rows (NULL for a
 * bare channel) name the root's listed sources: they never supply a system
 * package, and those marked kept_only were read from their kept index. */
static apkg_status install_named(apkg_ctx *c, const apkg_snapshot *s,
                                 apkg_channel *const *channels,
                                 const source *rows,
                                 const unsigned char *kept_only, size_t count,
                                 const char *name, int recommendations,
                                 apkg_confirm_fn confirm, void *user,
                                 const apkg_observer *observer,
                                 apkg_result **out, apkg_error **e) {
    apkg_plan *p = NULL;
    apkg_approval *a = NULL;
    char *text = NULL;
    size_t best_k = 0, system_k = 0, other_k = 0;
    const apkg_channel_entry_view *best = NULL;
    int current = 0, other_target = 0, system = 0, other_authority = 0;
    apkg_status code = APKG_OK;
    for (size_t k = 0; !code && k < count; k++) {
        const apkg_channel_view *view = apkg_channel_get(channels[k]);
        for (uint64_t i = 0; !code && i < view->entry_count; i++) {
            const apkg_channel_entry_view *row;
            apkg_candidate_view state;
            code = apkg_channel_entry_at(channels[k], i, &row, e);
            if (!code)
                code = apkg_channel_compare(s, channels[k], i, &state, e);
            if (code || !text_equal(row->name, name))
                continue;
            if (rows) {
                int kind = row_system(row);
                if (kind < 0) {
                    code = APKG_INVALID;
                    break;
                }
                if (kind) {
                    if (!system++)
                        system_k = k;
                    continue;
                }
            }
            if (state.state == APKG_CANDIDATE_CURRENT)
                current = 1;
            if (state.state == APKG_CANDIDATE_OTHER_AUTHORITY &&
                !other_authority++)
                other_k = k;
            if (row->author_trust == APKG_TRUST_ACCEPTED && !row->target_matches)
                other_target = 1;
            if ((state.state != APKG_CANDIDATE_NOT_INSTALLED &&
                 state.state != APKG_CANDIDATE_NEWER) ||
                row->author_trust != APKG_TRUST_ACCEPTED || !row->target_matches)
                continue;
            if (!best) {
                best = row;
                best_k = k;
                continue;
            }
            if (best->authority.size != row->authority.size ||
                memcmp(best->authority.data, row->authority.data,
                       row->authority.size)) {
                code = ak_fail(e, APKG_CONFLICT,
                               "sources offer this name from different "
                               "authors; install from one channel explicitly",
                               name);
                break;
            }
            char x[256], y[256];
            if (row->version.size >= sizeof x || best->version.size >= sizeof y) {
                code = APKG_LIMIT;
                break;
            }
            memcpy(x, row->version.data, row->version.size);
            x[row->version.size] = 0;
            memcpy(y, best->version.data, best->version.size);
            y[best->version.size] = 0;
            int order = ak_version_compare(x, y);
            if (order == 0)
                order = row->revision > best->revision   ? 1
                        : row->revision < best->revision ? -1
                                                         : 0;
            if (order == 2 ||
                (order == 0 && k == best_k &&
                 memcmp(row->descriptor_digest.bytes,
                        best->descriptor_digest.bytes, 32))) {
                code = ak_fail(e, APKG_CONFLICT,
                               "candidates have no defined order; install "
                               "from one channel explicitly",
                               name);
                break;
            }
            if (order == 1) { /* equal versions stay with the earlier source */
                best = row;
                best_k = k;
            }
        }
    }
    if (!code && !best) {
        if (current) {
            apkg_result *r = calloc(1, sizeof *r);
            if (!r)
                code = APKG_NOMEM;
            else {
                r->view.status = APKG_OK;
                r->view.outcome = APKG_UNCHANGED;
                *out = r;
            }
        } else if (other_authority)
            /* The installed package's authority is pinned: a build signed
             * by another authority is never a silent replacement. */
            code = ak_fail(e, APKG_CONFLICT,
                           "the installed package comes from another "
                           "authority than this source's build; remove it "
                           "first to change authority",
                           rows ? rows[other_k].name : name);
        else if (system)
            code = ak_fail(e, APKG_POLICY,
                           "this is a system package; an application source "
                           "never supplies one (use the system source)",
                           rows[system_k].name);
        else if (other_target)
            code = ak_fail(e, APKG_TARGET,
                           "the listed sources have this package built only "
                           "for another system", name);
        else
            code = ak_fail(e, APKG_NOT_FOUND,
                           "no listed source offers a trusted candidate", name);
    }
    if (!code && best && kept_only && kept_only[best_k])
        code = ak_fail(e, APKG_NETWORK,
                       "the source offering this build cannot be reached; "
                       "only its kept index was read",
                       rows[best_k].name);
    if (!code && best) {
        code = ak_plan_channels_install(
            c, s, (const apkg_channel *const *)channels, count, best_k,
            &best->descriptor_digest, recommendations, rows != NULL, observer,
            &p, e);
        if (!code)
            code = apkg_plan_format(p, &text);
        if (!code && ((confirm && !confirm(user, p, text)) || ak_cancelled(observer)))
            code = APKG_CANCELLED;
        if (!code)
            code = apkg_plan_approve(c, p, &p->view.plan_digest, &a, e);
        if (!code)
            code = apkg_execute(c, p, a, observer, out, e);
    }
    apkg_client_text_free(text);
    apkg_approval_free(a);
    apkg_plan_free(p);
    return code;
}
apkg_status ak_channels_install_named(apkg_ctx *c, const apkg_snapshot *s,
                                      apkg_channel *const *channels,
                                      size_t count, const char *name,
                                      int recommendations,
                                      apkg_confirm_fn confirm, void *user,
                                      const apkg_observer *observer,
                                      apkg_result **out, apkg_error **e) {
    return install_named(c, s, channels, NULL, NULL, count, name,
                         recommendations, confirm, user, observer, out, e);
}
apkg_status ak_channels_install_listed(apkg_ctx *c, const apkg_snapshot *s,
                                       apkg_channel *const *channels,
                                       const source *rows,
                                       const unsigned char *kept_only,
                                       size_t count, const char *name,
                                       int recommendations,
                                       apkg_confirm_fn confirm, void *user,
                                       const apkg_observer *observer,
                                       apkg_result **out, apkg_error **e) {
    return install_named(c, s, channels, rows, kept_only, count, name,
                         recommendations, confirm, user, observer, out, e);
}
/* A source that answered with nothing usable: unreachable, or refused. */
static int unreachable(apkg_status code) {
    return code == APKG_IO || code == APKG_NETWORK || code == APKG_NOT_FOUND;
}
apkg_status ak_client_source_install(const char *root, const char *name,
                                     int recommendations, int takeover,
                                     const char *store, apkg_confirm_fn confirm,
                                     void *user,
                                     const apkg_observer *observer,
                                     apkg_result **out, apkg_error **e) {
    apkg_ctx *c = NULL;
    apkg_snapshot *s = NULL;
    apkg_channel **channels = NULL;
    unsigned char *kept_only = NULL;
    ak_sources_local local = {0};
    source *rows = NULL;
    size_t count = 0, enabled = 0, bytes = 0;
    apkg_status code;
    if (e)
        *e = NULL;
    if (out)
        *out = NULL;
    if (!root || !name || !*name || !confirm || !out ||
        (recommendations != 0 && recommendations != 1) ||
        (takeover != 0 && takeover != 1))
        return APKG_INVALID;
    code = open_root(root, APKG_WRITE, store, &c, &s, e);
    if (!code)
        code = apkg_plan_system_takeover(c, takeover);
    if (!code)
        code = ak_sources_rows(s->raw, &rows, &count, 0);
    if (!code)
        code = ak_sources_local_read(c->root, &local);
    /* Disabled sources stay listed but take no part. */
    for (size_t k = 0; !code && k < count; k++)
        if (!ak_source_disabled(&local, rows[k].name))
            rows[enabled++] = rows[k];
    if (!code && !count)
        code = ak_fail(e, APKG_NOT_FOUND, "the root lists no sources", root);
    else if (!code && !enabled)
        code = ak_fail(e, APKG_NOT_FOUND, "every listed source is disabled",
                       root);
    if (!code) {
        channels = calloc(enabled, sizeof *channels);
        kept_only = calloc(enabled, 1);
        if (!channels || !kept_only)
            code = APKG_NOMEM;
    }
    /* Every enabled source is read, never below the index kept for it. One
     * that cannot be read takes part through its kept index; one with none
     * refuses rather than silently narrowing the choice. */
    for (size_t k = 0; !code && k < enabled; k++) {
        apkg_channel *kept = NULL;
        ak_source_kept_info info;
        apkg_error *detail = NULL;
        int have = !ak_source_kept(c, &rows[k], &kept, &info);
        code = ak_source_open(c, &rows[k], have ? info.sequence : 0, observer,
                              &channels[k], &detail);
        if (!code) {
            const apkg_channel_view *v = apkg_channel_get(channels[k]);
            if (!have || v->sequence > info.sequence)
                ak_source_keep(c->root, &rows[k], channels[k]);
            apkg_error_free(detail);
            apkg_channel_free(kept);
        } else if (have && code != APKG_CANCELLED && code != APKG_NOMEM) {
            apkg_error_free(detail);
            channels[k] = kept;
            kept_only[k] = 1;
            code = APKG_OK;
        } else {
            apkg_channel_free(kept);
            if (e && unreachable(code))
                ak_fail(e, code,
                        "a listed source cannot be read and has no kept "
                        "index; refresh it or disable it",
                        rows[k].name);
            else if (e && detail) {
                *e = detail;
                detail = NULL;
            } else
                ak_fail(e, code, "a listed source cannot be read",
                        rows[k].name);
            apkg_error_free(detail);
        }
        if (!code) {
            apkg_bytes object, signature;
            if (!apkg_channel_observation(channels[k], &object, &signature))
                bytes += object.size + signature.size;
            /* All indexes are held at once: bounded by working memory. */
            if (bytes > c->memory_max / 2)
                code = ak_fail(e, APKG_LIMIT,
                               "the enabled sources' indexes together exceed "
                               "the working memory; disable some sources",
                               rows[k].name);
        }
    }
    if (!code)
        code = ak_channels_install_listed(c, s, channels, rows, kept_only,
                                          enabled, name, recommendations,
                                          confirm, user, observer, out, e);
    for (size_t k = 0; channels && k < enabled; k++)
        apkg_channel_free(channels[k]);
    free(channels);
    free(kept_only);
    ak_sources_local_free(&local);
    apkg_snapshot_free(s);
    apkg_close(c);
    free(rows);
    return code;
}
apkg_status apkg_client_source_install(const char *root, const char *name,
                                       int recommendations,
                                       apkg_confirm_fn confirm, void *user,
                                       const apkg_observer *observer,
                                       apkg_result **out, apkg_error **e) {
    return ak_client_source_install(root, name, recommendations, 0, NULL,
                                    confirm, user, observer, out, e);
}
