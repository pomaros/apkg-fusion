/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Tomasz Staniak
 *
 * A channel archive rebuilt from the author's own archive.
 *
 * A channel may leave its PKG/1 archives out and say instead, beside its
 * metadata, where each one's content can be found:
 *
 *   upstream/<archive sha256>/upstream.json    the author's archive (URL,
 *                                              size, SHA-256, ZIP or LHA)
 *                                              and, per object, the member
 *                                              that holds its bytes
 *   upstream/<archive sha256>/descriptor.json  the signed archive's members,
 *   upstream/<archive sha256>/signature.json   byte for byte
 *   upstream/<archive sha256>/objects/<sha256> objects no member holds
 *
 * PKG/1 as tools/apkg-build writes it has one byte sequence for one content:
 * descriptor.json, signature.json, then every object once, in digest order.
 * The archive is written again from those parts and the author's archive,
 * and then checked by the caller against the size and SHA-256 the signed
 * channel entry names, as a downloaded archive is. Nothing of this file is
 * trusted: a wrong or tampered part gives an archive with another digest,
 * which is refused. */
#define _POSIX_C_SOURCE 200809L
#include "internal.h"
#include "apkg_client.h"
#include "pkg_container.h"
#include "pkg_fs.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* ZIP members are inflated through fixed buffers, so a ZIP may be as large
 * as an archive apkg 0.8.6 downloads. The LHA reader holds the archive in
 * memory. */
#define UPSTREAM_ZIP_MAX (1024ull * 1024 * 1024)
#define UPSTREAM_LHA_MAX (64ull * 1024 * 1024)
#define UPSTREAM_DOCUMENT_MAX (16u * 1024 * 1024)
#define UPSTREAM_EXTRA_MAX (1024u * 1024)

static apkg_unpack_fn unpacker;
apkg_status apkg_client_unpacker(apkg_unpack_fn fn) {
    unpacker = fn;
    return APKG_OK;
}

/* A member path of the author's archive as the reader writes it below the
 * unpack drawer: relative, '/'-separated, no volume, no "..", no controls. */
static int member_path_valid(const char *p) {
    size_t n = strlen(p);
    if (!n || n > 1024 || *p == '/' || p[n - 1] == '/' || strchr(p, ':') ||
        strchr(p, '\\'))
        return 0;
    for (const char *s = p; *s; s++) {
        if ((unsigned char)*s < 0x20 || *s == 0x7f)
            return 0;
        if ((s == p || s[-1] == '/') && s[0] == '.' &&
            (s[1] == '/' || !s[1] || (s[1] == '.' && (s[2] == '/' || !s[2]))))
            return 0;
        if (s[0] == '/' && s[1] == '/')
            return 0;
    }
    return 1;
}

static int write_all(int fd, const void *bytes, size_t n) {
    const unsigned char *p = bytes;
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return -1;
        p += (size_t)w;
        n -= (size_t)w;
    }
    return 0;
}

/* One part of upstream/<sha>/, from a directory channel or over HTTP. */
static apkg_status part_read(const char *endpoint, int remote, const char *sha,
                             const char *leaf, size_t max,
                             unsigned char **bytes, size_t *size) {
    char member[256], path[AK_PATH];
    *bytes = NULL;
    *size = 0;
    snprintf(member, sizeof member, "upstream/%s/%s", sha, leaf);
    if (remote) {
        apkg_status code = ak_http_path(endpoint, member, path);
        return code ? code : ak_http_get(path, max, -1, bytes, size, NULL);
    }
    if (ak_path(path, endpoint, member))
        return APKG_LIMIT;
    if (ak_read(path, bytes, size, max))
        return errno == ENOENT   ? APKG_NOT_FOUND
               : errno == ENOMEM ? APKG_NOMEM
               : errno == EFBIG  ? APKG_LIMIT
                                 : APKG_IO;
    return APKG_OK;
}

/* Size and SHA-256 of a file, read in fixed chunks. */
static apkg_status file_digest(const char *path, uint64_t *size,
                               unsigned char digest[32],
                               const apkg_observer *observer) {
    unsigned char *buffer = malloc(65536);
    struct pkg_sha256 hash;
    uint64_t total = 0;
    apkg_status code = APKG_OK;
    int fd;
    if (!buffer)
        return APKG_NOMEM;
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        free(buffer);
        return errno == ENOENT ? APKG_NOT_FOUND : APKG_IO;
    }
    pkg_sha256_init(&hash);
    for (;;) {
        ssize_t n = read(fd, buffer, 65536);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0) {
            code = APKG_IO;
            break;
        }
        if (!n)
            break;
        if (ak_cancelled(observer)) {
            code = APKG_CANCELLED;
            break;
        }
        pkg_sha256_update(&hash, buffer, (size_t)n);
        total += (uint64_t)n;
    }
    close(fd);
    free(buffer);
    if (!code) {
        pkg_sha256_final(&hash, digest);
        *size = total;
    }
    return code;
}

