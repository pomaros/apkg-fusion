/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Tomasz Staniak <https://tomaszstaniak.com>
 * Software Sources and the catalogue built from them (pm_sources.h). */
#include "pm_sources.h"
#include "../libpkg/json.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define TWO_WEEKS (14LL * 24 * 3600)

/* Column `col` (0-based) of a tab-separated line of length `len`. */
static int column(const char *line, size_t len, int col, char *out, size_t n)
{
    const char *p = line, *end = line + len;
    while (col > 0) {
        const char *t = memchr(p, '\t', (size_t)(end - p));
        if (!t) { if (n) out[0] = 0; return -1; }
        p = t + 1; col--;
    }
    {
        const char *t = memchr(p, '\t', (size_t)(end - p));
        size_t k = (size_t)((t ? t : end) - p);
        if (k >= n) k = n - 1;
        memcpy(out, p, k);
        out[k] = 0;
    }
    return 0;
}

static int dash_empty(char *s)
{
    if (!strcmp(s, "-")) s[0] = 0;
    return 0;
}

int pm_sources_parse(const char *text, pm_sources *out)
{
    const char *p = text ? text : "";
    memset(out, 0, sizeof *out);
    while (*p) {
        size_t len = strcspn(p, "\n");
        if (len && out->n < PM_SOURCES_MAX) {
            pm_source *s = &out->v[out->n];
            char order[16], state[16] = "", index[16] = "";
            memset(s, 0, sizeof *s);
            if (column(p, len, 0, order, sizeof order) || column(p, len, 1, s->name, sizeof s->name) ||
                column(p, len, 2, s->channel, sizeof s->channel) ||
                column(p, len, 3, s->endpoint, sizeof s->endpoint) || !s->name[0])
                return -1;
            s->order = atoi(order);
            s->enabled = 1;
            if (!column(p, len, 4, state, sizeof state)) s->enabled = strcmp(state, "disabled") != 0;
            if (!column(p, len, 5, index, sizeof index)) s->has_index = !strcmp(index, "kept");
            column(p, len, 6, s->fetched, sizeof s->fetched); dash_empty(s->fetched);
            column(p, len, 7, s->published, sizeof s->published); dash_empty(s->published);
            column(p, len, 8, s->sequence, sizeof s->sequence); dash_empty(s->sequence);
            out->n++;
        }
        p += len;
        if (*p) p++;
    }
    return 0;
}

const pm_source *pm_sources_find(const pm_sources *s, const char *name)
{
    int i;
    for (i = 0; s && name && i < s->n; i++)
        if (!strcmp(s->v[i].name, name)) return &s->v[i];
    return NULL;
}

/* Days since 1970-01-01 of a civil date (proleptic Gregorian). */
static long long days_from_civil(long long y, unsigned m, unsigned d)
{
    long long era;
    unsigned yoe, doy, doe;
    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = (unsigned)(y - era * 400);
    doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long long)doe - 719468;
}

