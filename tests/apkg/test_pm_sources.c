/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Tomasz Staniak <https://tomaszstaniak.com>
 * PkgManager's Software Sources preferences and its one catalogue
 * (components/arospkg/src/pkgmanager/pm_sources.c), on the host: the same
 * code the window runs on the engine's answers. */
#include "../../components/arospkg/src/pkgmanager/pm_sources.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const char *list_text =
    "1\taros-archives\t0123456789abcdef0123456789abcdef\thttps://example.org/apkg\tenabled\tkept\t"
    "2026-12-14T10:00:00Z\t2026-12-14\t42\n"
    "2\tlocal\tfedcba9876543210fedcba9876543210\tWork:channel\tdisabled\tnone\t-\t-\t-\n";

static void test_parse(void)
{
    pm_sources s;
    assert(pm_sources_parse(list_text, &s) == 0 && s.n == 2);
    assert(s.v[0].order == 1 && !strcmp(s.v[0].name, "aros-archives") && s.v[0].enabled && s.v[0].has_index);
    assert(!strcmp(s.v[0].endpoint, "https://example.org/apkg") && !strcmp(s.v[0].sequence, "42"));
    assert(!strcmp(s.v[0].published, "2026-12-14") && !strcmp(s.v[0].fetched, "2026-12-14T10:00:00Z"));
    assert(!s.v[1].enabled && !s.v[1].has_index && !s.v[1].fetched[0] && !s.v[1].sequence[0]);
    assert(pm_sources_find(&s, "local") == &s.v[1] && !pm_sources_find(&s, "nope"));
    /* An engine that lists only the four columns of source-list. */
    assert(pm_sources_parse("1\tone\t0123456789abcdef0123456789abcdef\thttps://a/b\n", &s) == 0);
    assert(s.n == 1 && s.v[0].enabled && !s.v[0].has_index);
    assert(pm_sources_parse("", &s) == 0 && s.n == 0);
    assert(pm_sources_parse(NULL, &s) == 0 && s.n == 0);
    assert(pm_sources_parse("garbage without tabs\n", &s) == -1);
}

static void test_time_and_freshness(void)
{
    pm_sources s;
    char out[96];
    long long at = pm_utc_seconds("2026-12-14T10:00:00Z");
    assert(pm_utc_seconds("1970-01-01T00:00:00Z") == 0);
    assert(pm_utc_seconds("2000-03-01T00:00:00Z") == 951868800LL);
    assert(at == 1797242400LL);
    assert(pm_utc_seconds("2026-12-14 10:00:00") == -1 && pm_utc_seconds("") == -1 && pm_utc_seconds(NULL) == -1);
    assert(pm_utc_seconds("2026-13-01T00:00:00Z") == -1);
    pm_sources_parse(list_text, &s);
    pm_source_freshness(&s.v[0], at + 30, out, sizeof out);
    assert(!strcmp(out, "fetched just now"));
    pm_source_freshness(&s.v[0], at + 3 * 3600 + 5, out, sizeof out);
    assert(!strcmp(out, "fetched 3 hours ago"));
    pm_source_freshness(&s.v[0], at + 60, out, sizeof out);
    assert(!strcmp(out, "fetched 1 minute ago"));
    pm_source_freshness(&s.v[0], at + 20LL * 86400, out, sizeof out);
    assert(!strcmp(out, "fetched 20 days ago (old)"));
    pm_source_freshness(&s.v[1], at, out, sizeof out);
    assert(!strcmp(out, "disabled; not fetched yet"));
    /* A clock behind the fetch time says the time itself. */
    pm_source_freshness(&s.v[0], at - 100, out, sizeof out);
    assert(!strcmp(out, "fetched 2026-12-14T10:00:00Z UTC"));
    /* Stale: an enabled source without an index, or one older than two weeks. */
    assert(!pm_sources_stale(&s, at + 3600));
    assert(pm_sources_stale(&s, at + 15LL * 86400));
    s.v[0].has_index = 0;
    assert(pm_sources_stale(&s, at));
    s.v[0].enabled = 0;
    assert(!pm_sources_stale(&s, at));
}

