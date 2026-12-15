/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Tomasz Staniak <https://tomaszstaniak.com>
 * The catalogue's presentation layer (pm_present.h). */
#include "pm_present.h"
#include "../libpkg/json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { const char *j; const js_tok *t; int n; } doc;

static int member(const doc *d, int obj, const char *key)
{
    return obj >= 0 && d->t[obj].type == JS_OBJ ? js_member(d->j, d->t, d->n, obj, key) : -1;
}

/* The reader leaves escapes as they are written. The few a catalogue text
   uses are undone; any other character that is not ASCII becomes '?'. */
static void unescape(char *s)
{
    char *w = s;
    while (*s) {
        if (s[0] == '\\' && s[1]) {
            char c = s[1];
            if (c == 'u' && s[2] && s[3] && s[4] && s[5]) {
                char hex[5];
                unsigned long v;
                memcpy(hex, s + 2, 4); hex[4] = 0;
                v = strtoul(hex, NULL, 16);
                *w++ = v >= 32 && v < 127 ? (char)v : '?';
                s += 6;
                continue;
            }
            *w++ = c == 'n' || c == 't' || c == 'r' ? ' ' : c;
            s += 2;
            continue;
        }
        *w++ = *s++;
    }
    *w = 0;
}

/* A string member as one line of printable ASCII: these texts are shown in
   views that read escape codes, and the window's font is Latin-1. */
static void text(const doc *d, int obj, const char *key, char *out, size_t n)
{
    int k = member(d, obj, key);
    size_t i;
    out[0] = 0;
    if (k < 0 || (d->t[k].type != JS_STR && d->t[k].type != JS_PRIM)) return;
    if (js_str(d->j, d->t, k, out, n) != 0) { out[0] = 0; return; }
    if (d->t[k].type == JS_PRIM && (!strcmp(out, "null") || !strcmp(out, "true") || !strcmp(out, "false"))) out[0] = 0;
    unescape(out);
    for (i = 0; out[i]; i++)
        if ((unsigned char)out[i] < 32 || (unsigned char)out[i] > 126) out[i] = ' ';
}

static int day_ok(const char *s)
{
    int i;
    if (strlen(s) != 10 || s[4] != '-' || s[7] != '-') return 0;
    for (i = 0; i < 10; i++) if (i != 4 && i != 7 && (s[i] < '0' || s[i] > '9')) return 0;
    return 1;
}

static void day(const doc *d, int obj, const char *key, char out[11])
{
    char v[16];
    text(d, obj, key, v, sizeof v);
    if (day_ok(v)) memcpy(out, v, 11); else out[0] = 0;
}

int pm_present_url_ok(const char *url)
{
    size_t i;
    if (!url || strncmp(url, "https://", 8) || strlen(url) < 10) return 0;
    for (i = 0; url[i]; i++)
        if ((unsigned char)url[i] <= 32 || (unsigned char)url[i] > 126 || url[i] == '"' || url[i] == '\\') return 0;
    return 1;
}

/* A file the catalogue names: complete (address, SHA-256, size) and within
   `max` bytes, or it is not there. */
static int file(const doc *d, int obj, const char *key, long max, pm_pfile *f)
{
    int o = member(d, obj, key), i;
    memset(f, 0, sizeof *f);
    if (o < 0 || d->t[o].type != JS_OBJ) return -1;
    text(d, o, "url", f->url, sizeof f->url);
    text(d, o, "sha256", f->sha, sizeof f->sha);
    f->size = js_long(d->j, d->t, member(d, o, "size"), -1);
    for (i = 0; f->sha[i]; i++)
        if (!((f->sha[i] >= '0' && f->sha[i] <= '9') || (f->sha[i] >= 'a' && f->sha[i] <= 'f'))) break;
    if (!pm_present_url_ok(f->url) || i != 64 || f->sha[64] || f->size <= 0 || f->size > max) {
        memset(f, 0, sizeof *f);
        return -1;
    }
    return 0;
}