long long pm_utc_seconds(const char *s)
{
    int y, mo, d, h, mi, se;
    char z = 0;
    if (!s || strlen(s) != 20) return -1;
    if (sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d%c", &y, &mo, &d, &h, &mi, &se, &z) != 7 || z != 'Z') return -1;
    if (mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || se > 60 || y < 1970) return -1;
    return days_from_civil(y, (unsigned)mo, (unsigned)d) * 86400 + h * 3600 + mi * 60 + se;
}

static void age_words(long long secs, char *out, size_t n)
{
    long long v;
    const char *unit;
    if (secs < 60) { snprintf(out, n, "just now"); return; }
    if (secs < 3600) { v = secs / 60; unit = "minute"; }
    else if (secs < 86400) { v = secs / 3600; unit = "hour"; }
    else { v = secs / 86400; unit = "day"; }
    snprintf(out, n, "%lld %s%s ago", v, unit, v == 1 ? "" : "s");
}

void pm_source_freshness(const pm_source *s, long long now, char *out, size_t n)
{
    long long at = pm_utc_seconds(s->fetched);
    char age[48];
    const char *off = s->enabled ? "" : "disabled; ";
    if (!s->has_index && at < 0) { snprintf(out, n, "%snot fetched yet", off); return; }
    if (at < 0) { snprintf(out, n, "%sindex kept, time unknown", off); return; }
    if (now < at) { snprintf(out, n, "%sfetched %s UTC", off, s->fetched); return; }
    age_words(now - at, age, sizeof age);
    snprintf(out, n, "%sfetched %s%s", off, age, now - at > TWO_WEEKS ? " (old)" : "");
}

int pm_sources_stale(const pm_sources *s, long long now)
{
    int i;
    for (i = 0; i < s->n; i++) {
        long long at;
        if (!s->v[i].enabled) continue;
        at = pm_utc_seconds(s->v[i].fetched);
        if (!s->v[i].has_index || at < 0 || now - at > TWO_WEEKS) return 1;
    }
    return 0;
}

int pm_source_check_add(const pm_sources *existing, const char *name, const char *endpoint,
                        const char *channel, char *channel_out, char *why, size_t whyn)
{
    size_t i, len;
    char id[33];
    if (!name || !name[0]) { snprintf(why, whyn, "Give the source a name."); return -1; }
    len = strlen(name);
    if (len > 63 || !isalnum((unsigned char)name[0])) {
        snprintf(why, whyn, "The name must start with a letter or digit and have at most 63 characters.");
        return -1;
    }
    for (i = 0; i < len; i++)
        if (!isalnum((unsigned char)name[i]) && !strchr("._-", name[i])) {
            snprintf(why, whyn, "The name may only have letters, digits and the characters . _ -");
            return -1;
        }
    if (pm_sources_find(existing, name)) { snprintf(why, whyn, "A source named %s is already listed.", name); return -1; }
    if (!endpoint || !endpoint[0]) { snprintf(why, whyn, "Give the address of the source."); return -1; }
    len = strlen(endpoint);
    if (len >= PM_SOURCE_URL) { snprintf(why, whyn, "The address is too long."); return -1; }
    for (i = 0; i < len; i++)
        if (endpoint[i] < 0x20 || endpoint[i] > 0x7e || endpoint[i] == '"' || endpoint[i] == '\\') {
            snprintf(why, whyn, "The address may only have printable ASCII characters, without \" and \\.");
            return -1;
        }
    if (strncmp(endpoint, "http://", 7) && strncmp(endpoint, "https://", 8) && !strchr(endpoint, ':')) {
        snprintf(why, whyn, "The address must start with http:// or https://, or name a drawer (VOLUME:path).");
        return -1;
    }
    if (!channel || strlen(channel) != 32) {
        snprintf(why, whyn, "The channel id has 32 hexadecimal digits; it is published with the source.");
        return -1;
    }
    for (i = 0; i < 32; i++) {
        char c = (char)tolower((unsigned char)channel[i]);
        if (!isdigit((unsigned char)c) && !(c >= 'a' && c <= 'f')) {
            snprintf(why, whyn, "The channel id may only have the digits 0-9 and a-f.");
            return -1;
        }
        id[i] = c;
    }
    id[32] = 0;
    memcpy(channel_out, id, sizeof id);
    if (why && whyn) why[0] = 0;
    return 0;
}

int pm_system_parse(const char *text, pm_system_source *out)
{
    size_t len;
    memset(out, 0, sizeof *out);
    if (!text) return -1;
    len = strcspn(text, "\n");
    if (!len) return -1;
    if (column(text, len, 0, out->name, sizeof out->name) || column(text, len, 1, out->endpoint, sizeof out->endpoint) ||
        column(text, len, 2, out->channel, sizeof out->channel)) { memset(out, 0, sizeof *out); return -1; }
    column(text, len, 3, out->package, sizeof out->package);
    dash_empty(out->name);
    dash_empty(out->package);
    out->set = 1;
    return 0;
}

int pm_system_index(const pm_sources *s, const pm_system_source *sys)
{
    int i;
    if (!sys || !sys->set) return -1;
    for (i = 0; i < s->n; i++)
        if (!strcmp(s->v[i].endpoint, sys->endpoint) && !strcmp(s->v[i].channel, sys->channel)
            && (!sys->name[0] || !strcmp(s->v[i].name, sys->name)))
            return i;
    return -1;
}

/* ------------------------------------------------------------- catalogue */

pm_action pm_action_for(const char *state, int installed)
{
    if (!strcmp(state, "system")) return installed ? PM_ACT_INSTALLED : PM_ACT_NONE;
    if (!strcmp(state, "install")) return installed ? PM_ACT_INSTALLED : PM_ACT_INSTALL;
    if (!strcmp(state, "upgrade")) return PM_ACT_UPDATE;
    if (!strcmp(state, "current") || !strcmp(state, "older")) return PM_ACT_INSTALLED;
    return installed ? PM_ACT_INSTALLED : PM_ACT_NONE;
}

const char *pm_action_label(pm_action a)
{
    return a == PM_ACT_INSTALL ? "Install" : a == PM_ACT_UPDATE ? "Update" : a == PM_ACT_INSTALLED ? "Installed"
         : a == PM_ACT_RESTART ? "Needs restart" : "";
}

const char *pm_state_text(const char *state)
{
    if (!strcmp(state, "install")) return "Not installed; it can be installed from this source.";
    if (!strcmp(state, "upgrade")) return "A newer version can be installed from this source.";
    if (!strcmp(state, "current")) return "The installed version is the newest the sources offer.";
    if (!strcmp(state, "older")) return "The installed version is newer than what the sources offer.";
    if (!strcmp(state, "other-authority"))
        return "The sources offer it from another publisher than the installed one; it is not replaced.";
    if (!strcmp(state, "conflict"))
        return "The sources disagree about it (two publishers, or versions that cannot be compared); nothing is chosen.";
    if (!strcmp(state, "system"))
        return "A system package: it is never changed while AROS runs from it. Its updates are applied at a "
               "restart, from the update boot environment (Settings > Preferences > System Updates).";
    if (!strcmp(state, "unavailable")) return "No source offers a build for this system.";
    return "";
}

static int nocase_has(const char *hay, const char *needle)
{
    size_t n = strlen(needle), i;
    if (!n) return 1;
    for (; *hay; hay++) {
        for (i = 0; i < n && hay[i]; i++)
            if (tolower((unsigned char)hay[i]) != tolower((unsigned char)needle[i])) break;
        if (i == n) return 1;
    }
    return 0;
}

int pm_app_matches(const pm_app *a, const char *term)
{
    if (!term || !term[0]) return 1;
    return nocase_has(a->name, term) || nocase_has(a->summary, term);
}

static int find_name(const pm_apps *a, const char *name)
{
    int i;
    for (i = 0; i < a->n; i++) if (!strcmp(a->v[i].name, name)) return i;
    return -1;
}

static int by_name(const void *x, const void *y)
{
    const pm_app *a = x, *b = y;
    int c = strcasecmp(a->name, b->name);
    return c ? c : strcmp(a->name, b->name);
}

static void jcopy(const char *j, const js_tok *t, int n, int obj, const char *key, char *out, size_t sz)
{
    int k = obj >= 0 ? js_member(j, t, n, obj, key) : -1;
    out[0] = 0;
    if (k >= 0 && t[k].type == JS_STR) js_str(j, t, k, out, sz);
    else if (k >= 0 && t[k].type == JS_PRIM && j[t[k].start] != 'n') js_str(j, t, k, out, sz);
}

int pm_apps_build(const char *json, const char *installed, pm_apps *out)
{
    js_tok *t = NULL;
    int nt = 0, results = -1, i, cap;
    const char *p;
    memset(out, 0, sizeof *out);
    if (json && json[0]) {
        nt = js_parse_alloc(json, strlen(json), &t, PKG_JSON_MAXTOK);
        if (nt <= 0 || t[0].type != JS_OBJ) { free(t); return -1; }
        results = js_member(json, t, nt, 0, "results");
        if (results >= 0 && t[results].type != JS_ARR) { free(t); return -1; }
    }
    cap = (results >= 0 ? t[results].size : 0) + 16;
    for (p = installed ? installed : ""; *p; p++) if (*p == '\n') cap++;
    out->v = calloc((size_t)cap, sizeof *out->v);
    if (!out->v) { free(t); return -1; }
    for (i = 0; results >= 0 && i < t[results].size; i++) {
        int e = js_elem(t, nt, results, i), also, k;
        pm_app *a;
        char rev[32];
        if (e < 0 || t[e].type != JS_OBJ) continue;
        a = &out->v[out->n];
        jcopy(json, t, nt, e, "name", a->name, sizeof a->name);
        if (!a->name[0] || find_name(out, a->name) >= 0) continue;
        jcopy(json, t, nt, e, "version", a->version, sizeof a->version);
        jcopy(json, t, nt, e, "revision", rev, sizeof rev);
        a->revision = strtoull(rev, NULL, 10);
        jcopy(json, t, nt, e, "source", a->source, sizeof a->source);
        jcopy(json, t, nt, e, "authority", a->authority, sizeof a->authority);
        jcopy(json, t, nt, e, "state", a->state, sizeof a->state);
        jcopy(json, t, nt, e, "summary", a->summary, sizeof a->summary);
        jcopy(json, t, nt, e, "category", a->category, sizeof a->category);
        also = js_member(json, t, nt, e, "also");
        for (k = 0; also >= 0 && t[also].type == JS_ARR && k < t[also].size; k++) {
            int o = js_elem(t, nt, also, k);
            char s[PM_SOURCE_NAME], v[96];
            size_t used = strlen(a->also);
            jcopy(json, t, nt, o, "source", s, sizeof s);
            jcopy(json, t, nt, o, "version", v, sizeof v);
            if (s[0] && used + strlen(s) + strlen(v) + 3 < sizeof a->also)
                snprintf(a->also + used, sizeof a->also - used, "%s%s=%s", used ? "," : "", s, v);
        }
        a->installed = !strcmp(a->state, "upgrade") || !strcmp(a->state, "current") || !strcmp(a->state, "older")
                       || !strcmp(a->state, "other-authority");
        out->n++;
    }
    free(t);
    for (p = installed ? installed : ""; *p;) {
        size_t len = strcspn(p, "\n");
        char name[256], version[96] = "", summary[200] = "", category[64] = "";
        if (len && !column(p, len, 0, name, sizeof name) && name[0]) {
            int at = find_name(out, name);
            pm_app *a;
            column(p, len, 1, version, sizeof version);
            column(p, len, 2, summary, sizeof summary);
            column(p, len, 3, category, sizeof category);
            if (at < 0 && out->n < cap) {
                a = &out->v[out->n++];
                snprintf(a->name, sizeof a->name, "%s", name);
                snprintf(a->version, sizeof a->version, "%s", version);
                snprintf(a->state, sizeof a->state, "current");
                snprintf(a->summary, sizeof a->summary, "%s", summary);
            } else if (at < 0) {
                p += len; if (*p) p++;
                continue;
            } else a = &out->v[at];
            a->installed = 1;
            snprintf(a->installed_version, sizeof a->installed_version, "%s", version);
            if (!a->summary[0]) snprintf(a->summary, sizeof a->summary, "%s", summary);
            if (!a->category[0]) snprintf(a->category, sizeof a->category, "%s", category);
        }
        p += len;
        if (*p) p++;
    }
    for (i = 0; i < out->n; i++) {
        pm_app *a = &out->v[i];
        a->action = a->source[0] || a->installed ? pm_action_for(a->state, a->installed) : PM_ACT_NONE;
        /* A system package the sources offer in another version than the
           installed one: an update that waits for a restart. */
        if (!strcmp(a->state, "system") && a->installed && a->installed_version[0] && a->version[0]
            && strcmp(a->version, a->installed_version))
            a->action = PM_ACT_RESTART;
        if (a->action == PM_ACT_UPDATE) out->updates++;
        if (a->action == PM_ACT_RESTART) out->restarts++;
    }
    qsort(out->v, (size_t)out->n, sizeof *out->v, by_name);
    return 0;
}

void pm_apps_free(pm_apps *a)
{
    free(a->v);
    memset(a, 0, sizeof *a);
}

/* ---------------------------------------------------------------- details */

int pm_details_parse(const char *json, pm_details *out)
{
    js_tok *t = NULL;
    int nt, offers, i, e;
    memset(out, 0, sizeof *out);
    if (!json || !json[0]) return -1;
    nt = js_parse_alloc(json, strlen(json), &t, PKG_JSON_MAXTOK);
    if (nt <= 0 || t[0].type != JS_OBJ || (offers = js_member(json, t, nt, 0, "offers")) < 0 || t[offers].type != JS_ARR) {
        free(t);
        return -1;
    }
    jcopy(json, t, nt, 0, "name", out->name, sizeof out->name);
    jcopy(json, t, nt, 0, "state", out->state, sizeof out->state);
    for (i = 0; out->n < PM_DETAILS_MAX && (e = js_elem(t, nt, offers, i)) >= 0; i++) {
        pm_offer *o = &out->v[out->n];
        char num[32], flag[8];
        if (t[e].type != JS_OBJ) continue;
        jcopy(json, t, nt, e, "source", o->source, sizeof o->source);
        jcopy(json, t, nt, e, "version", o->version, sizeof o->version);
        jcopy(json, t, nt, e, "authority", o->authority, sizeof o->authority);
        jcopy(json, t, nt, e, "target", o->target, sizeof o->target);
        jcopy(json, t, nt, e, "signature", o->signature, sizeof o->signature);
        jcopy(json, t, nt, e, "trust", o->trust, sizeof o->trust);
        jcopy(json, t, nt, e, "license", o->license, sizeof o->license);
        jcopy(json, t, nt, e, "repository", o->repository, sizeof o->repository);
        jcopy(json, t, nt, e, "summary", o->summary, sizeof o->summary);
        jcopy(json, t, nt, e, "category", o->category, sizeof o->category);
        jcopy(json, t, nt, e, "first_added", o->first_added, sizeof o->first_added);
        jcopy(json, t, nt, e, "app_first_added", o->app_first_added, sizeof o->app_first_added);
        jcopy(json, t, nt, e, "revision", num, sizeof num); o->revision = strtoull(num, NULL, 10);
        jcopy(json, t, nt, e, "archive_bytes", num, sizeof num); o->archive_bytes = strtoull(num, NULL, 10);
        jcopy(json, t, nt, e, "chosen", flag, sizeof flag); o->chosen = !strcmp(flag, "true");
        jcopy(json, t, nt, e, "system", flag, sizeof flag); o->system = !strcmp(flag, "true");
        jcopy(json, t, nt, e, "target_matches", flag, sizeof flag); o->target_matches = !strcmp(flag, "true");
        out->n++;
    }
    free(t);
    return 0;
}

const pm_offer *pm_details_chosen(const pm_details *d)
{
    int i;
    for (i = 0; d && i < d->n; i++) if (d->v[i].chosen) return &d->v[i];
    return NULL;
}
