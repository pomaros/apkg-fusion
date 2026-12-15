/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Tomasz Staniak <https://tomaszstaniak.com>
 * Adapted from the media drawer of arospkg 0.8 (libpkg/media.c).
 * The kept presentation layer (pm_media.h). */
#include "pm_media.h"
#include "job.h"
#include "apkg_client.h"
#include "../libpkg/util.h"
#include "../libpkg/zip.h"
#include <proto/exec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SIG_MAX (PM_SHOTS * 2 * 65 + 1)

/* A path that does not fit is empty: nothing is read or written there. */
void pm_media_dir(const char *root, const char *id, char *out, size_t n)
{
    if (snprintf(out, n, "%s.pkgmanager%s%s", root, id ? "/" : "", id ? id : "") >= (int)n) out[0] = 0;
}

static void cache_file(const char *root, const char *leaf, char *out, size_t n)
{
    if (snprintf(out, n, "%s.pkgmanager/%s", root, leaf) >= (int)n) out[0] = 0;
}

static void media_file(const char *root, const char *id, const char *leaf, char *out, size_t n)
{
    if (snprintf(out, n, "%s.pkgmanager/media/%s/%s", root, id, leaf) >= (int)n) out[0] = 0;
}

static int png_file(const char *path, int max_w, int max_h)
{
    unsigned char head[26];
    size_t got = 0;
    long size = path && path[0] ? u_size(path) : -1;
    FILE *f = size > 0 ? fopen(path, "rb") : NULL;
    if (!f) return 0;
    got = fread(head, 1, sizeof head, f);
    fclose(f);
    return pm_png_ok(head, got, size, max_w, max_h);
}

int pm_media_load(const char *root, pm_present *out)
{
    char path[PKG_MAXPATH];
    size_t len = 0;
    char *json;
    int rc;
    memset(out, 0, sizeof *out);
    cache_file(root, "index-v3.json", path, sizeof path);
    if (u_size(path) <= 0 || u_size(path) > PM_INDEX_MAXBYTES) return -1;
    if (!(json = u_read_all(path, &len))) return -1;
    rc = pm_present_parse(json, len, pm_present_arch(), pm_present_abi(), out);
    free(json);
    return rc;
}

long long pm_media_age(const char *root, long long now)
{
    char path[PKG_MAXPATH], *text;
    long long at;
    cache_file(root, "fetched", path, sizeof path);
    if (u_size(path) <= 0 || u_size(path) > 32 || !(text = u_read_all(path, NULL))) return -1;
    at = strtoll(text, NULL, 10);
    free(text);
    return at > 0 && now >= at ? now - at : -1;
}

int pm_media_icon_small(const char *root, const char *id, char *out, size_t n)
{
    media_file(root, id, "icon-small.png", out, n);
    if (png_file(out, PM_ICON_SMALL_W, PM_ICON_SMALL_H)) return 1;
    out[0] = 0;
    return 0;
}

static void read_captions(const char *root, const char *id, char captions[PM_SHOTS][124])
{
    char path[PKG_MAXPATH], *text, *p;
    int line = 0;
    media_file(root, id, "captions.txt", path, sizeof path);
    if (u_size(path) <= 0 || u_size(path) > 4096 || !(text = u_read_all(path, NULL))) return;
    for (p = text; *p && line < PM_SHOTS; line++) {
        size_t n = strcspn(p, "\r\n"), k, c = n < 123 ? n : 123;
        for (k = 0; k < c; k++)
            captions[line][k] = (unsigned char)p[k] < 32 || (unsigned char)p[k] > 126 ? ' ' : p[k];
        captions[line][c] = 0;
        p += n;
        if (*p == '\r') p++;
        if (*p == '\n') p++;
    }
    free(text);
}