static void test_check_add(void)
{
    pm_sources s;
    char id[33], why[200];
    pm_sources_parse(list_text, &s);
    assert(pm_source_check_add(&s, "mine", "https://example.net/c", "ABCDEF0123456789abcdef0123456789", id, why, sizeof why) == 0);
    assert(!strcmp(id, "abcdef0123456789abcdef0123456789") && !why[0]);
    assert(pm_source_check_add(&s, "usb", "USB0:apkg/channel", "abcdef0123456789abcdef0123456789", id, why, sizeof why) == 0);
    assert(pm_source_check_add(&s, "", "https://a", "abcdef0123456789abcdef0123456789", id, why, sizeof why) == -1 && strstr(why, "name"));
    assert(pm_source_check_add(&s, "-x", "https://a", "abcdef0123456789abcdef0123456789", id, why, sizeof why) == -1);
    assert(pm_source_check_add(&s, "a b", "https://a", "abcdef0123456789abcdef0123456789", id, why, sizeof why) == -1);
    assert(pm_source_check_add(&s, "local", "https://a", "abcdef0123456789abcdef0123456789", id, why, sizeof why) == -1
           && strstr(why, "already"));
    assert(pm_source_check_add(&s, "x", "", "abcdef0123456789abcdef0123456789", id, why, sizeof why) == -1 && strstr(why, "address"));
    assert(pm_source_check_add(&s, "x", "ftp//nowhere", "abcdef0123456789abcdef0123456789", id, why, sizeof why) == -1);
    assert(pm_source_check_add(&s, "x", "https://a/\"q\"", "abcdef0123456789abcdef0123456789", id, why, sizeof why) == -1);
    assert(pm_source_check_add(&s, "x", "https://a", "abcdef", id, why, sizeof why) == -1 && strstr(why, "32"));
    assert(pm_source_check_add(&s, "x", "https://a", "ghijkl0123456789abcdef0123456789", id, why, sizeof why) == -1);
    {
        char longname[80];
        memset(longname, 'a', 64); longname[64] = 0;
        assert(pm_source_check_add(&s, longname, "https://a", "abcdef0123456789abcdef0123456789", id, why, sizeof why) == -1);
        longname[63] = 0;
        assert(pm_source_check_add(&s, longname, "https://a", "abcdef0123456789abcdef0123456789", id, why, sizeof why) == 0);
    }
}

static void test_system(void)
{
    pm_sources s;
    pm_system_source sys;
    pm_sources_parse(list_text, &s);
    assert(pm_system_parse("aros-archives\thttps://example.org/apkg\t0123456789abcdef0123456789abcdef\taros-base\n", &sys) == 0);
    assert(sys.set && !strcmp(sys.package, "aros-base") && pm_system_index(&s, &sys) == 0);
    /* A bare endpoint that is one of the sources is that source. */
    assert(pm_system_parse("-\tWork:channel\tfedcba9876543210fedcba9876543210\t-", &sys) == 0);
    assert(!sys.name[0] && !sys.package[0] && pm_system_index(&s, &sys) == 1);
    /* An endpoint no configured source has is not offered as one. */
    assert(pm_system_parse("-\thttps://elsewhere\tfedcba9876543210fedcba9876543210\t-", &sys) == 0);
    assert(pm_system_index(&s, &sys) == -1);
    assert(pm_system_parse("", &sys) == -1 && !sys.set && pm_system_index(&s, &sys) == -1);
    assert(pm_system_parse(NULL, &sys) == -1);
}