typedef struct {
    char sha[65];
    uint64_t size;
    int member; /* token of "member", or -1 for objects/<sha> */
} upstream_object;

/* One PKG/1 member header: name length, name, NUL, size. */
static int member_header(int fd, const char *name, uint64_t size) {
    unsigned char field[4];
    size_t n = strlen(name);
    pkg_be32_put(field, (unsigned long)n);
    if (write_all(fd, field, 4) || write_all(fd, name, n + 1))
        return -1;
    pkg_be32_put(field, (unsigned long)size);
    return write_all(fd, field, 4);
}

/* Copy one object's bytes from `path` to `output`, checking that they are
 * exactly `size` bytes with digest `sha`. */
static apkg_status object_copy(const char *path, int output, uint64_t size,
                               const char *sha, unsigned char *buffer,
                               ak_import_progress *progress,
                               const apkg_observer *observer) {
    struct pkg_sha256 hash;
    unsigned char digest[32];
    char hex[65];
    uint64_t total = 0;
    apkg_status code = APKG_OK;
    int flags = O_RDONLY, fd;
    struct stat st;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    if (pkg_fs_path_is_link(path) != 0)
        return APKG_INTEGRITY;
    fd = open(path, flags);
    if (fd < 0)
        return errno == ENOENT ? APKG_NOT_FOUND : APKG_IO;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        (uint64_t)st.st_size != size) {
        close(fd);
        return APKG_INTEGRITY;
    }
    pkg_sha256_init(&hash);
    for (;;) {
        ssize_t n = read(fd, buffer, 65536);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0) {
            code = APKG_IO;
            break;
        }
        if (!n)
            break;
        if ((uint64_t)n > size - total) {
            code = APKG_INTEGRITY;
            break;
        }
        total += (uint64_t)n;
        pkg_sha256_update(&hash, buffer, (size_t)n);
        if (write_all(output, buffer, (size_t)n)) {
            code = APKG_IO;
            break;
        }
        code = ak_import_tick(progress, (uint64_t)n);
        if (code)
            break;
        if (ak_cancelled(observer)) {
            code = APKG_CANCELLED;
            break;
        }
    }
    close(fd);
    if (!code && total != size)
        code = APKG_INTEGRITY;
    if (!code) {
        pkg_sha256_final(&hash, digest);
        ak_tohex(digest, 32, hex);
        if (strcmp(hex, sha))
            code = APKG_INTEGRITY;
    }
    return code;
}

static int digest_text(const char *s) {
    if (strlen(s) != 64)
        return 0;
    for (; *s; s++)
        if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f')))
            return 0;
    return 1;
}