void pm_media_get(const char *root, const char *id, const pm_prec *r, pm_media_files *m)
{
    char path[PKG_MAXPATH], all[PM_SHOTS][124];
    int i;
    memset(m, 0, sizeof *m);
    memset(all, 0, sizeof all);
    if (!id || !id[0]) return;
    media_file(root, id, "icon.png", path, sizeof path);
    if (png_file(path, PM_ICON_W, PM_ICON_H)) snprintf(m->icon, sizeof m->icon, "%s", path);
    /* Captions by file number; the pictures that can be shown are kept in
       order, so a missing 2.png does not move the caption of 3. */
    read_captions(root, id, all);
    for (i = 0; i < PM_SHOTS; i++) {
        char leaf[16];
        snprintf(leaf, sizeof leaf, "%d.png", i + 1);
        media_file(root, id, leaf, path, sizeof path);
        if (!png_file(path, 640, 400)) continue;
        snprintf(m->shot[m->nshots], sizeof m->shot[0], "%s", path);
        memcpy(m->caption[m->nshots], all[i], sizeof m->caption[0]);
        m->nshots++;
    }
    if (r && r->nshots) {
        char want[SIG_MAX], *have = NULL;
        pm_present_gallery_sig(r, want, sizeof want);
        media_file(root, id, "gallery.sha256", path, sizeof path);
        if (u_size(path) > 0 && u_size(path) < (long)sizeof want) have = u_read_all(path, NULL);
        m->due = !have || strcmp(have, want) != 0;
        free(have);
    }
}

/* ------------------------------------------------------------ the worker */

static pkg_status fail(pkg_err *e, const char *summary, const char *subject)
{
    memset(e, 0, sizeof *e);
    e->status = PKG_E_IO;
    if (snprintf(e->summary, sizeof e->summary, "%s", summary) >= (int)sizeof e->summary) e->summary[sizeof e->summary - 1] = 0;
    if (snprintf(e->subject, sizeof e->subject, "%s", subject ? subject : "") >= (int)sizeof e->subject)
        e->subject[sizeof e->subject - 1] = 0;
    return PKG_E_IO;
}

static pkg_status fetch(const char *url, const char *out, const char *sha, long max, pkg_err *e)
{
    apkg_error *x = NULL;
    apkg_status code = apkg_client_fetch(url, out, sha, (uint64_t)max, NULL, NULL, &x);
    if (code) {
        const apkg_error_view *v = x ? apkg_error_get(x) : NULL;
        char why[150];
        if (snprintf(why, sizeof why, "%.*s", v ? (int)v->message.size : 0, v && v->message.data ? v->message.data : "") >= (int)sizeof why)
            why[sizeof why - 1] = 0;
        fail(e, why[0] ? why : "the download failed", url);
        e->status = code == APKG_CANCELLED ? PKG_E_CANCELLED : PKG_E_IO;
    }
    apkg_error_free(x);
    return code ? e->status : PKG_OK;
}

static int dirs(const char *root, const char *id)
{
    char path[PKG_MAXPATH];
    pm_media_dir(root, NULL, path, sizeof path);
    if (u_mkdir(path)) return -1;
    pm_media_dir(root, "media", path, sizeof path);
    if (u_mkdir(path)) return -1;
    if (id) {
        if (snprintf(path, sizeof path, "%s.pkgmanager/media/%s", root, id) >= (int)sizeof path || u_mkdir(path)) return -1;
    }
    return 0;
}

