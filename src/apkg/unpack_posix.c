/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Tomasz Staniak
 *
 * The two helpers of arospkg's util.c that its ZIP and LHA readers use, for
 * a program that does not link the rest of util.c (AROS DOS calls): the
 * apkg command. PkgManager links util.c itself instead. */
#define _POSIX_C_SOURCE 200809L
#include "../../components/arospkg/src/libpkg/util.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

int u_join(char *out, size_t n, const char *a, const char *b) {
    size_t la = strlen(a);
    int w;
    if (la && (a[la - 1] == '/' || a[la - 1] == ':'))
        w = snprintf(out, n, "%s%s", a, b);
    else
        w = snprintf(out, n, "%s/%s", a, b);
    return (w < 0 || (size_t)w >= n) ? -1 : 0;
}
int u_mkdir(const char *path) {
    mkdir(path, 0700);
    return 0;
}
