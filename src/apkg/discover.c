/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 John Knipper */
/* apkg discover: ask a project index which projects resemble some words.
 *
 * This is no part of installation: no root, channel or trust policy is
 * involved, nothing the service answers is trusted, and a row is a pointer to
 * somebody's project page, never an offer to install. The service is not
 * built in. The caller names it by a URL template holding {searchTerms}, as
 * an OpenSearch description does; the words a person typed leave the machine
 * only on that person's request and only to that address.
 *
 * The answer is JSON: an array of objects, or an object whose "items" is
 * one. Of each object the reader takes "full_name" or "name", "description",
 * "url", "platforms" and "score" (0 to 1), and ignores the rest. Every text
 * becomes one line of printable ASCII, for views that read escape codes. */
#include "internal.h"
#include "apkg_client.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DISCOVER_TOKEN "{searchTerms}"
#define DISCOVER_BYTES 1048576u
#define DISCOVER_ROWS 50u
#define DISCOVER_WORDS 400u

struct apkg_discovery {
    apkg_discovery_row *rows;
    size_t count, more;
};

/* One code point of UTF-8, or -1 for bytes that are none. */
static long code_point(const unsigned char *s, size_t n, size_t *used) {
    long v;
    size_t k;
    if (s[0] < 0x80) {
        *used = 1;
        return s[0];
    }
    if (s[0] >= 0xc2 && s[0] <= 0xdf) {
        k = 2;
        v = s[0] & 31;
    } else if (s[0] >= 0xe0 && s[0] <= 0xef) {
        k = 3;
        v = s[0] & 15;
    } else if (s[0] >= 0xf0 && s[0] <= 0xf4) {
        k = 4;
        v = s[0] & 7;
    } else
        return -1;
    if (n < k)
        return -1;
    for (size_t i = 1; i < k; i++) {
        if ((s[i] & 0xc0) != 0x80)
            return -1;
        v = (v << 6) | (s[i] & 63);
    }
    *used = k;
    return v;
}
/* A service's text as one line of printable ASCII, at most `most` bytes:
 * typographic dashes and quotes become their plain forms, anything else
 * outside ASCII a question mark, a control character a space. */
static char *plain(const char *text, size_t most) {
    size_t n = text ? strlen(text) : 0, at = 0, w = 0;
    char *out = malloc(most + 1);
    if (!out)
        return NULL;
    while (at < n && w < most) {
        size_t used = 1;
        long c = code_point((const unsigned char *)text + at, n - at, &used);
        char put;
        if (c < 0)
            put = '?';
        else if (c < 32 || c == 127)
            put = ' ';
        else if (c < 127)
            put = (char)c;
        else if (c == 0xa0)
            put = ' ';
        else if (c >= 0x2010 && c <= 0x2015)
            put = '-';
        else if (c == 0x2018 || c == 0x2019)
            put = '\'';
        else if (c == 0x201c || c == 0x201d)
            put = '"';
        else
            put = '?';
        if (put != ' ' || (w && out[w - 1] != ' '))
            out[w++] = put;
        at += used;
    }
    while (w && out[w - 1] == ' ')
        w--;
    out[w] = 0;
    return out;
}
/* "0.48" as 48; a text that is no number from 0 to 1 gives -1. */
static int percent(const ak_mj *v) {
    const char *s;
    long whole = 0, part = 0, scale = 1;
    if (!v || (v->type != '0' && v->type != '.') || !v->text)
        return -1;
    s = v->text;
    if (*s < '0' || *s > '9')
        return -1;
    while (*s >= '0' && *s <= '9') {
        whole = whole * 10 + (*s++ - '0');
        if (whole > 1)
            return -1;
    }
    if (*s == '.')
        for (s++; *s >= '0' && *s <= '9'; s++)
            if (scale < 1000) {
                part = part * 10 + (*s - '0');
                scale *= 10;
            }
    if (*s || (whole == 1 && part))
        return -1;
    return (int)(whole * 100 + (part * 100 + scale / 2) / scale);
}
/* The words as one URL component: unreserved characters as they are, the
 * rest percent-encoded, UTF-8. An AROS Shell hands over Latin-1. */
static apkg_status encode(const char *words, ak_buf *out) {
    size_t n = strlen(words), sent = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)words[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' ||
            c == '~')
            ak_buf_add(out, "%c", c);
        else if (c < 32 || c == 127)
            return APKG_INVALID;
