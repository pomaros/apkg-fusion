/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 John Knipper */
/* Similar projects (pm_similar.h): the worker's request and the packed
 * answer it hands to the window. */
#include "pm_similar.h"
#include "job.h"
#include "apkg_client.h"
#include <proto/exec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The packed answer is text: "COUNT MORE", then one line per row with its
   five fields between tabs. The engine gives every field as one line of
   printable ASCII, so a tab or a line end is never part of one; a field
   that held one anyway is written without it. */
static size_t field_size(const char *s)
{
    return s ? strlen(s) : 0;
}

static char *field_put(char *at, const char *s)
{
    for (; s && *s; s++) *at++ = (unsigned char)*s < 32 || *s == 127 ? ' ' : *s;
    return at;
}

static char *pack(const apkg_discovery *d)
{
    size_t n = apkg_discovery_count(d), i, size = 64;
    char *text, *at;
    for (i = 0; i < n; i++) {
        const apkg_discovery_row *r = apkg_discovery_at(d, i);
        size += 16 + field_size(r->name) + field_size(r->platforms) + field_size(r->description) + field_size(r->url) + 5;
    }
    if (!(text = AllocVec(size, MEMF_ANY))) return NULL;
    at = text + sprintf(text, "%lu %lu\n", (unsigned long)n, (unsigned long)apkg_discovery_more(d));
    for (i = 0; i < n; i++) {
        const apkg_discovery_row *r = apkg_discovery_at(d, i);
        at += sprintf(at, "%d\t", r->score < 0 || r->score > 100 ? -1 : r->score);
        at = field_put(at, r->name); *at++ = '\t';
        at = field_put(at, r->platforms); *at++ = '\t';
        at = field_put(at, r->description); *at++ = '\t';
        at = field_put(at, r->url); *at++ = '\n';
    }
    *at = 0;
    return text;
}

pkg_status pm_similar_job(void *arg, pkg_err *e)
{
    job *j = arg;
    apkg_discovery *d = NULL;
    apkg_error *detail = NULL;
    apkg_status st = apkg_client_discover(j->index_url, j->common_package, &d, &detail);
    memset(e, 0, sizeof *e);
    if (st == APKG_OK && !(j->done->common_record = pack(d))) {
        st = APKG_NOMEM;
        snprintf(e->summary, sizeof e->summary, "out of memory");
    } else if (st != APKG_OK) {
        /* As the Shell prints it, MESSAGE: SUBJECT, in two fields. */
        const apkg_error_view *v = detail ? apkg_error_get(detail) : NULL;
        if (v) {
            snprintf(e->summary, sizeof e->summary, "%.*s", (int)v->message.size, v->message.data ? v->message.data : "");
            snprintf(e->subject, sizeof e->subject, "%.*s", (int)v->subject.size, v->subject.data ? v->subject.data : "");
        } else snprintf(e->summary, sizeof e->summary, "the project index could not be asked (status %d)", (int)st);
    }
    apkg_error_free(detail);
    apkg_discovery_free(d);
    j->done->common_status = st;
    e->status = st == APKG_OK ? PKG_OK : st == APKG_NOMEM ? PKG_E_NOMEM : PKG_E_IO;
    return e->status;
}

int pm_similar_open(char *packed, size_t *count, size_t *more, char **cursor)
{
    unsigned long n = 0, m = 0;
    char *end = packed ? strchr(packed, '\n') : NULL;
    if (!end || sscanf(packed, "%lu %lu", &n, &m) != 2) return 0;
    *count = n;
    *more = m;
    *cursor = end + 1;
    return 1;
}

int pm_similar_next(char **cursor, pm_similar_row *row)
{
    char *part[5], *p = *cursor, *end;
    int i;
    if (!p || !*p || !(end = strchr(p, '\n'))) return 0;
    *end = 0;
    for (i = 0; i < 5; i++) {
        part[i] = p;
        if (i < 4) {
            if (!(p = strchr(p, '\t'))) return 0;
            *p++ = 0;
        }
    }
    row->score = atoi(part[0]);
    if (row->score < 0 || row->score > 100) row->score = -1;
    row->name = part[1];
    row->platforms = part[2];
    row->description = part[3];
    row->url = part[4];
    *cursor = end + 1;
    return 1;
}

void pm_similar_host(const char *service, char *out, size_t n)
{
    const char *p = service ? strstr(service, "://") : NULL, *end, *at;
    if (n) out[0] = 0;
    if (!p || !n) return;
    p += 3;
    end = p + strcspn(p, "/?#");
    for (at = p; at < end; at++) if (*at == '@') p = at + 1;
    if (end > p) snprintf(out, n, "%.*s", (int)(end - p), p);
}
