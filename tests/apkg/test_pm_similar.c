/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 John Knipper
 * PkgManager's similar-projects job on the host: the request as the worker
 * makes it, and the packed answer as the window reads it.
 *
 *   test_pm_similar                 the reader and the host name, alone
 *   test_pm_similar SERVICE WORDS   one request; prints what the window gets
 */
#include "apkg_client.h"
#include "job.h"
#include "pm_similar.h"
#include <assert.h>
#include <proto/exec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int allocations;
void *AllocVec(size_t n, unsigned flags) {
    void *p = (flags & MEMF_CLEAR) ? calloc(1, n) : malloc(n);
    if (p) allocations++;
    return p;
}
void FreeVec(void *p) {
    if (p) { allocations--; free(p); }
}

static void host_is(const char *service, const char *want) {
    char host[80];
    pm_similar_host(service, host, sizeof host);
    if (strcmp(host, want)) { fprintf(stderr, "host of %s: %s, not %s\n", service ? service : "(null)", host, want); exit(1); }
}

static void reader(void) {
    char good[] = "2 7\n89\tone/a\taros\tfirst\thttps://example.org/a\n-1\tb\t\t\t\n";
    char cut[] = "1 0\n50\tname\taros\n";
    char none[] = "nothing";
    char empty[] = "0 0\n";
    char tiny[4];
    size_t count = 9, more = 9;
    char *at = NULL;
    pm_similar_row r;
    assert(pm_similar_open(good, &count, &more, &at) && count == 2 && more == 7);
    assert(pm_similar_next(&at, &r) && r.score == 89 && !strcmp(r.name, "one/a") && !strcmp(r.platforms, "aros"));
    assert(!strcmp(r.description, "first") && !strcmp(r.url, "https://example.org/a"));
    assert(pm_similar_next(&at, &r) && r.score == -1 && !strcmp(r.name, "b") && !r.platforms[0] && !r.description[0] && !r.url[0]);
    assert(!pm_similar_next(&at, &r));
    /* A row without its five fields ends the list; text that is no answer
       is refused. */
    assert(pm_similar_open(cut, &count, &more, &at) && count == 1 && !pm_similar_next(&at, &r));
    assert(!pm_similar_open(none, &count, &more, &at) && !pm_similar_open(NULL, &count, &more, &at));
    assert(pm_similar_open(empty, &count, &more, &at) && count == 0 && more == 0 && !pm_similar_next(&at, &r));
    host_is("https://amigadex.com/api/check?description={searchTerms}", "amigadex.com");
    host_is("http://127.0.0.1:8080/find/{searchTerms}", "127.0.0.1:8080");
    host_is("https://user:secret@index.example?q={searchTerms}", "index.example");
    host_is("index.example/{searchTerms}", "");
    host_is("https://", "");
    host_is(NULL, "");
    pm_similar_host("https://a-very-long-name.example/x", tiny, sizeof tiny);
    assert(!strcmp(tiny, "a-v"));
}

int main(int argc, char **argv) {
    static job j;
    static pm_msg final;
    pkg_err e;
    pkg_status st;
    size_t count = 0, more = 0;
    char *at = NULL;
    pm_similar_row r;
    if (argc == 1) { reader(); puts("ok"); return 0; }
    if (argc != 3 || strlen(argv[1]) >= sizeof j.index_url || strlen(argv[2]) >= sizeof j.common_package) return 2;
    strcpy(j.index_url, argv[1]);
    strcpy(j.common_package, argv[2]);
    j.kind = JOB_SIMILAR;
    j.done = &final;
    memset(&e, 0xff, sizeof e);
    st = pm_similar_job(&j, &e);
    printf("status %d\n", final.common_status);
    assert((st == PKG_OK) == (final.common_status == APKG_OK) && e.status == st);
    if (st != PKG_OK) {
        assert(!final.common_record && allocations == 0 && e.summary[0]);
        printf("refused %s%s%s\n", e.summary, e.subject[0] ? ": " : "", e.subject);
        return 0;
    }
    assert(final.common_record && allocations == 1);
    assert(pm_similar_open(final.common_record, &count, &more, &at));
    printf("rows %lu more %lu\n", (unsigned long)count, (unsigned long)more);
    while (pm_similar_next(&at, &r)) {
        printf("%d|%s|%s|%s|%s\n", r.score, r.name, r.platforms, r.description, r.url);
        assert(count-- > 0);
    }
    assert(count == 0);
    FreeVec(final.common_record);
    assert(allocations == 0);
    return 0;
}
