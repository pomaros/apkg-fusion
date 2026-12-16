/* Minimal ZIP reader: stored and deflated entries, which is everything the
 * AROS Archives uploads use.
 *
 * Validation happens before anything is written, and the AROS-specific rule is
 * the one a Unix-shaped check misses: a ':' ANYWHERE in a member path makes it
 * an absolute path, because "LIBS:foo" names a volume. Section 2 requires that
 * rejection explicitly.
 */
#include "zip.h"
#include "util.h"
#include <zlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned rd32(const unsigned char *p)
{ return (unsigned)p[0] | (unsigned)p[1]<<8 | (unsigned)p[2]<<16 | (unsigned)p[3]<<24; }
static unsigned rd16(const unsigned char *p)
{ return (unsigned)p[0] | (unsigned)p[1]<<8; }

static int unsafe_name(const char *n)
{
    const char *p;
    if (!*n) return 1;
    if (*n == '/' || *n == '\\') return 1;      /* absolute, POSIX style   */
    if (strchr(n, ':')) return 1;               /* absolute, AROS style    */
    for (p = n; *p; p++) {
        if (p[0] == '.' && p[1] == '.' &&
            (p[2] == '/' || p[2] == 0) && (p == n || p[-1] == '/'))
            return 1;                           /* .. escaping the root    */
        if ((unsigned char)*p < 0x20) return 1;
    }
    return 0;
}

/* Make every parent directory of a relative path under `dest`. */
static void mk_parents(const char *dest, const char *rel)
{
    char buf[512], full[512];
    size_t i;
    strncpy(buf, rel, sizeof buf - 1); buf[sizeof buf - 1] = 0;
    for (i = 0; buf[i]; i++)
        if (buf[i] == '/') {
            buf[i] = 0;
            u_join(full, sizeof full, dest, buf);
            u_mkdir(full);
            buf[i] = '/';
        }
}

/* Write one member to `full`, CHUNK bytes at a time: a member costs two fixed
 * buffers of memory whatever its size. Exactly `usz` bytes are written or the
 * member is refused -- more output than the directory declares, less, a short
 * read or a CRC-32 that does not match -- so the size limits checked in pass 1
 * hold for what reaches the disk, not only for what the archive claims. */
/* Static: AROS stacks are small, and one extraction runs at a time. */
#define CHUNK 65536
static int write_member(FILE *f, unsigned method, unsigned csz, unsigned usz, unsigned crc,
                        const char *name, const char *full, char why[160])
{
    static unsigned char in[CHUNK], outb[CHUNK];
    unsigned long left = csz, written = 0, sum = crc32(0L, Z_NULL, 0);
    FILE *o;
    z_stream z;
    int zr = Z_OK, rc = -1;

    if (method != 0 && method != 8) {
        snprintf(why, 160, "unsupported compression %u in %.100s", method, name); return -1;
    }
    if (!(o = fopen(full, "wb"))) { snprintf(why, 160, "cannot write %.100s", full); return -1; }
    memset(&z, 0, sizeof z);
    if (method == 8 && inflateInit2(&z, -15) != Z_OK) {
        fclose(o); snprintf(why, 160, "inflateInit failed"); return -1;
    }
    while (left > 0 || (method == 8 && zr != Z_STREAM_END)) {
        size_t n = left > CHUNK ? CHUNK : left, got = 0;
        if (n && (got = fread(in, 1, n, f)) != n) { snprintf(why, 160, "short read in %.100s", name); goto done; }
        left -= (unsigned long)got;
        if (method == 0) {
            if (fwrite(in, 1, got, o) != got) { snprintf(why, 160, "write failed: %.100s", full); goto done; }
            sum = crc32(sum, in, (uInt)got);
            written += got;
            continue;
        }
        z.next_in = in; z.avail_in = (uInt)got;
        do {
            size_t have;
            z.next_out = outb; z.avail_out = CHUNK;
            zr = inflate(&z, Z_NO_FLUSH);
            if (zr != Z_OK && zr != Z_STREAM_END && !(zr == Z_BUF_ERROR && left > 0)) {
                snprintf(why, 160, "inflate failed for %.100s", name); goto done;
            }
            have = CHUNK - z.avail_out;
            if (written + have > usz) { snprintf(why, 160, "member larger than declared: %.100s", name); goto done; }
            if (have && fwrite(outb, 1, have, o) != have) { snprintf(why, 160, "write failed: %.100s", full); goto done; }
            sum = crc32(sum, outb, (uInt)have);
            written += have;
        } while (z.avail_out == 0 && zr != Z_STREAM_END);
        if (zr != Z_STREAM_END && left == 0 && z.avail_in == 0) {
            snprintf(why, 160, "inflate failed for %.100s", name); goto done;
        }
    }
    if (written != usz) { snprintf(why, 160, "member size differs from the directory: %.100s", name); goto done; }
    if (sum != crc) { snprintf(why, 160, "CRC mismatch in %.100s", name); goto done; }
    rc = 0;
done:
    if (method == 8) inflateEnd(&z);
    if (fclose(o) != 0 && rc == 0) { snprintf(why, 160, "close failed: %.100s", full); rc = -1; }
    return rc;
}

