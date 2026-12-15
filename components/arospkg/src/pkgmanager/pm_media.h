/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Tomasz Staniak <https://tomaszstaniak.com>
 *
 * PkgManager's copy of the catalogue's presentation layer (pm_present.h):
 * the catalogue file, the archive of every application's icon, and the
 * screenshots of an application once its page was opened. Kept in a drawer
 * of its own beside the package root (ROOT.pkgmanager), never in the root
 * or in the engine's files. Each picture is fetched with the size and
 * SHA-256 the catalogue states for it; the catalogue file itself carries no
 * signature and decides nothing. Every call may fail, and the window then
 * shows text without pictures. */
#ifndef PM_MEDIA_H
#define PM_MEDIA_H
#include "pm_present.h"
#include "../libpkg/pkg.h"

#define PM_CATALOGUE_URL "https://raw.githubusercontent.com/tomaszstaniak/arospkg-index/main/index-v3.json"
/* How old the copy may grow before PkgManager fetches it again by itself. */
#define PM_CATALOGUE_DAYS 7

void pm_media_dir(const char *root, const char *id, char *out, size_t n);
/* The kept catalogue, read for this system's CPU and ABI. 0, or -1 when
   there is none that can be read (out is then empty). */
int  pm_media_load(const char *root, pm_present *out);
/* Seconds since the kept catalogue was fetched, or -1 when there is none. */
long long pm_media_age(const char *root, long long now);

typedef struct {
    char icon[PKG_MAXPATH];         /* "" when there is none that can be shown */
    int  nshots;
    char shot[PM_SHOTS][PKG_MAXPATH];
    char caption[PM_SHOTS][124];
    int  due;                       /* the record has a gallery that is not here */
} pm_media_files;

/* What the drawer holds for `id`, checked; no network. `r` (may be NULL)
   says whether the record's gallery is the one here. */
void pm_media_get(const char *root, const char *id, const pm_prec *r, pm_media_files *m);
/* The small icon of `id` for a list row: 1 and its path, or 0. */
int  pm_media_icon_small(const char *root, const char *id, char *out, size_t n);

/* The jobs, run by the worker (job.run): JOB_PRESENT_FETCH fetches the
   catalogue (job.index_url) and the archive of icons when it changed;
   JOB_PRESENT_GALLERY the screenshots of job.id, version job.common_pool.
   The job's cancel flag is read between files. */
pkg_status pm_media_job(void *job, pkg_err *e);
#endif