#ifdef __AROS__
        else if (c >= 0x80)
            ak_buf_add(out, "%%%02X%%%02X", 0xc0 | (c >> 6), 0x80 | (c & 63));
#endif
        else
            ak_buf_add(out, "%%%02X", c);
        if (++sent > DISCOVER_WORDS)
            return APKG_LIMIT;
    }
    return APKG_OK;
}
void apkg_discovery_free(apkg_discovery *d) {
    if (!d)
        return;
    for (size_t i = 0; i < d->count; i++) {
        free((char *)d->rows[i].name);
        free((char *)d->rows[i].description);
        free((char *)d->rows[i].url);
        free((char *)d->rows[i].platforms);
    }
    free(d->rows);
    free(d);
}
size_t apkg_discovery_count(const apkg_discovery *d) {
    return d ? d->count : 0;
}
size_t apkg_discovery_more(const apkg_discovery *d) {
    return d ? d->more : 0;
}
const apkg_discovery_row *apkg_discovery_at(const apkg_discovery *d,
                                            size_t index) {
    return d && index < d->count ? &d->rows[index] : NULL;
}
static apkg_status rows_read(const ak_mj *list, apkg_discovery *d) {
    size_t all = ak_mj_count(list);
    d->rows = calloc(all < DISCOVER_ROWS ? all + 1 : DISCOVER_ROWS,
                     sizeof *d->rows);
    if (!d->rows)
        return APKG_NOMEM;
    for (const ak_mj *v = list->child; v; v = v->next) {
        apkg_discovery_row *row;
        const char *name, *url;
        if (v->type != '{')
            return APKG_INVALID;
        if (d->count == DISCOVER_ROWS) {
            d->more++;
            continue;
        }
        name = ak_mj_text(ak_mj_get(v, "full_name"));
        if (!name || !*name)
            name = ak_mj_text(ak_mj_get(v, "name"));
        url = ak_mj_text(ak_mj_get(v, "url"));
        row = &d->rows[d->count];
        row->name = plain(name, 120);
        row->description = plain(ak_mj_text(ak_mj_get(v, "description")), 300);
        row->platforms = plain(ak_mj_text(ak_mj_get(v, "platforms")), 120);
        /* A link is kept only as an address a browser can be handed. */
        if (!url || !ak_http_url_open(url) || strchr(url, '"'))
            url = "";
        row->url = ak_copy(url, strlen(url));
        row->score = percent(ak_mj_get(v, "score"));
        d->count++; /* counted first: a failed text is freed with the rest */
        if (!row->name || !row->description || !row->platforms || !row->url)
            return APKG_NOMEM;
        if (!*row->name) { /* a row that names nothing is no result */
            free((char *)row->name);
            free((char *)row->description);
            free((char *)row->platforms);
            free((char *)row->url);
            memset(row, 0, sizeof *row);
            d->count--;
        }
    }
    return APKG_OK;
}
apkg_status apkg_client_discover(const char *service, const char *words,
                                 apkg_discovery **out, apkg_error **e) {
    ak_buf url = {0};
    unsigned char *body = NULL;
    size_t size = 0;
    ak_mj *document = NULL;
    const ak_mj *list;
    const char *token;
    apkg_discovery *d = NULL;
    apkg_status code;
    int parsed;
    if (e)
        *e = NULL;
    if (!out)
        return APKG_INVALID;
    *out = NULL;
    if (!service || !*service)
        return ak_fail(e, APKG_NOT_FOUND,
                       "no project index is set: name one with --service, or "
                       "in the APKG_DISCOVER variable, as a URL holding "
                       DISCOVER_TOKEN,
                       "");
    token = strstr(service, DISCOVER_TOKEN);
    if (!token || strstr(token + 1, DISCOVER_TOKEN))
        return ak_fail(e, APKG_INVALID,
                       "the project index must be a URL holding "
                       DISCOVER_TOKEN " once",
                       service);
    if (!words || !words[strspn(words, " ")])
        return ak_fail(e, APKG_INVALID, "say what to look for", "");
    url.max = AK_PATH;
    ak_buf_add(&url, "%.*s", (int)(token - service), service);
    code = encode(words, &url);
    if (code)
        ak_fail(e, code,
                code == APKG_LIMIT ? "too many words to send"
                                   : "the words hold a control character",
                words);
    else {
        ak_buf_add(&url, "%s", token + strlen(DISCOVER_TOKEN));
        if (url.bad || !url.data || !ak_http_url_open(url.data))
            code = ak_fail(e, url.bad == APKG_NOMEM ? APKG_NOMEM : APKG_INVALID,
                           "the project index is not an http:// or https:// "
                           "URL apkg accepts",
                           service);
    }
    if (!code) {
        code = ak_http_get_typed(url.data, DISCOVER_BYTES, &body, &size);
        if (code)
            ak_fail(e, code,
                    code == APKG_NOT_FOUND ? "the project index has no such "
                                             "address"
                    : code == APKG_LIMIT ? "the project index answered with "
                                           "more than 1 MiB"
                    : code == APKG_UNSUPPORTED
                        ? "no HTTP transport on this system (a host needs "
                          "curl)"
                        : "the project index did not answer",
                    service);
    }
    if (!code) {
        parsed = ak_mj_parse_numbers(body, size, &document);
        list = document && document->type == '{'
                   ? ak_mj_get(document, "items")
                   : document;
        d = calloc(1, sizeof *d);
        if (parsed == -2 || !d)
            code = ak_fail(e, APKG_NOMEM, "out of memory", "");
        else if (parsed || !list || list->type != '[')
            code = ak_fail(e, APKG_INVALID,
                           "the project index did not answer with a list of "
                           "projects",
                           service);
        else if ((code = rows_read(list, d)))
            ak_fail(e, code,
                    code == APKG_NOMEM ? "out of memory"
                                       : "the project index did not answer "
                                         "with a list of projects",
                    service);
    }
    if (code)
        apkg_discovery_free(d);
    else
        *out = d;
    ak_mj_free(document);
    free(body);
    free(url.data);
    return code;
}
/* Text: a score, the name and its systems, then description and address,
 * indented. JSON: one canonical array, scores as text or null. */