/* `only`, when set, extracts that single member -- matched by its full name
 * inside the archive -- to the file path `dest`, and fails if it is absent. The
 * drawer icon is the reason: it sits BESIDE the program's directory in the
 * archive, so the ordinary strip-to-subdir extraction never sees it. Every
 * member is still validated first, so an archive with one unsafe path is
 * rejected whichever member was asked for. */
static int extract(const char *archive, const char *dest, const char *strip,
                   const char *only, long max_file, long max_total,
                   zip_cb cb, void *user, char why[160]);

int zip_extract(const char *archive, const char *dest, const char *strip,
                long max_file, long max_total,
                zip_cb cb, void *user, char why[160])
{
    return extract(archive, dest, strip, NULL, max_file, max_total, cb, user, why);
}

int zip_extract_member(const char *archive, const char *member,
                       const char *dest_file, long max_file, char why[160])
{
    return extract(archive, dest_file, "", member, max_file, 0, NULL, NULL, why);
}

static int extract(const char *archive, const char *dest, const char *strip,
                   const char *only, long max_file, long max_total,
                   zip_cb cb, void *user, char why[160])
{
    int found = 0;
    FILE *f = fopen(archive, "rb");
    unsigned char *cd = NULL, eocd[22];
    long size, i, total = 0;
    unsigned n_ent, cd_size, cd_off, k;
    size_t striplen = strip ? strlen(strip) : 0;
    int rc = -1;

    why[0] = 0;
    if (!f) { snprintf(why, 160, "cannot open %.100s", archive); return -1; }
    fseek(f, 0, SEEK_END); size = ftell(f);

    /* End of central directory: no ZIP comment is assumed, then a short scan. */
    for (i = size - 22; i >= 0 && i > size - 22 - 65536; i--) {
        fseek(f, i, SEEK_SET);
        if (fread(eocd, 1, 22, f) != 22) continue;
        if (rd32(eocd) == 0x06054b50) break;
    }
    if (i < 0) { snprintf(why, 160, "not a zip file (no end record)"); goto out; }

    n_ent   = rd16(eocd + 10);
    cd_size = rd32(eocd + 12);
    cd_off  = rd32(eocd + 16);
    cd = (unsigned char *)malloc(cd_size);
    if (!cd) { snprintf(why, 160, "out of memory"); goto out; }
    fseek(f, (long)cd_off, SEEK_SET);
    if (fread(cd, 1, cd_size, f) != cd_size) { snprintf(why, 160, "short central directory"); goto out; }

    /* Pass 1: validate every member before a single byte is written. One bad
       entry rejects the whole archive, as section 2 requires. */
    {
        unsigned off = 0;
        for (k = 0; k < n_ent && off + 46 <= cd_size; k++) {
            unsigned nlen = rd16(cd + off + 28), elen = rd16(cd + off + 30),
                     clen = rd16(cd + off + 32), usz = rd32(cd + off + 24);
            char name[512];
            if (rd32(cd + off) != 0x02014b50) { snprintf(why, 160, "bad directory entry %u", k); goto out; }
            if (nlen >= sizeof name) { snprintf(why, 160, "member name too long"); goto out; }
            memcpy(name, cd + off + 46, nlen); name[nlen] = 0;
            if (unsafe_name(name)) { snprintf(why, 160, "unsafe member path: %.100s", name); goto out; }
            /* Every member's PATH is checked whatever is being extracted, but
               a size limit only means something for what is actually written.
               Applying the single-member limit to the whole archive refused
               every package with any file over it -- five of the first thirty
               candidates, on AROS One, 2026-09-19. */
            if (only && strcmp(name, only) != 0) { off += 46 + nlen + elen + clen; continue; }
            if (max_file > 0 && (long)usz > max_file) {
                snprintf(why, 160, "member over size limit: %.100s", name); goto out;
            }
            if (rd16(cd + off + 10) == 0 && rd32(cd + off + 20) != usz) {
                snprintf(why, 160, "stored member with a bad size: %.100s", name); goto out;
            }
            total += (long)usz;
            if (max_total > 0 && total > max_total) {
                snprintf(why, 160, "archive over total size limit"); goto out;
            }
            off += 46 + nlen + elen + clen;
        }
    }

    /* Pass 2: extract. */
    {
        unsigned off = 0;
        for (k = 0; k < n_ent && off + 46 <= cd_size; k++) {
            unsigned nlen = rd16(cd + off + 28), elen = rd16(cd + off + 30),
                     clen = rd16(cd + off + 32);
            unsigned method = rd16(cd + off + 10), csz = rd32(cd + off + 20),
                     usz = rd32(cd + off + 24), lho = rd32(cd + off + 42),
                     crc = rd32(cd + off + 16);
            char name[512], rel[512], full[512];
            unsigned char lh[30];
            const char *use;

            memcpy(name, cd + off + 46, nlen); name[nlen] = 0;
            off += 46 + nlen + elen + clen;

            if (only) {
                if (strcmp(name, only) != 0) continue;
                found = 1;
                strncpy(rel, name, sizeof rel - 1); rel[sizeof rel - 1] = 0;
                strncpy(full, dest, sizeof full - 1); full[sizeof full - 1] = 0;
                goto extract_one;
            }
            use = name;
            if (striplen && strncmp(name, strip, striplen) == 0 && name[striplen] == '/')
                use = name + striplen + 1;
            else if (striplen)
                continue;                      /* outside the chosen subdir */
            if (!*use) continue;

            strncpy(rel, use, sizeof rel - 1); rel[sizeof rel - 1] = 0;
            /* A cut-off path would write the member under another name. */
            if (u_join(full, sizeof full, dest, rel) != 0) {
                snprintf(why, 160, "member path too long: %.100s", name); goto out;
            }

            if (rel[strlen(rel) - 1] == '/') { /* a directory entry */
                char d[512];
                strncpy(d, rel, sizeof d - 1); d[sizeof d - 1] = 0;
                d[strlen(d) - 1] = 0;
                mk_parents(dest, rel);
                u_join(full, sizeof full, dest, d);
                u_mkdir(full);
                continue;
            }
            mk_parents(dest, rel);
extract_one:
            fseek(f, (long)lho, SEEK_SET);
            if (fread(lh, 1, 30, f) != 30 || rd32(lh) != 0x04034b50) {
                snprintf(why, 160, "bad local header for %.100s", name); goto out;
            }
            fseek(f, (long)(lho + 30 + rd16(lh + 26) + rd16(lh + 28)), SEEK_SET);

            if (write_member(f, method, csz, usz, crc, name, full, why) != 0) goto out;
            if (cb && cb(rel, full, user) != 0) { snprintf(why, 160, "aborted at %.100s", rel); goto out; }
        }
    }
    if (only && !found) { snprintf(why, 160, "no member %.100s in the archive", only); goto out; }
    rc = 0;
out:
    free(cd);
    fclose(f);
    return rc;
}