static const char *search_json =
    "{\"results\":["
    "{\"name\":\"Zeta\",\"version\":\"2.0\",\"revision\":3,\"source\":\"aros-archives\",\"authority\":\"tomasz\","
    "\"state\":\"upgrade\",\"also\":[{\"source\":\"local\",\"version\":\"1.5\"}],\"summary\":\"Terminal\"},"
    "{\"name\":\"alpha\",\"version\":\"1.0\",\"revision\":1,\"source\":\"aros-archives\",\"authority\":\"jk\","
    "\"state\":\"install\",\"also\":[],\"summary\":\"First app\"},"
    "{\"name\":\"beta\",\"version\":\"0.9\",\"revision\":1,\"source\":\"local\",\"authority\":\"jk\","
    "\"state\":\"current\",\"also\":[],\"summary\":\"\"},"
    "{\"name\":\"aros-base\",\"version\":\"20261213\",\"revision\":1,\"source\":\"aros-archives\",\"authority\":\"aros\","
    "\"state\":\"system\",\"also\":[],\"summary\":\"The system\"},"
    "{\"name\":\"gamma\",\"version\":\"3\",\"revision\":1,\"source\":\"aros-archives\",\"authority\":\"other\","
    "\"state\":\"conflict\",\"also\":[],\"summary\":\"Two publishers\"}"
    "],\"sources\":[]}";

static void test_catalogue(void)
{
    pm_apps a;
    const char *installed = "Zeta\t1.0\tTerminal emulator\tSystem/Shell\nbeta\t0.9\tBeta app\tGames\nlonely\t5\t\t\n";
    assert(pm_apps_build(search_json, installed, &a) == 0);
    assert(a.n == 6 && a.updates == 1);
    /* Sorted by name without regard to case. */
    assert(!strcmp(a.v[0].name, "alpha") && !strcmp(a.v[1].name, "aros-base") && !strcmp(a.v[2].name, "beta"));
    assert(!strcmp(a.v[3].name, "gamma") && !strcmp(a.v[4].name, "lonely") && !strcmp(a.v[5].name, "Zeta"));
    assert(a.v[0].action == PM_ACT_INSTALL && !a.v[0].installed && a.v[0].revision == 1);
    assert(a.v[1].action == PM_ACT_NONE);           /* system: through System Updates */
    assert(a.v[2].action == PM_ACT_INSTALLED && a.v[2].installed && !strcmp(a.v[2].summary, "Beta app"));
    assert(!strcmp(a.v[2].category, "Games") && !strcmp(a.v[2].installed_version, "0.9"));
    assert(a.v[3].action == PM_ACT_NONE && !a.v[3].installed);
    assert(a.v[4].action == PM_ACT_INSTALLED && !a.v[4].source[0] && !strcmp(a.v[4].version, "5"));
    assert(a.v[5].action == PM_ACT_UPDATE && !strcmp(a.v[5].installed_version, "1.0") && !strcmp(a.v[5].version, "2.0"));
    assert(!strcmp(a.v[5].also, "local=1.5") && !strcmp(a.v[5].authority, "tomasz") && a.v[5].revision == 3);
    /* The catalogue's summary wins; the category comes from the record. */
    assert(!strcmp(a.v[5].summary, "Terminal") && !strcmp(a.v[5].category, "System/Shell"));
    assert(!strcmp(pm_action_label(a.v[5].action), "Update") && !strcmp(pm_action_label(a.v[0].action), "Install"));
    assert(!strcmp(pm_action_label(a.v[2].action), "Installed") && !strcmp(pm_action_label(PM_ACT_NONE), ""));
    /* Search, as the window filters. */
    assert(pm_app_matches(&a.v[5], "zet") && pm_app_matches(&a.v[5], "TERM") && !pm_app_matches(&a.v[5], "xyz"));
    assert(pm_app_matches(&a.v[0], "") && pm_app_matches(&a.v[0], NULL));
    pm_apps_free(&a);
    assert(a.n == 0 && !a.v);
    /* Without a readable search: the installed rows alone. */
    assert(pm_apps_build("{not json", installed, &a) == -1 && a.n == 0);
    assert(pm_apps_build(NULL, installed, &a) == 0 && a.n == 3 && a.updates == 0);
    assert(a.v[0].action == PM_ACT_INSTALLED && !a.v[0].source[0]);
    pm_apps_free(&a);
    assert(pm_apps_build("{\"results\":[]}", NULL, &a) == 0 && a.n == 0);
    pm_apps_free(&a);
    assert(pm_apps_build("{\"results\":{}}", NULL, &a) == -1);
    assert(pm_action_for("older", 1) == PM_ACT_INSTALLED && pm_action_for("unavailable", 0) == PM_ACT_NONE);
    assert(pm_action_for("other-authority", 1) == PM_ACT_INSTALLED);
    assert(pm_state_text("conflict")[0] && !pm_state_text("unknown-word")[0]);
}

