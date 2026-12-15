/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Tomasz Staniak
 *
 * PkgManager's presentation layer (pm_present.c) and its words for plans,
 * progress and refusals (pm_plan.c), on the host.
 *
 *   test_pm_present                 the checks below; fixtures are read
 *                                   from tests/fixtures/pkgmanager
 *   test_pm_present --plan FILE     print what is read from a plan text,
 *                                   one package per line, for the test
 *                                   that feeds it the engine's own text */
#include "../../components/arospkg/src/pkgmanager/pm_plan.h"
#include "../../components/arospkg/src/pkgmanager/pm_present.h"
#include "apkg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    char *t;
    long n;
    if (!f) { fprintf(stderr, "cannot read %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    t = malloc((size_t)n + 1);
    if (!t || fread(t, 1, (size_t)n, f) != (size_t)n) exit(2);
    t[n] = 0;
    fclose(f);
    return t;
}

static char *fixture(const char *name)
{
    char path[512];
    snprintf(path, sizeof path, "tests/fixtures/pkgmanager/%s", name);
    return slurp(path);
}

static const char *installed_app_1(void *u, const char *name)
{
    (void)u;
    return !strcmp(name, "app") ? "1.0" : !strcmp(name, "provider") ? "1.2" : NULL;
}
static const char *installed_none(void *u, const char *name) { (void)u; (void)name; return NULL; }
static const char *channel_names(void *u, const char *id)
{
    (void)u;
    return !strcmp(id, "cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd") ? "AROS Packages" : NULL;
}

static void plans(void)
{
    static pm_plan p, q, all;
    static char out[8000];
    pm_plan_ctx c;
    char *t;

    t = fixture("plan-install.txt");
    CHECK(pm_plan_parse(t, &p) == 0);
    CHECK(!strcmp(p.action, "Resolve/install"));
    CHECK(p.n == 2 && p.nchannels == 2 && !p.system && !p.nreq);
    CHECK(!strcmp(p.v[0].name, "app") && !strcmp(p.v[0].version, "1.0") && p.v[0].revision == 3);
    CHECK(p.v[0].selected && p.v[0].changed && p.v[0].verified && p.v[0].create == 5 && !p.v[0].replace);
    CHECK(p.v[0].write_bytes == 6 + 232 + 3);
    CHECK(!strcmp(p.v[0].publisher, "abababababababababababababababab"));
    memset(&c, 0, sizeof c);
    c.installed_version = installed_none; c.channel_source = channel_names;
    c.requested = "app"; c.title = "Install app";
    pm_plan_format(&p, &c, out, sizeof out);
    CHECK(strstr(out, "\33bInstall app\33n") != NULL);
    CHECK(strstr(out, "\33bInstall\33n app 1.0 (revision 3): 5 files, 241 bytes") != NULL);
    CHECK(strstr(out, "provider 1.2 (revision 3): needed by app;") != NULL);
    CHECK(strstr(out, "From:\33n efefefefefefefefefefefefefefefef, AROS Packages") != NULL);
    CHECK(strstr(out, "verified for every package") != NULL);
    CHECK(strstr(out, "No restart is needed") != NULL);
    CHECK(!strstr(out, "SHA-256"));
    free(t);

    t = fixture("plan-upgrade.txt");
    CHECK(pm_plan_parse(t, &q) == 0);
    CHECK(q.n == 2);
    {
        pm_plan_pkg *a = pm_plan_find(&q, "app"), *v = pm_plan_find(&q, "provider");
        CHECK(a && a->changed && a->selected && !strcmp(a->version, "2.0"));
        CHECK(a && a->replace == 2 && a->preserve == 3 && a->create == 0 && a->write_bytes == 232 + 14);
        CHECK(v && !v->changed && v->selected);
    }
    c.installed_version = installed_app_1; c.title = "Update app";
    pm_plan_format(&q, &c, out, sizeof out);
    CHECK(strstr(out, "\33bUpdate\33n app 1.0 -> 2.0") != NULL);
    CHECK(strstr(out, "2 files new or changed, 3 kept; 246 bytes to write") != NULL);
    CHECK(!strstr(out, "provider"));                 /* unchanged: not listed */
    CHECK(strstr(out, "Close the programs being updated first") != NULL);
    free(t);

    t = fixture("plan-remove.txt");
    CHECK(pm_plan_parse(t, &q) == 0);
    CHECK(!strcmp(q.action, "Remove"));
    {
        pm_plan_pkg *a = pm_plan_find(&q, "app");
        CHECK(a && a->changed && !a->selected && a->remove == 5 && a->remove_bytes == 241);
    }
    c.title = "Remove app";
    pm_plan_format(&q, &c, out, sizeof out);
    CHECK(strstr(out, "\33bRemove\33n app 1.0: 5 files, 241 bytes freed") != NULL);
    free(t);

    t = fixture("plan-system.txt");
    CHECK(pm_plan_parse(t, &q) == 0);
    CHECK(q.system && q.nreq == 2 && q.req_missing);
    {
        pm_plan_pkg *a = pm_plan_find(&q, "aros-base");
        CHECK(a && a->system && a->changed && a->system_bytes == 2048);
    }
    c.requested = "aros-base"; c.title = "Update aros-base";
    pm_plan_format(&q, &c, out, sizeof out);
    CHECK(strstr(out, "Needs a restart.") != NULL);
    CHECK(strstr(out, "zune.library: missing") != NULL);
    CHECK(!strstr(out, "exec.library"));             /* only what is missing */
    free(t);

    /* Update all: the plans of each name, merged; the plan made later for
       one of them must be within what was shown. */
    CHECK(pm_plan_parse("Not a plan\nat all\n", &q) == -1);
    memset(&all, 0, sizeof all);
    t = fixture("plan-install.txt"); pm_plan_parse(t, &p); free(t);
    CHECK(pm_plan_merge(&all, &p) == 0);
    t = fixture("plan-upgrade.txt"); pm_plan_parse(t, &q); free(t);
    CHECK(pm_plan_unshown(&q, &all) != NULL);         /* app 2.0 was not shown */
    CHECK(pm_plan_merge(&all, &q) == 0);
    CHECK(pm_plan_unshown(&q, &all) == NULL);
    CHECK(pm_plan_find(&all, "app") && !strcmp(pm_plan_find(&all, "app")->version, "2.0"));
    CHECK(pm_plan_find(&all, "provider")->changed);   /* still changed by the first */
    {
        pm_plan_pkg *r;
        memset(&q, 0, sizeof q);
        snprintf(q.action, sizeof q.action, "Resolve/install");
        r = &q.v[q.n++];
        snprintf(r->name, sizeof r->name, "client");
        snprintf(r->refused, sizeof r->refused, "no listed source offers a trusted candidate: client");
        pm_plan_merge(&all, &q);
        c.requested = NULL; c.title = "Update all"; c.installed_version = installed_none;
        pm_plan_format(&all, &c, out, sizeof out);
        CHECK(strstr(out, "Cannot be updated now") != NULL && strstr(out, "client: no listed source") != NULL);
    }

    {
        char s[32];
        pm_size_text(0, s, sizeof s); CHECK(!strcmp(s, "0 bytes"));
        pm_size_text(1, s, sizeof s); CHECK(!strcmp(s, "1 byte"));
        pm_size_text(2048, s, sizeof s); CHECK(!strcmp(s, "2 KB"));
        pm_size_text(3565158, s, sizeof s); CHECK(!strcmp(s, "3.4 MB"));
    }
}

static void progress(void)
{
    char t[128];
    CHECK(pm_progress_text(APKG_PHASE_FETCH, "bytes", "folio", 1258291, 3565158, 1, t, sizeof t) == 35);
    CHECK(!strcmp(t, "Downloading folio: 1.2 MB of 3.4 MB"));
    CHECK(pm_progress_text(APKG_PHASE_FETCH, "bytes", "", 2048, 0, 0, t, sizeof t) == -1);
    CHECK(!strcmp(t, "Downloading: 2 KB"));
    CHECK(pm_progress_text(APKG_PHASE_APPLY, "files", "app/Drawer/program", 3, 5, 1, t, sizeof t) == 60);
    CHECK(!strcmp(t, "Installing program: 3 of 5 files"));
    CHECK(pm_progress_text(APKG_PHASE_CHECK, "", NULL, 0, 0, 0, t, sizeof t) == -1);
    CHECK(!strcmp(t, "Checking..."));
}

static void explain(void)
{
    char what[400], todo[600];
    CHECK(pm_explain(APKG_UNSUPPORTED, "this root is the running system; its system files are placed one by one",
                     "SYS:", "SYS:Packages", what, sizeof what, todo, sizeof todo) == PM_RESTART_SYSTEM);
    CHECK(!strncmp(what, "this root is the running system", 31) && strstr(what, ": SYS:"));
    CHECK(strstr(todo, "needs a restart") != NULL);
    CHECK(pm_explain(APKG_BUSY, "in use; close what uses it and repeat the operation", "Libs/x.library", "SYS:Packages",
                     what, sizeof what, todo, sizeof todo) == PM_RESTART_CLOSE);
    CHECK(pm_explain(APKG_BUSY, "in use, so the update could not finish", "x", "SYS:Packages",
                     what, sizeof what, todo, sizeof todo) == PM_RESTART_RECOVER);
    CHECK(strstr(todo, "apkg recover SYS:Packages") != NULL);
    CHECK(pm_explain(APKG_NETWORK, "connection refused", "https://example.org", "R", what, sizeof what, todo, sizeof todo)
          == PM_RESTART_NONE);
    CHECK(!strcmp(what, "connection refused: https://example.org") && strstr(todo, "network"));
    CHECK(pm_explain(APKG_NOT_FOUND, "every listed source is disabled", "R", "R", what, sizeof what, todo, sizeof todo)
          == PM_RESTART_NONE && strstr(todo, "Enable a Software Source"));
    CHECK(pm_explain(APKG_POLICY, "this is a system package; an application source never supplies one", "apps", "R",
                     what, sizeof what, todo, sizeof todo) == PM_RESTART_SYSTEM);
    CHECK(pm_explain(99, "", "", "R", what, sizeof what, todo, sizeof todo) == PM_RESTART_NONE);
    CHECK(!strcmp(what, "refused (status 99)"));
}

static const char catalogue[] =
    "{\"schema\":1,\"media_bundle\":{\"url\":\"https://example.org/icons.zip\",\"sha256\":"
    "\"6877ee671ec4781be9ea4638fe1fa1cd97540e35f7120b0c750647164fdf6f8f\",\"size\":623725},"
    "\"packages\":["
    "{\"id\":\"arca\",\"version\":\"0.1.2\",\"arch\":\"x86_64\",\"abi\":\"v1\",\"summary\":\"Archiver \\\"Arca\\\"\","
    "\"category\":\"utility/archive\",\"license\":\"MIT\",\"source\":\"https://github.com/example/arca\",\"size\":2298925,"
    "\"first_added\":\"2026-11-16\",\"app_first_added\":\"2026-11-16\",\"updated\":\"2026-11-25\","
    "\"review\":{\"status\":\"reviewed\",\"date\":\"2026-12-15\"},"
    "\"runtime_tests\":[{\"system\":\"AROS One 1.3\",\"machine\":\"QEMU (KVM)\",\"date\":\"2026-09-29\",\"result\":\"passed\"}],"
    "\"post_install_notes\":[\"Needs a nightly of 2026-11-24 or later.\",\"Keep unarc-7z beside Arca.\"],"
    "\"runs_on\":[\"mainline-x86_64\"],\"does_not_run_on\":[],"
    "\"media\":{\"icon\":{\"url\":\"https://example.org/arca/icon.png\",\"sha256\":"
    "\"5fc7331a8b03259428f38bd4e97f7eeed5dbddbebac76e1bf319c2ed76d1dd59\",\"size\":8596},"
    "\"icon_small\":{\"url\":\"http://example.org/insecure.png\",\"sha256\":"
    "\"aaad60c64f3555b34287f126b7f3401b09723cbb8047cc0b8d8b75d3a46c7510\",\"size\":1693},"
    "\"gallery\":[{\"type\":\"video\",\"view\":{\"url\":\"https://example.org/v\",\"sha256\":"
    "\"aec23c3c1d1cddebf40d5cdd0ed2670b40b32080c129a856ced5bde15bf3daa2\",\"size\":1}},"
    "{\"type\":\"screenshot\",\"caption\":\"The main window\",\"view\":{\"url\":\"https://example.org/1-view.png\","
    "\"sha256\":\"aec23c3c1d1cddebf40d5cdd0ed2670b40b32080c129a856ced5bde15bf3daa2\",\"size\":8279},"
    "\"thumb\":{\"url\":\"https://example.org/1-thumb.png\",\"sha256\":\"a0c35f03b7ab915364258b81b78305607ded212876e66bce9428cd0035d2fb35\",\"size\":8291}},"
    "{\"type\":\"screenshot\",\"caption\":\"Too big\",\"view\":{\"url\":\"https://example.org/2.png\","
    "\"sha256\":\"aec23c3c1d1cddebf40d5cdd0ed2670b40b32080c129a856ced5bde15bf3daa2\",\"size\":99999999}}]}},"
    "{\"id\":\"arca\",\"version\":\"0.1.1\",\"arch\":\"x86_64\",\"abi\":\"v11\",\"summary\":\"other ABI\"},"
    "{\"id\":\"folio\",\"version\":\"0.7\",\"arch\":\"x86_64\",\"abi\":\"v1\",\"summary\":\"PDF\","
    "\"first_added\":\"2026-11-08\",\"app_first_added\":\"2026-09-26\",\"updated\":\"2026-11-25\"},"
    "{\"id\":\"old\",\"version\":\"1\",\"arch\":\"x86_64\",\"abi\":\"v1\",\"updated\":\"2026-10-01\"},"
    "{\"id\":\"nodate\",\"version\":\"1\",\"arch\":\"x86_64\",\"abi\":\"v1\",\"updated\":\"soon\"}"
    "]}";

static void present(void)
{
    static pm_present p;
    const pm_prec *r;
    int exact = -1, order[8], n;
    char day[11], sig[400];
    CHECK(pm_present_parse(catalogue, strlen(catalogue), "x86_64", "v1", &p) == 0);
    CHECK(p.n == 4);
    CHECK(!strcmp(p.bundle.url, "https://example.org/icons.zip") && p.bundle.size == 623725);
    r = pm_present_find(&p, "arca", "0.1.2", &exact);
    CHECK(r && exact == 1);
    CHECK(r && !strcmp(r->summary, "Archiver \"Arca\"") && !strcmp(r->license, "MIT"));
    CHECK(r && r->size == 2298925 && !strcmp(r->project, "https://github.com/example/arca"));
    CHECK(r && !strcmp(r->review, "reviewed on 2026-12-15"));
    CHECK(r && !strcmp(r->tested, "passed on AROS One 1.3 (QEMU (KVM)), 2026-09-29"));
    CHECK(r && !strcmp(r->notes, "Needs a nightly of 2026-11-24 or later.\nKeep unarc-7z beside Arca."));
    CHECK(r && !strcmp(r->runs_on, "mainline-x86_64") && !r->not_on[0]);
    CHECK(r && r->icon.size == 8596 && !r->icon_small.url[0]);   /* http is refused */
    CHECK(r && r->nshots == 1 && !strcmp(r->shots[0].caption, "The main window") && r->shots[0].thumb.size == 8291);
    r = pm_present_find(&p, "arca", "0.1.3", &exact);
    CHECK(r && exact == 0);
    CHECK(pm_present_find(&p, "nothing", "1", &exact) == NULL && exact == 0);

    r = pm_present_find(&p, "arca", "0.1.2", NULL);
    CHECK(pm_present_news(r, day) == 2 && !strcmp(day, "2026-11-25"));
    r = pm_present_find(&p, "nodate", "1", NULL);
    CHECK(pm_present_news(r, day) == 0 && !day[0]);
    r = pm_present_find(&p, "arca", "0.1.2", NULL);
    pm_present_gallery_sig(r, sig, sizeof sig);
    CHECK(!strcmp(sig, "aec23c3c1d1cddebf40d5cdd0ed2670b40b32080c129a856ced5bde15bf3daa2 "
                       "a0c35f03b7ab915364258b81b78305607ded212876e66bce9428cd0035d2fb35\n"));
    {
        const char *days[] = { "2026-10-01", "", "2026-11-25", "2026-11-25", "2026-12-01" };
        n = pm_present_recent(days, 5, 3, order);
        CHECK(n == 3 && order[0] == 4 && order[1] == 2 && order[2] == 3);
        n = pm_present_recent(days, 5, 25, order);
        CHECK(n == 4 && order[3] == 0);
    }
    pm_present_free(&p);
    CHECK(pm_present_parse("{\"schema\":1}", 12, "x86_64", "v1", &p) == -1 && p.n == 0);
    CHECK(pm_present_parse(catalogue, strlen(catalogue), "aarch64", "v1", &p) == 0 && p.n == 0);
    pm_present_free(&p);
    {
        unsigned char png[26] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R',
                                  0, 0, 0, 64, 0, 0, 0, 64, 8, 6 };
        CHECK(pm_png_ok(png, sizeof png, 3000, 64, 64));
        CHECK(!pm_png_ok(png, sizeof png, 3000, 24, 24));
        png[25] = 3;
        CHECK(!pm_png_ok(png, sizeof png, 3000, 64, 64));   /* palette */
    }
    CHECK(pm_present_url_ok("https://raw.githubusercontent.com/x/y.png"));
    CHECK(!pm_present_url_ok("https://a b"));
    CHECK(!pm_present_url_ok("ftp://example.org/x"));
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "--plan")) {
        static pm_plan p;
        char *t = slurp(argv[2]);
        int i, rc = pm_plan_parse(t, &p);
        printf("action %s\nparsed %d\nsystem %d\nchannels %d\n", p.action, rc, p.system, p.nchannels);
        for (i = 0; i < p.n; i++)
            printf("package %s %s %llu selected=%d changed=%d verified=%d create=%d replace=%d remove=%d preserve=%d write=%llu removed=%llu\n",
                   p.v[i].name, p.v[i].version[0] ? p.v[i].version : "-", p.v[i].revision, p.v[i].selected, p.v[i].changed,
                   p.v[i].verified, p.v[i].create, p.v[i].replace, p.v[i].remove, p.v[i].preserve,
                   p.v[i].write_bytes, p.v[i].remove_bytes);
        free(t);
        return rc ? 1 : 0;
    }
    plans();
    progress();
    explain();
    present();
    if (failures) { fprintf(stderr, "test_pm_present: %d failed\n", failures); return 1; }
    puts("test_pm_present: ok");
    return 0;
}