/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 John Knipper
 *
 * Ordered ZIP32 profile for signed packages. The caller consumes a member
 * directly into its verified object store. No archive name becomes an OS
 * path. A single open file supplies both headers and all payload bytes. */
#include <unistd.h>
#include <errno.h>

typedef struct {
    int fd, deflated, finished;
    unsigned compressed, remaining;
    unsigned long crc;
    unsigned char input[CHUNK];
    z_stream z;
} zip_input;

static int read_exact(int fd, void *data, size_t n)
{
    unsigned char *p = data;
    while (n) {
        ssize_t got = read(fd, p, n);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return -1;
        p += got;
        n -= (size_t)got;
    }
    return 0;
}

/* Return exactly n bytes. Even when the last output buffer fills exactly,
 * finish the stream and reject excess or unused compressed bytes. */
static int read_part(void *opaque, unsigned char *out, size_t n)
{
    zip_input *s = opaque;
    unsigned char extra;
    if (n > s->remaining || n > 0x7fffffffu) return -1;
    s->remaining -= (unsigned)n;
    if (!s->deflated) {
        if (read_exact(s->fd, out, n)) return -1;
    } else {
        z_stream *z = &s->z;
        z->next_out = out;
        z->avail_out = (uInt)n;
        while (z->avail_out || (!s->remaining && !s->finished)) {
            int end_check = !z->avail_out;
            int rc;
            if (s->finished) return -1;
            if (!z->avail_in && s->compressed) {
                unsigned take = s->compressed > CHUNK ? CHUNK : s->compressed;
                if (read_exact(s->fd, s->input, take)) return -1;
                z->next_in = s->input;
                z->avail_in = take;
                s->compressed -= take;
            }
            if (end_check) { z->next_out = &extra; z->avail_out = 1; }
            rc = inflate(z, Z_NO_FLUSH);
            if (end_check) {
                if (!z->avail_out) return -1;
                z->avail_out = 0;
            }
            if (rc == Z_STREAM_END) {
                if (z->avail_out || s->remaining || s->compressed || z->avail_in) return -1;
                s->finished = 1;
            } else if (rc != Z_OK) return -1;
        }
    }
    if (n) s->crc = crc32(s->crc, out, (uInt)n);
    return 0;
}