static void json_text(ak_buf *b, const char *s) {
    ak_buf_add(b, "\"");
    for (; *s; s++)
        if (*s == '"' || *s == '\\')
            ak_buf_add(b, "\\%c", *s);
        else
            ak_buf_add(b, "%c", *s);
    ak_buf_add(b, "\"");
}
apkg_status apkg_discovery_format(const apkg_discovery *d, int json,
                                  char **text, apkg_error **e) {
    ak_buf b = {0};
    if (e)
        *e = NULL;
    if (!d || !text)
        return APKG_INVALID;
    *text = NULL;
    b.max = AK_MAX;
    if (json)
        ak_buf_add(&b, "[");
    for (size_t i = 0; i < d->count; i++) {
        const apkg_discovery_row *r = &d->rows[i];
        if (json) {
            ak_buf_add(&b, "%s{\"description\":", i ? "," : "");
            json_text(&b, r->description);
            ak_buf_add(&b, ",\"name\":");
            json_text(&b, r->name);
            ak_buf_add(&b, ",\"platforms\":");
            json_text(&b, r->platforms);
            if (r->score < 0)
                ak_buf_add(&b, ",\"score\":null,\"url\":");
            else
                ak_buf_add(&b, ",\"score\":\"%d\",\"url\":", r->score);
            json_text(&b, r->url);
            ak_buf_add(&b, "}");
            continue;
        }
        if (r->score < 0)
            ak_buf_add(&b, "      %s", r->name);
        else
            ak_buf_add(&b, "%4d%% %s", r->score, r->name);
        if (*r->platforms)
            ak_buf_add(&b, "  [%s]", r->platforms);
        ak_buf_add(&b, "\n");
        if (*r->description)
            ak_buf_add(&b, "      %s\n", r->description);
        if (*r->url)
            ak_buf_add(&b, "      %s\n", r->url);
    }
    if (json)
        ak_buf_add(&b, "]\n");
    else if (!d->count)
        ak_buf_add(&b, "No project found.\n");
    else if (d->more)
        ak_buf_add(&b, "%lu more not shown.\n", (unsigned long)d->more);
    if (b.bad || !b.data) {
        free(b.data);
        return ak_fail(e, b.bad ? (apkg_status)b.bad : APKG_NOMEM,
                       "out of memory", "");
    }
    *text = b.data;
    return APKG_OK;
}