static pkg_status catalogue(job *j, pkg_err *e)
{
    char path[PKG_MAXPATH], fresh[PKG_MAXPATH], mark[PKG_MAXPATH], zip[PKG_MAXPATH], dir[PKG_MAXPATH], when[32], why[160];
    char *json, *have;
    size_t len = 0;
    pm_present p;
    pkg_status st;
    if (dirs(j->root, NULL)) return fail(e, "cannot make the drawer of the catalogue's pictures", j->root);
    cache_file(j->root, "index-v3.json", path, sizeof path);
    cache_file(j->root, "index-v3.new", fresh, sizeof fresh);
    if ((st = fetch(j->index_url[0] ? j->index_url : PM_CATALOGUE_URL, fresh, NULL, PM_INDEX_MAXBYTES, e)) != PKG_OK) return st;
    /* A file that is not the catalogue replaces nothing. */
    if (!(json = u_read_all(fresh, &len)) || pm_present_parse(json, len, pm_present_arch(), pm_present_abi(), &p) != 0) {
        free(json);
        u_delete(fresh);
        return fail(e, "the catalogue of pictures and dates could not be read", j->index_url[0] ? j->index_url : PM_CATALOGUE_URL);
    }
    free(json);
    if (u_publish(fresh, path)) { pm_present_free(&p); return fail(e, "cannot keep the catalogue of pictures and dates", path); }
    cache_file(j->root, "fetched", mark, sizeof mark);
    snprintf(when, sizeof when, "%lld\n", (long long)time(NULL));
    u_write_atomicish(mark, when);
    st = PKG_OK;
    /* The icons: one archive for the whole catalogue, fetched when it is
       not the one unpacked last. */
    cache_file(j->root, "icons.sha256", mark, sizeof mark);
    have = u_size(mark) == 64 ? u_read_all(mark, NULL) : NULL;
    if (p.bundle.url[0] && (!have || strcmp(have, p.bundle.sha)) && !j->cancel) {
        cache_file(j->root, "icons.zip", zip, sizeof zip);
        pm_media_dir(j->root, "media", dir, sizeof dir);
        if ((st = fetch(p.bundle.url, zip, p.bundle.sha, p.bundle.size, e)) == PKG_OK) {
            if (zip_extract(zip, dir, "", PM_MEDIA_MAXBYTES, PM_BUNDLE_MAXBYTES, NULL, NULL, why) != 0)
                st = fail(e, "the catalogue's archive of icons was refused", why);
            else if (u_write_atomicish(mark, p.bundle.sha) != 0)
                st = fail(e, "cannot record the icons", mark);
        }
        u_delete(zip);
    }
    free(have);
    pm_present_free(&p);
    return st;
}

static pkg_status gallery(job *j, pkg_err *e)
{
    char path[PKG_MAXPATH], want[SIG_MAX], caps[PM_SHOTS * 126 + 1];
    pm_present p;
    const pm_prec *r;
    pkg_status st = PKG_OK;
    size_t k = 0;
    int i;
    if (pm_media_load(j->root, &p) != 0) return fail(e, "there is no catalogue of pictures yet", j->root);
    r = pm_present_find(&p, j->id, j->common_pool, NULL);
    if (!r || !r->nshots) { pm_present_free(&p); return PKG_OK; }
    if (dirs(j->root, j->id)) { pm_present_free(&p); return fail(e, "cannot make the drawer of the pictures", j->id); }
    /* The record goes first: a gallery half replaced reads as "not here". */
    media_file(j->root, j->id, "gallery.sha256", path, sizeof path);
    u_delete(path);
    caps[0] = 0;
    for (i = 0; i < r->nshots && st == PKG_OK; i++) {
        char leaf[16];
        if (j->cancel) { st = PKG_E_CANCELLED; fail(e, "cancelled", j->id); e->status = st; break; }
        snprintf(leaf, sizeof leaf, "%d.png", i + 1);
        media_file(j->root, j->id, leaf, path, sizeof path);
        st = fetch(r->shots[i].view.url, path, r->shots[i].view.sha, r->shots[i].view.size, e);
        if (st == PKG_OK && !png_file(path, 640, 400)) {
            u_delete(path);
            st = fail(e, "a picture of the catalogue is not one this version shows", r->shots[i].view.url);
        }
        k += (size_t)snprintf(caps + k, sizeof caps - k, "%s\n", r->shots[i].caption);
        if (k >= sizeof caps) k = sizeof caps - 1;
    }
    for (i = r->nshots; st == PKG_OK && i < PM_SHOTS; i++) {
        char leaf[16];
        snprintf(leaf, sizeof leaf, "%d.png", i + 1);
        media_file(j->root, j->id, leaf, path, sizeof path);
        u_delete(path);
    }
    if (st == PKG_OK) {
        media_file(j->root, j->id, "captions.txt", path, sizeof path);
        u_write_atomicish(path, caps);
        pm_present_gallery_sig(r, want, sizeof want);
        media_file(j->root, j->id, "gallery.sha256", path, sizeof path);
        if (u_write_atomicish(path, want) != 0) st = fail(e, "cannot record the pictures", path);
    }
    pm_present_free(&p);
    return st;
}

pkg_status pm_media_job(void *arg, pkg_err *e)
{
    job *j = arg;
    pkg_status st = j->kind == JOB_PRESENT_GALLERY ? gallery(j, e) : catalogue(j, e);
    j->done->common_status = st == PKG_OK ? APKG_OK : st == PKG_E_CANCELLED ? APKG_CANCELLED : APKG_IO;
    return st;
}