/* An installed system package with another version offered waits for a
   restart; one at the offered version is simply installed. */
static void test_restart_and_details(void)
{
    pm_apps a;
    pm_details d;
    const pm_offer *o;
    assert(pm_apps_build(search_json, "aros-base\t20261208\t\t\n", &a) == 0);
    assert(!strcmp(a.v[1].name, "aros-base") && a.v[1].action == PM_ACT_RESTART && a.restarts == 1 && a.updates == 1);
    assert(!strcmp(pm_action_label(PM_ACT_RESTART), "Needs restart"));
    pm_apps_free(&a);
    assert(pm_apps_build(search_json, "aros-base\t20261213\t\t\n", &a) == 0);
    assert(a.v[1].action == PM_ACT_INSTALLED && a.restarts == 0);
    pm_apps_free(&a);
    assert(pm_details_parse("{\"name\":\"client\",\"offers\":["
        "{\"app_first_added\":null,\"archive_bytes\":\"1200\",\"authority\":\"abab\",\"category\":null,\"chosen\":false,"
        "\"first_added\":null,\"license\":null,\"repository\":null,\"revision\":\"3\",\"signature\":\"valid\","
        "\"source\":\"main\",\"summary\":null,\"system\":false,\"target\":\"x86_64-aros-v1-native\","
        "\"target_matches\":true,\"trust\":\"accepted\",\"version\":\"1.2\"},"
        "{\"app_first_added\":\"2026-11-16\",\"archive_bytes\":\"3565158\",\"authority\":\"abab\",\"category\":\"util\","
        "\"chosen\":true,\"first_added\":\"2026-11-20\",\"license\":\"MIT\",\"repository\":\"https://example.org/r\","
        "\"revision\":\"4\",\"signature\":\"valid\",\"source\":\"AROS Packages\",\"summary\":\"Client\",\"system\":false,"
        "\"target\":\"x86_64-aros-v1-native\",\"target_matches\":true,\"trust\":\"accepted\",\"version\":\"2.0\"}],"
        "\"state\":\"upgrade\"}", &d) == 0);
    assert(d.n == 2 && !strcmp(d.name, "client") && !strcmp(d.state, "upgrade"));
    assert(!d.v[0].license[0] && d.v[0].archive_bytes == 1200 && !d.v[0].chosen);
    o = pm_details_chosen(&d);
    assert(o && !strcmp(o->source, "AROS Packages") && !strcmp(o->version, "2.0") && o->revision == 4);
    assert(o->archive_bytes == 3565158 && !strcmp(o->license, "MIT") && !strcmp(o->repository, "https://example.org/r"));
    assert(!strcmp(o->signature, "valid") && !strcmp(o->trust, "accepted") && o->target_matches && !o->system);
    assert(!strcmp(o->app_first_added, "2026-11-16"));
    assert(pm_details_parse("{\"results\":[]}", &d) == -1 && d.n == 0);
    assert(pm_details_parse(NULL, &d) == -1);
}

int main(void)
{
    test_parse();
    test_time_and_freshness();
    test_check_add();
    test_system();
    test_catalogue();
    test_restart_and_details();
    puts("pm_sources: OK");
    return 0;
}
