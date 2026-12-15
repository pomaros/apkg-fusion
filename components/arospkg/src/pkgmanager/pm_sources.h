/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Tomasz Staniak <https://tomaszstaniak.com>
 *
 * PkgManager's model of Software Sources and of the one catalogue built from
 * them: plain data read from the engine's text and JSON answers
 * (apkg_client_source_list_format, apkg_client_source_search,
 * apkg_client_system_source_get), with no Zune and no engine calls, so the
 * host tests read the same code the window runs. */
#ifndef PM_SOURCES_H
#define PM_SOURCES_H
#include <stddef.h>

#define PM_SOURCES_MAX 32
#define PM_SOURCE_NAME 64
#define PM_SOURCE_URL 512

typedef struct {
    int  order;
    char name[PM_SOURCE_NAME];
    char channel[33];               /* 32 lowercase hex digits */
    char endpoint[PM_SOURCE_URL];
    int  enabled;
    int  has_index;                 /* a verified index is kept */
    char fetched[24];               /* YYYY-MM-DDTHH:MM:SSZ, or "" */
    char published[16];             /* publisher day, or "" */
    char sequence[24];              /* kept snapshot's sequence, or "" */
} pm_source;

typedef struct {
    int       n;
    pm_source v[PM_SOURCES_MAX];
} pm_sources;

/* The tab-separated lines of apkg_client_source_list_format(json 0):
   ORDER NAME CHANNEL-ID ENDPOINT STATE INDEX FETCHED PUBLISHED SEQUENCE.
   Lines with only the first four columns (an engine without local source
   state) read as enabled sources without an index. 0, or -1 for a line that
   is not a source (out is left with the lines read before it). */
int pm_sources_parse(const char *text, pm_sources *out);
const pm_source *pm_sources_find(const pm_sources *, const char *name);

/* Seconds since 1970 of an UTC time YYYY-MM-DDTHH:MM:SSZ, or -1. */
long long pm_utc_seconds(const char *iso);
/* The freshness column of the preferences list, for `now` (seconds since
   1970, UTC): "not fetched yet", "fetched 3 hours ago", with "(old)"
   after two weeks; a disabled source says so first. */
void pm_source_freshness(const pm_source *, long long now, char *out, size_t n);
/* 1 when an enabled source has no index or one older than two weeks. */
int pm_sources_stale(const pm_sources *, long long now);

/* The fields of the Add dialog, checked as the engine checks them (name:
   letters, digits, '-', '_', '.', at most 63; address: printable ASCII,
   http://, https:// or a drawer path; channel id: 32 hex digits, upper case
   accepted). On success `channel_out` (33 bytes) holds the id in lower case
   and 0 is returned; else -1 and `why` says which field and why. */
int pm_source_check_add(const pm_sources *existing, const char *name, const char *endpoint,
                        const char *channel, char *channel_out, char *why, size_t whyn);

/* The system package's source: apkg_client_system_source_get(json 0),
   NAME ENDPOINT CHANNEL-ID PACKAGE (NAME "-" for a bare endpoint). */
typedef struct {
    int  set;
    char name[PM_SOURCE_NAME];
    char endpoint[PM_SOURCE_URL];
    char channel[33];
    char package[64];
} pm_system_source;
int pm_system_parse(const char *text, pm_system_source *out);
/* Which configured source the system choice names: its index in `s`, or -1
   (none chosen, or an endpoint that is no configured source). */
int pm_system_index(const pm_sources *s, const pm_system_source *sys);

/* ------------------------------------------------------------- catalogue */

/* What the row's button does. PM_ACT_RESTART: an installed system package
   that the sources offer in another version; it is never changed while AROS
   runs from it, so the row says it needs a restart instead of offering it. */
typedef enum { PM_ACT_NONE = 0, PM_ACT_INSTALL, PM_ACT_UPDATE, PM_ACT_INSTALLED, PM_ACT_RESTART } pm_action;

typedef struct {
    char name[256];
    char version[96];               /* the candidate's, or the installed one */
    unsigned long long revision;
    char source[PM_SOURCE_NAME];    /* "" when no enabled source offers it */
    char authority[128];            /* the publisher's key name */
    char state[24];                 /* the engine's word: install, upgrade, current, ... */
    char also[256];                 /* other sources: SOURCE=VERSION,... */
    char summary[200];
    char category[64];
    int  installed;
    char installed_version[96];
    pm_action action;
    /* From the presentation layer (pm_present.h), set by the window: the
       day the row became news, 1 new application / 2 new version / 0
       none, and its place in "New and updated" (0: not listed). */
    char news_day[11];
    int  news_kind, news_rank;
} pm_app;

typedef struct {
    int     n;
    pm_app *v;                      /* malloc'd; pm_apps_free */
    int     updates;                /* rows with PM_ACT_UPDATE */
    int     restarts;               /* rows with PM_ACT_RESTART */
} pm_apps;

/* One row per name from the search answer (JSON, apkg_client_source_search
   with json 1) and the installed names (one per line: NAME TAB VERSION TAB
   SUMMARY TAB CATEGORY, any trailing field may be missing). An installed
   name that no source offers is a row of its own, PM_ACT_INSTALLED.
   Rows are sorted by name, case-insensitively. 0, or -1 when the JSON
   cannot be read (out is then empty) or memory runs out. */
int  pm_apps_build(const char *search_json, const char *installed_lines, pm_apps *out);
void pm_apps_free(pm_apps *);
pm_action pm_action_for(const char *state, int installed);
const char *pm_action_label(pm_action);
/* Case-insensitive match of `term` in the name or the summary. */
int  pm_app_matches(const pm_app *, const char *term);
/* One line for the details pane on what the state word means. */
const char *pm_state_text(const char *state);

/* ---------------------------------------------------------------- details */

/* What the engine's kept indexes say about one name
   (apkg_client_source_details): each build offered, in source order. */
#define PM_DETAILS_MAX 8
typedef struct {
    char source[PM_SOURCE_NAME], version[96], authority[128], target[64];
    char signature[12], trust[12];  /* valid/invalid/absent/unknown, accepted/rejected/unknown */
    char license[160], repository[256], summary[200], category[64];
    char first_added[11], app_first_added[11];
    unsigned long long revision, archive_bytes;
    int chosen, system, target_matches;
} pm_offer;
typedef struct {
    char name[256], state[24];
    int n;
    pm_offer v[PM_DETAILS_MAX];
} pm_details;
/* 0, or -1 when the JSON is not that answer (out is then empty). */
int pm_details_parse(const char *json, pm_details *out);
/* The offer search chose, or NULL. */
const pm_offer *pm_details_chosen(const pm_details *);
#endif
