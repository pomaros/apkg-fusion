/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 John Knipper
 *
 * The signed descriptor is the manifest. Each member follows its exact
 * inventory entry, including directories and repeated file contents. */
#include "apkg_client.h"
#include "internal.h"
#include "pkg_fs.h"
#include <string.h>
#include <strings.h>

static apkg_zip_reader reader;
void apkg_client_zip_reader(apkg_zip_reader fn) { reader = fn; }

typedef struct {
    apkg_ctx *ctx;
    apkg_bytes approved;
    unsigned char *descriptor;
    size_t length, next, end;
    apkg_package *package;
    ak_json retained;
    const ak_json *json;
    ak_import_progress progress;
    apkg_error **error;
    apkg_status code;
} zip_import;

static apkg_status metadata(zip_import *z, const char *name, unsigned size,
                            apkg_zip_read_fn pull, void *input) {
    int first = !z->descriptor;
    if (strcmp(name, first ? ".apkg/descriptor.json" : ".apkg/signature.json"))
        return APKG_INVALID;
    if (!size || size > ak_object_limit(z->ctx) || (!first && size > 16384))
        return APKG_LIMIT;
    unsigned char *data = malloc(size);
    if (!data)
        return APKG_NOMEM;
    if (pull(input, data, size)) {
        free(data);
        return APKG_INTEGRITY;
    }
    if (first) {
        z->descriptor = data;
        z->length = size;
        return APKG_OK;
    }
    apkg_bytes d = {z->descriptor, z->length}, sig = {data, size};
    apkg_status code;
    if (z->approved.data) {
        /* Pending roots cannot admit new packages. Only the exact descriptor
         * already in the journal can supply objects for offline recovery. */
        unsigned char key[32];
        apkg_digest hash;
        code = d.size != z->approved.size || memcmp(d.data, z->approved.data, d.size)
                   ? APKG_INTEGRITY
                   : ak_signature_check(d, sig, "descriptor", key, &hash);
        if (!code && ak_json_parse_within(d.data, d.size, &z->retained,
                                          z->ctx->memory_max))
            code = APKG_INVALID;
        z->json = &z->retained;
    } else {
        code = apkg_package_read(z->ctx, d, sig, &z->package, z->error);
        if (!code)
            z->json = &z->package->json;
    }
    free(data);
    if (code)
        return code;
    const ak_json *j = z->json;
    int arr = ak_member(j, ak_member(j, 0, "body"), "files");
    if (arr < 0 || j->tokens[arr].type != '[')
        return APKG_INVALID;
    z->next = (size_t)arr + 1;
    z->end = j->tokens[arr].next;
    for (size_t i = z->next; i < z->end; i = j->tokens[i].next) {
        uint64_t n;
        if (ak_equal(j, ak_member(j, (int)i, "type"), "directory"))
            continue;
        if (ak_u64(j, ak_member(j, (int)i, "size"), &n) ||
            n > AK_TREE_MAX - z->progress.total)
            return APKG_LIMIT;
        z->progress.total += n;
    }
    return ak_import_tick(&z->progress, 0);
}

static apkg_status payload(zip_import *z, const char *name, unsigned size,
                           unsigned mode, apkg_zip_read_fn pull, void *input) {
    char path[1025], sha[65];
    uint64_t expected, permissions;
    const ak_json *j = z->json;
    int i = (int)z->next;
    if (z->next >= z->end ||
        ak_string(j, ak_member(j, i, "path"), path, sizeof path) ||
        ak_u64(j, ak_member(j, i, "mode"), &permissions) ||
        (mode & 07777u) != permissions ||
        !strcasecmp(path, ".apkg") || !strncasecmp(path, ".apkg/", 6))
        return APKG_INVALID;
    z->next = j->tokens[i].next;
    if (ak_equal(j, ak_member(j, i, "type"), "directory")) {
        size_t n = strlen(path);
        return !size && strlen(name) == n + 1 && name[n] == '/' &&
               !memcmp(path, name, n) ? APKG_OK : APKG_INTEGRITY;
    }
    if (strcmp(name, path) ||
        ak_string(j, ak_member(j, i, "blob"), sha, sizeof sha) ||
        ak_u64(j, ak_member(j, i, "size"), &expected) || expected != size)
        return APKG_INTEGRITY;
    return ak_blob_stream(z->ctx, sha, expected, pull, input, &z->progress);
}

static int visit(void *user, const char *name, unsigned size, unsigned mode,
                 apkg_zip_read_fn pull, void *input) {
    zip_import *z = user;
    if (ak_cancelled(z->progress.observer))
        z->code = APKG_CANCELLED;
    else if (!z->json)
        z->code = metadata(z, name, size, pull, input);
    else
        z->code = payload(z, name, size, mode, pull, input);
    return z->code != APKG_OK;
}

apkg_status ak_signed_zip(apkg_ctx *c, int fd, unsigned size, const char *path,
                          const apkg_observer *observer, apkg_bytes approved,
                          apkg_package **out, apkg_error **e) {
    zip_import z = {0};
    if (!reader)
        return APKG_UNSUPPORTED;
    z.ctx = c;
    z.approved = approved;
    z.progress.subject = path;
    z.progress.observer = observer;
    z.error = e;
    if (observer && pkg_fs_random(z.progress.operation_id.bytes, 16))
        return APKG_IO;
    int failed = reader(fd, size, visit, &z);
    if (!z.code && (failed || !z.json || z.next != z.end))
        z.code = APKG_INTEGRITY;
    if (!z.code && out) {
        *out = z.package;
        z.package = NULL;
    }
    apkg_package_free(z.package);
    ak_json_free(&z.retained);
    free(z.descriptor);
    return z.code;
}
