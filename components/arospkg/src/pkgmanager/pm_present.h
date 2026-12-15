/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Tomasz Staniak <https://tomaszstaniak.com>
 *
 * Pictures, dates and the longer texts of applications, which the signed
 * channels do not carry: the catalogue arospkg 0.8 reads (index-v3.json,
 * with its icons and screenshots on the catalogue's media branch). PkgManager
 * keeps a copy and uses it as an unsigned presentation layer only. A record
 * is matched to a catalogue row by package name and version for this
 * system's CPU and ABI; it never decides what is offered, trusted or
 * installed, and everything works without it. Plain C (no Zune, no engine),
 * so the host tests read the same code the window runs. */
#ifndef PM_PRESENT_H
#define PM_PRESENT_H
#include <stddef.h>

#define PM_SHOTS 6
#define PM_ICON_W 64
#define PM_ICON_H 64
#define PM_ICON_SMALL_W 24
#define PM_ICON_SMALL_H 24
#define PM_THUMB_W 160
#define PM_THUMB_H 100
#define PM_MEDIA_MAXBYTES (512L * 1024)
#define PM_BUNDLE_MAXBYTES (64L * 1024 * 1024)
#define PM_INDEX_MAXBYTES (16L * 1024 * 1024)

typedef struct {
    char url[256];
    char sha[65];                   /* 64 lowercase hex digits */
    long size;
} pm_pfile;

typedef struct {
    char caption[124];              /* printable ASCII, one line */
    pm_pfile view, thumb;           /* thumb.url "" when there is none */
} pm_pshot;

typedef struct {
    char id[64], version[96], arch[16], abi[8];
    char summary[200], category[64], license[160], project[256];
    long size;                      /* the archive's bytes, -1 unknown */
    char first_added[11], app_first_added[11], updated[11];
    char review[160];               /* "reviewed on 2026-12-15", "" */
    char tested[240];               /* the first runtime test, in words, "" */
    char notes[800];                /* post-install notes, one per line */
    char runs_on[160], not_on[160]; /* distribution names, comma-separated */
    pm_pfile icon, icon_small;
    int nshots;
    pm_pshot shots[PM_SHOTS];
} pm_prec;

typedef struct {
    int n;
    pm_prec *v;                     /* malloc'd; pm_present_free */
    pm_pfile bundle;                /* the archive of every icon; url "" when none */
} pm_present;

/* Read the catalogue's JSON, keeping the records of `arch`/`abi` (as the
   catalogue spells them: x86_64/aarch64, v1/v11). 0, or -1 when it is not
   that catalogue or memory runs out (out is then empty). */
int  pm_present_parse(const char *json, size_t len, const char *arch, const char *abi, pm_present *out);
void pm_present_free(pm_present *);
/* The record of `id`: the one with `version` when there is one (*exact 1),
   else any of the id (*exact 0; its pictures are the application's, its
   dates and texts may be another version's), else NULL. */
const pm_prec *pm_present_find(const pm_present *, const char *id, const char *version, int *exact);
/* The day the record became news, and how: 1 the application is new
   (app_first_added), 2 this version is new (updated), 0 no day known. */
int  pm_present_news(const pm_prec *, char day[11]);
/* The order of `n` rows by day, newest first, at most `limit`, rows without
   a day left out; `days[i]` is "" or YYYY-MM-DD. Writes the row indices to
   `order` (room for `n`) and returns how many are to be shown. */
int  pm_present_recent(const char *const *days, int n, int limit, int *order);
/* What the record's gallery is, as one comparable string: the record of a
   fetched gallery, so "is it here" is one comparison. */
void pm_present_gallery_sig(const pm_prec *, char *out, size_t n);
/* 1 when the first bytes of a file of `size` bytes are those of a
   truecolour PNG of at most max_w x max_h within PM_MEDIA_MAXBYTES. */
int  pm_png_ok(const unsigned char *head, size_t n, long size, int max_w, int max_h);
/* 1 when `url` is an https address this layer may fetch. */
int  pm_present_url_ok(const char *url);
/* The CPU and ABI of this PkgManager build, as the catalogue spells them. */
const char *pm_present_arch(void);
const char *pm_present_abi(void);
#endif
