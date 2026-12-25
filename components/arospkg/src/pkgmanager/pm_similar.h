/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 John Knipper */
/* Similar projects: the window asks a project index which projects resemble
 * some words (apkg_client_discover, as apkg discover does) and lists what it
 * answers, each with the address of its page.
 *
 * The index is not built in. It is the URL template of the APKG_DISCOVER
 * variable, holding {searchTerms} where the words go; without one nothing is
 * sent. The answer is unsigned text about projects: nothing in it is
 * installed, trusted or compared with the catalogue.
 *
 * The request is made by the worker, like every transfer of this program:
 * the network belongs to the task that opened it. */
#ifndef PM_SIMILAR_H
#define PM_SIMILAR_H

#include "../libpkg/pkg.h"
#include <stddef.h>

/* The words sent are at most this long (the engine refuses more). */
#define PM_SIMILAR_WORDS 400

/* One project of the answer. Every text is one line of printable ASCII, as
   the engine gives it; url is empty when the index gave none that can be
   opened. score is 0..100, or -1 when the index gave none. */
typedef struct {
    int score;
    const char *name, *platforms, *description, *url;
} pm_similar_row;

/* The worker's job (job.run): the template is job.index_url, the words are
   job.common_package. The answer goes to the window packed in
   done->common_record, one AllocVec the window frees; done->common_status
   is the engine's status. */
pkg_status pm_similar_job(void *job, pkg_err *e);

/* Reading a packed answer, which is changed while it is read. pm_similar_open
   gives how many rows follow and how many more the index had; 0 when the
   text is not a packed answer. pm_similar_next gives the next row, 0 after
   the last. */
int pm_similar_open(char *packed, size_t *count, size_t *more, char **cursor);
int pm_similar_next(char **cursor, pm_similar_row *row);

/* The host of a template, for telling the user where the words go: what
   stands between "://" and the next '/', '?' or '#', without user
   information. Empty when the template has no such part. */
void pm_similar_host(const char *service, char *out, size_t n);

#endif