apkg_status ak_upstream_fetch(apkg_ctx *ctx, const char *endpoint, int remote,
                              const char *directory, const char *sha,
                              uint64_t size, int output,
                              ak_import_progress *progress,
                              const apkg_observer *observer, apkg_error **e) {
    unsigned char *document = NULL, *descriptor = NULL, *signature = NULL,
                  *buffer = NULL, digest[32];
    size_t document_size = 0, descriptor_size = 0, signature_size = 0;
    upstream_object *objects = NULL;
    size_t count = 0;
    ak_json j = {0};
    char url[AK_PATH], format[8], source_sha[65], archive_sha[65],
        author[AK_PATH] = "", unpacked[AK_PATH] = "", path[AK_PATH],
        detail[2 * AK_PATH] = "";
    uint64_t source_size = 0, archive_size = 0, total, have = 0;
    const char *why = "the author's archive could not be read";
    apkg_status code;
    int fd = -1;

    code = part_read(endpoint, remote, sha, "upstream.json",
                     UPSTREAM_DOCUMENT_MAX, &document, &document_size);
    if (code == APKG_NOT_FOUND)
        goto quiet; /* this channel has no author's archive for it */
    if (code)
        goto done;
    code = APKG_INVALID;
    why = "the channel's upstream.json is not readable";
    if (ak_json_parse_within(document, document_size, &j, ctx->memory_max))
        goto done;
    int source = ak_member(&j, 0, "source"), archive = ak_member(&j, 0, "archive"),
        list = ak_member(&j, 0, "objects");
    if (!ak_equal(&j, ak_member(&j, 0, "format"), "apkg-upstream-1") ||
        source < 0 || archive < 0 || list < 0 || j.tokens[list].type != '[' ||
        ak_string(&j, ak_member(&j, source, "url"), url, sizeof url) ||
        ak_string(&j, ak_member(&j, source, "format"), format, sizeof format) ||
        ak_string(&j, ak_member(&j, source, "sha256"), source_sha,
                  sizeof source_sha) ||
        ak_u64(&j, ak_member(&j, source, "size"), &source_size) ||
        ak_string(&j, ak_member(&j, archive, "sha256"), archive_sha,
                  sizeof archive_sha) ||
        ak_u64(&j, ak_member(&j, archive, "size"), &archive_size) ||
        !digest_text(source_sha) || !ak_http_url_open(url))
        goto done;
    if (strcmp(archive_sha, sha) || archive_size != size) {
        code = APKG_INTEGRITY;
        why = "the channel's upstream.json describes another archive";
        goto done;
    }
    if (strcmp(format, "zip") && strcmp(format, "lha")) {
        code = APKG_UNSUPPORTED;
        why = "the author's archive is neither ZIP nor LHA";
        goto done;
    }
    if (source_size > (strcmp(format, "lha") ? UPSTREAM_ZIP_MAX
                                             : UPSTREAM_LHA_MAX)) {
        code = APKG_LIMIT;
        why = "the author's archive is larger than this program reads";
        goto done;
    }
    for (size_t i = (size_t)list + 1; i < j.tokens[list].next;
         i = j.tokens[i].next)
        count++;
    if (count > ctx->memory_max / sizeof *objects) {
        code = APKG_LIMIT;
        goto done;
    }
    objects = calloc(count ? count : 1, sizeof *objects);
    if (!objects) {
        code = APKG_NOMEM;
        goto done;
    }
    count = 0;
    for (size_t i = (size_t)list + 1; i < j.tokens[list].next;
         i = j.tokens[i].next) {
        upstream_object *o = &objects[count];
        char member[1100];
        o->member = ak_member(&j, (int)i, "member");
        if (ak_string(&j, ak_member(&j, (int)i, "sha256"), o->sha,
                      sizeof o->sha) ||
            !digest_text(o->sha) ||
            ak_u64(&j, ak_member(&j, (int)i, "size"), &o->size) ||
            (count && strcmp(objects[count - 1].sha, o->sha) >= 0) ||
            (o->member >= 0 &&
             (ak_string(&j, o->member, member, sizeof member) ||
              !member_path_valid(member))))
            goto done;
        count++;
    }
    if (!unpacker) {
        code = APKG_UNSUPPORTED;
        why = "this program cannot read the author's ZIP or LHA archive";
        goto done;
    }
    code = part_read(endpoint, remote, sha, "descriptor.json", ctx->object_max,
                     &descriptor, &descriptor_size);
    if (!code)
        code = part_read(endpoint, remote, sha, "signature.json",
                         ctx->object_max, &signature, &signature_size);
    if (code) {
        why = "the channel lacks a part of the archive's description";
        goto done;
    }
    /* The archive's length is known before a byte of it is fetched. */
    total = 8 + 4 + 15 + 1 + 4 + descriptor_size + 4 + 14 + 1 + 4 +
            signature_size;
    for (size_t i = 0; i < count; i++)
        total += 4 + 72 + 1 + 4 + objects[i].size;
    if (total != size || total > 2147483647u) {
        code = APKG_INTEGRITY;
        why = "the channel's upstream.json does not add up to the signed "
              "archive";
        goto done;
    }

    /* The author's archive, under a transfer name of the archive cache. */
    {
        unsigned char random[16];
        char id[33], leaf[64];
        ak_import_progress fetching;
        if (pkg_fs_random(random, sizeof random)) {
            code = APKG_IO;
            goto done;
        }
        ak_tohex(random, 16, id);
        snprintf(leaf, sizeof leaf, ".incoming.%s", id);
        if (ak_path(author, directory, leaf)) {
            code = APKG_LIMIT;
            goto done;
        }
        fd = open(author, O_CREAT | O_EXCL | O_WRONLY, 0600);
        if (fd < 0) {
            *author = 0;
            code = APKG_IO;
            goto done;
        }
        if (progress)
            fetching = *progress;
        else
            memset(&fetching, 0, sizeof fetching);
        fetching.total = fetching.completed + source_size;
        fetching.subject = url;
        code = ak_http_get_open(url, source_size, fd, &fetching);
        if (progress) {
            progress->sequence = fetching.sequence;
            progress->last_phase = fetching.last_phase;
            progress->last_ms = fetching.last_ms;
        }
        if (!code && fsync(fd))
            code = APKG_IO;
        if (close(fd) && !code)
            code = APKG_IO;
        fd = -1;
        if (code) {
            snprintf(detail, sizeof detail, "%s", url);
            why = code == APKG_NOT_FOUND
                      ? "the author's archive is no longer at its address"
                      : "the author's archive could not be downloaded";
            if (code == APKG_NOT_FOUND)
                code = APKG_NETWORK;
            goto done;
        }
        code = file_digest(author, &have, digest, observer);
        if (code)
            goto done;
        char hex[65];
        ak_tohex(digest, 32, hex);
        if (have != source_size || strcmp(hex, source_sha)) {
            code = APKG_INTEGRITY;
            snprintf(detail, sizeof detail, "%s", url);
            why = "the author's archive changed since the channel was "
                  "published (its size or SHA-256 differs)";
            goto done;
        }
        snprintf(leaf, sizeof leaf, ".unpack.%s", id);
        if (ak_path(unpacked, directory, leaf)) {
            code = APKG_LIMIT;
            goto done;
        }
        if (mkdir(unpacked, 0700)) {
            *unpacked = 0;
            code = APKG_IO;
            goto done;
        }
        char reason[160] = "";
        if (unpacker(author, unpacked, reason)) {
            code = APKG_INVALID;
            snprintf(detail, sizeof detail, "%s: %s", url, reason);
            why = "the author's archive could not be unpacked";
            goto done;
        }
        unlink(author);
        *author = 0;
    }

    /* The PKG/1 archive itself. */
    buffer = malloc(65536);
    if (!buffer) {
        code = APKG_NOMEM;
        goto done;
    }
    {
        unsigned char head[8] = {'P', 'K', 'G', 1};
        pkg_be32_put(head + 4, (unsigned long)total);
        if (write_all(output, head, 8) ||
            member_header(output, "descriptor.json", descriptor_size) ||
            write_all(output, descriptor, descriptor_size) ||
            member_header(output, "signature.json", signature_size) ||
            write_all(output, signature, signature_size)) {
            code = APKG_IO;
            goto done;
        }
        code = ak_import_tick(progress, 8 + 24 + descriptor_size + 23 +
                                            signature_size);
        if (code)
            goto done;
    }
    for (size_t i = 0; i < count; i++) {
        upstream_object *o = &objects[i];
        char name[80], member[1100];
        snprintf(name, sizeof name, "objects/%s", o->sha);
        if (member_header(output, name, o->size)) {
            code = APKG_IO;
            goto done;
        }
        if (o->member >= 0) {
            ak_string(&j, o->member, member, sizeof member);
            if (ak_path(path, unpacked, member)) {
                code = APKG_LIMIT;
                goto done;
            }
            code = object_copy(path, output, o->size, o->sha, buffer,
                               progress, observer);
            if (code) {
                snprintf(detail, sizeof detail, "%s: %s", url, member);
                why = code == APKG_NOT_FOUND
                          ? "the author's archive lacks a file of the "
                            "published build"
                          : "a file of the author's archive differs from the "
                            "published build";
                if (code == APKG_NOT_FOUND)
                    code = APKG_INTEGRITY;
                goto done;
            }
        } else {
            unsigned char *extra = NULL;
            size_t extra_size = 0;
            char leaf[80], hex[65];
            struct pkg_sha256 hash;
            snprintf(leaf, sizeof leaf, "objects/%s", o->sha);
            code = part_read(endpoint, remote, sha, leaf, UPSTREAM_EXTRA_MAX,
                             &extra, &extra_size);
            if (!code) {
                pkg_sha256_init(&hash);
                pkg_sha256_update(&hash, extra, extra_size);
                pkg_sha256_final(&hash, digest);
                ak_tohex(digest, 32, hex);
                if (extra_size != o->size || strcmp(hex, o->sha))
                    code = APKG_INTEGRITY;
                else if (write_all(output, extra, extra_size))
                    code = APKG_IO;
                else
                    code = ak_import_tick(progress, extra_size);
            }
            free(extra);
            if (code) {
                snprintf(detail, sizeof detail, "upstream/%s/%s", sha, leaf);
                why = "the channel lacks a file of the published build";
                goto done;
            }
        }
    }
    code = APKG_OK;
    why = NULL;
done:
    if (code && why && e && !*e)
        ak_fail(e, code, why, *detail ? detail : endpoint);
quiet:
    if (fd >= 0)
        close(fd);
    if (*author)
        unlink(author);
    if (*unpacked)
        ak_remove_tree(unpacked);
    free(buffer);
    free(objects);
    free(document);
    free(descriptor);
    free(signature);
    ak_json_free(&j);
    return code;
}