/* An array of strings as one text, `sep` between them. */
static void strings(const doc *d, int obj, const char *key, const char *sep, char *out, size_t n)
{
    int a = member(d, obj, key), i, e;
    size_t k = 0;
    out[0] = 0;
    if (a < 0) return;
    if (d->t[a].type == JS_STR) { text(d, obj, key, out, n); return; }
    if (d->t[a].type != JS_ARR) return;
    for (i = 0; (e = js_elem(d->t, d->n, a, i)) >= 0 && k + 1 < n; i++) {
        char one[400];
        size_t j;
        if (d->t[e].type != JS_STR || js_str(d->j, d->t, e, one, sizeof one) != 0) continue;
        for (j = 0; one[j]; j++) if ((unsigned char)one[j] < 32 || (unsigned char)one[j] > 126) one[j] = ' ';
        k += (size_t)snprintf(out + k, n - k, "%s%s", k ? sep : "", one);
        if (k >= n) { k = n - 1; out[k] = 0; }
    }
}

static void tested(const doc *d, int obj, char *out, size_t n)
{
    int a = member(d, obj, "runtime_tests"), e;
    char system[64], machine[64], when[16], result[24];
    out[0] = 0;
    if (a < 0 || d->t[a].type != JS_ARR || (e = js_elem(d->t, d->n, a, 0)) < 0) return;
    text(d, e, "system", system, sizeof system);
    text(d, e, "machine", machine, sizeof machine);
    text(d, e, "date", when, sizeof when);
    text(d, e, "result", result, sizeof result);
    if (!result[0]) return;
    snprintf(out, n, "%s%s%s%s%s%s%s", result, system[0] ? " on " : "", system,
             machine[0] ? " (" : "", machine, machine[0] ? ")" : "", "");
    if (when[0]) { size_t k = strlen(out); snprintf(out + k, n - k, ", %s", when); }
}

static void one(const doc *d, int e, pm_prec *r)
{
    int media, gallery, i, g;
    char status[32], when[16];
    text(d, e, "id", r->id, sizeof r->id);
    text(d, e, "version", r->version, sizeof r->version);
    text(d, e, "arch", r->arch, sizeof r->arch);
    text(d, e, "abi", r->abi, sizeof r->abi);
    text(d, e, "summary", r->summary, sizeof r->summary);
    text(d, e, "category", r->category, sizeof r->category);
    text(d, e, "license", r->license, sizeof r->license);
    text(d, e, "source", r->project, sizeof r->project);
    if (!pm_present_url_ok(r->project) && strncmp(r->project, "http://", 7)) r->project[0] = 0;
    r->size = js_long(d->j, d->t, member(d, e, "size"), -1);
    day(d, e, "first_added", r->first_added);
    day(d, e, "app_first_added", r->app_first_added);
    day(d, e, "updated", r->updated);
    text(d, member(d, e, "review"), "status", status, sizeof status);
    text(d, member(d, e, "review"), "date", when, sizeof when);
    if (status[0]) snprintf(r->review, sizeof r->review, "%s%s%s", status, when[0] ? " on " : "", when);
    tested(d, e, r->tested, sizeof r->tested);
    strings(d, e, "post_install_notes", "\n", r->notes, sizeof r->notes);
    strings(d, e, "runs_on", ", ", r->runs_on, sizeof r->runs_on);
    strings(d, e, "does_not_run_on", ", ", r->not_on, sizeof r->not_on);
    media = member(d, e, "media");
    file(d, media, "icon", PM_MEDIA_MAXBYTES, &r->icon);
    file(d, media, "icon_small", PM_MEDIA_MAXBYTES, &r->icon_small);
    gallery = member(d, media, "gallery");
    for (i = 0; gallery >= 0 && d->t[gallery].type == JS_ARR && r->nshots < PM_SHOTS
                && (g = js_elem(d->t, d->n, gallery, i)) >= 0; i++) {
        pm_pshot *s = &r->shots[r->nshots];
        char type[24];
        text(d, g, "type", type, sizeof type);
        /* Later types are promised by the catalogue's format: skipped. */
        if (strcmp(type, "screenshot") || file(d, g, "view", PM_MEDIA_MAXBYTES, &s->view) != 0) continue;
        file(d, g, "thumb", PM_MEDIA_MAXBYTES, &s->thumb);
        text(d, g, "caption", s->caption, sizeof s->caption);
        r->nshots++;
    }
}