int zip_visit_signed(int fd, unsigned size, zip_visitor visit, void *user)
{
    unsigned char end[22], cd[46], local[30];
    char name[1025], other[1025];
    unsigned count, cd_at, payload = 0, total = 0, k;
    zip_input *s;
    int result = -1;
    if (size < 22 || size > 0x7fffffffu ||
        lseek(fd, size - 22, SEEK_SET) < 0 || read_exact(fd, end, sizeof end) ||
        rd32(end) != 0x06054b50 || rd32(end + 4) || rd16(end + 20)) return -1;
    count = rd16(end + 10);
    cd_at = rd32(end + 16);
    if (count < 2 || count == 65535 || rd16(end + 8) != count ||
        cd_at > size - 22 || rd32(end + 12) != size - 22 - cd_at) return -1;
    const unsigned limit = cd_at;
    s = calloc(1, sizeof *s);
    if (!s) return -1;
    s->fd = fd;
    for (k = 0; k < count; ++k) {
        unsigned n, method, bytes, packed, kind;
        int ok;
        if (size - 22 - cd_at < sizeof cd || lseek(fd, cd_at, SEEK_SET) < 0 ||
            read_exact(fd, cd, sizeof cd) || rd32(cd) != 0x02014b50) goto done;
        cd_at += sizeof cd;
        n = rd16(cd + 28);
        method = rd16(cd + 10);
        packed = rd32(cd + 20);
        bytes = rd32(cd + 24);
        kind = (rd32(cd + 38) >> 16) & 0170000;
        if (!n || n >= sizeof name || n > size - 22 - cd_at ||
            (k < 2 && (method || rd16(cd + 8))) ||
            (method != 0 && method != 8) || (!method && packed != bytes) ||
            (rd16(cd + 8) & ~0x800u) || rd16(cd + 30) || rd16(cd + 32) ||
            rd16(cd + 34) || rd32(cd + 42) != payload ||
            bytes > 0x7fffffffu - total || read_exact(fd, name, n)) goto done;
        cd_at += n;
        total += bytes;
        name[n] = 0;
        int dir = name[n - 1] == '/';
        if (unsafe_name(name) || memchr(name, 0, n) || strchr(name, '\\') ||
            (kind && kind != (dir ? 0040000u : 0100000u)) ||
            ((rd32(cd + 38) & 0x10) && !dir) || (dir && bytes)) goto done;
        if (limit - payload < sizeof local + n ||
            packed > limit - payload - sizeof local - n ||
            lseek(fd, payload, SEEK_SET) < 0 || read_exact(fd, local, sizeof local) ||
            rd32(local) != 0x04034b50 || memcmp(local + 4, cd + 6, 24) ||
            rd16(local + 28) || read_exact(fd, other, n) || memcmp(name, other, n)) goto done;
        payload += sizeof local + n + packed;
        s->deflated = method == 8;
        s->compressed = packed;
        s->remaining = bytes;
        s->finished = 0;
        s->crc = crc32(0L, Z_NULL, 0);
        memset(&s->z, 0, sizeof s->z);
        if (method && inflateInit2(&s->z, -15) != Z_OK) goto done;
        unsigned mode = rd32(cd + 38) >> 16;
        ok = !visit(user, name, bytes, mode, read_part, s) && !s->remaining &&
             (bytes || !read_part(s, NULL, 0)) && s->crc == rd32(cd + 16);
        if (method) inflateEnd(&s->z);
        if (!ok) goto done;
    }
    if (cd_at == size - 22 && payload == limit) result = 0;
done:
    free(s);
    return result;
}