int pm_present_parse(const char *json, size_t len, const char *arch, const char *abi, pm_present *out)
{
    js_tok *t = NULL;
    doc d;
    int n, arr, i, e, count = 0;
    memset(out, 0, sizeof *out);
    if (!json || !len) return -1;
    n = js_parse_alloc(json, len, &t, PKG_JSON_MAXTOK);
    if (n <= 0 || t[0].type != JS_OBJ) { free(t); return -1; }
    d.j = json; d.t = t; d.n = n;
    arr = member(&d, 0, "packages");
    if (arr < 0 || t[arr].type != JS_ARR) { free(t); return -1; }
    for (i = 0; (e = js_elem(t, n, arr, i)) >= 0; i++) {
        char a[16], b[8];
        text(&d, e, "arch", a, sizeof a);
        text(&d, e, "abi", b, sizeof b);
        if (!strcmp(a, arch) && !strcmp(b, abi)) count++;
    }
    if (count && !(out->v = calloc((size_t)count, sizeof *out->v))) { free(t); return -1; }
    for (i = 0; (e = js_elem(t, n, arr, i)) >= 0 && out->n < count; i++) {
        char a[16], b[8];
        text(&d, e, "arch", a, sizeof a);
        text(&d, e, "abi", b, sizeof b);
        if (strcmp(a, arch) || strcmp(b, abi)) continue;
        one(&d, e, &out->v[out->n]);
        if (out->v[out->n].id[0]) out->n++;
    }
    file(&d, 0, "media_bundle", PM_BUNDLE_MAXBYTES, &out->bundle);
    free(t);
    return 0;
}

void pm_present_free(pm_present *p)
{
    free(p->v);
    memset(p, 0, sizeof *p);
}

const pm_prec *pm_present_find(const pm_present *p, const char *id, const char *version, int *exact)
{
    const pm_prec *any = NULL;
    int i;
    if (exact) *exact = 0;
    for (i = 0; p && id && i < p->n; i++) {
        if (strcmp(p->v[i].id, id)) continue;
        if (version && !strcmp(p->v[i].version, version)) { if (exact) *exact = 1; return &p->v[i]; }
        if (!any) any = &p->v[i];
    }
    return any;
}

int pm_present_news(const pm_prec *r, char out[11])
{
    out[0] = 0;
    if (!r) return 0;
    if (r->app_first_added[0] && (!r->updated[0] || strcmp(r->app_first_added, r->updated) >= 0)) {
        memcpy(out, r->app_first_added, 11);
        return 1;
    }
    if (r->updated[0]) { memcpy(out, r->updated, 11); return 2; }
    return 0;
}

int pm_present_recent(const char *const *days, int n, int limit, int *order)
{
    int i, k = 0;
    for (i = 0; i < n; i++) {
        int j;
        if (!days[i] || !days[i][0]) continue;
        /* Insertion by day, newest first; equal days keep the rows' order. */
        for (j = k; j > 0 && strcmp(days[order[j - 1]], days[i]) < 0; j--) order[j] = order[j - 1];
        order[j] = i;
        k++;
    }
    return k < limit ? k : limit;
}

void pm_present_gallery_sig(const pm_prec *r, char *out, size_t n)
{
    size_t k = 0;
    int i;
    out[0] = 0;
    for (i = 0; r && i < r->nshots && k + 132 < n; i++)
        k += (size_t)snprintf(out + k, n - k, "%s %s\n", r->shots[i].view.sha,
                              r->shots[i].thumb.sha[0] ? r->shots[i].thumb.sha : "-");
}

int pm_png_ok(const unsigned char *h, size_t n, long size, int max_w, int max_h)
{
    static const unsigned char sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    long w, hh;
    if (size <= 0 || size > PM_MEDIA_MAXBYTES || n < 26 || memcmp(h, sig, 8) || memcmp(h + 12, "IHDR", 4)) return 0;
    w = (long)((unsigned long)h[16] << 24 | (unsigned long)h[17] << 16 | (unsigned long)h[18] << 8 | h[19]);
    hh = (long)((unsigned long)h[20] << 24 | (unsigned long)h[21] << 16 | (unsigned long)h[22] << 8 | h[23]);
    /* Truecolour (PNG colour types 2 and 6), as arospkg 0.8 drew them. */
    return (h[25] == 2 || h[25] == 6) && w > 0 && hh > 0 && w <= max_w && hh <= max_h;
}

const char *pm_present_arch(void)
{
#if defined(__aarch64__)
    return "aarch64";
#elif defined(__x86_64__)
    return "x86_64";
#elif defined(__arm__)
    return "arm";
#else
    return "i386";
#endif
}

const char *pm_present_abi(void)
{
#ifdef PKG_ABI
    return PKG_ABI;
#else
    return "v1";
#endif
}
