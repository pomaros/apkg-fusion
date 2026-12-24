/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Tomasz Staniak
 * Copyright (c) 2026 John Knipper
 *
 * JSON as other programs write it: whitespace, numbers, any key order,
 * \uXXXX escapes. The engine's own reader (json.c) accepts canonical
 * documents only and stays the reader of everything signed; this one reads
 * the classic client's records and answers of services the engine does not
 * control. A duplicate key refuses, and so does a document of more than
 * AK_TOKENS values or 32 levels. */
#include "internal.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *s;
    size_t n, p, nodes;
    int nomem, fractions;
} ak_mj_reader;
void ak_mj_free(ak_mj *v) {
    while (v) {
        ak_mj *next = v->next;
        ak_mj_free(v->child);
        free(v->key);
        free(v->text);
        free(v);
        v = next;
    }
}
static void ak_mj_space(ak_mj_reader *r) {
    while (r->p < r->n && (r->s[r->p] == ' ' || r->s[r->p] == '\n' ||
                           r->s[r->p] == '\r' || r->s[r->p] == '\t'))
        r->p++;
}
static int ak_mj_hex4(ak_mj_reader *r, unsigned *out) {
    unsigned v = 0;
    if (r->n - r->p < 4)
        return -1;
    for (int i = 0; i < 4; i++) {
        char c = r->s[r->p++];
        unsigned d = c >= '0' && c <= '9'   ? (unsigned)(c - '0')
                     : c >= 'a' && c <= 'f' ? (unsigned)(c - 'a' + 10)
                     : c >= 'A' && c <= 'F' ? (unsigned)(c - 'A' + 10)
                                            : 16u;
        if (d > 15)
            return -1;
        v = v * 16 + d;
    }
    *out = v;
    return 0;
}
static char *ak_mj_string(ak_mj_reader *r) {
    size_t at = 0;
    char *out;
    if (r->p >= r->n || r->s[r->p] != '"')
        return NULL;
    r->p++;
    out = malloc(r->n - r->p + 1);
    if (!out) {
        r->nomem = 1;
        return NULL;
    }
    while (r->p < r->n) {
        unsigned char c = (unsigned char)r->s[r->p++];
        if (c == '"') {
            out[at] = 0;
            return out;
        }
        if (c < 32)
            break;
        if (c != '\\') {
            out[at++] = (char)c;
            continue;
        }
        if (r->p >= r->n)
            break;
        c = (unsigned char)r->s[r->p++];
        if (c == 'u') {
            unsigned u, low;
            if (ak_mj_hex4(r, &u))
                break;
            if (u >= 0xd800 && u < 0xdc00) {
                if (r->n - r->p < 6 || r->s[r->p] != '\\' ||
                    r->s[r->p + 1] != 'u')
                    break;
                r->p += 2;
                if (ak_mj_hex4(r, &low) || low < 0xdc00 || low > 0xdfff)
                    break;
                u = 0x10000 + ((u - 0xd800) << 10) + (low - 0xdc00);
            } else if (u >= 0xdc00 && u <= 0xdfff)
                break;
            if (!u)
                break;
            if (u < 0x80)
                out[at++] = (char)u;
            else if (u < 0x800) {
                out[at++] = (char)(0xc0 | (u >> 6));
                out[at++] = (char)(0x80 | (u & 63));
            } else if (u < 0x10000) {
                out[at++] = (char)(0xe0 | (u >> 12));
                out[at++] = (char)(0x80 | ((u >> 6) & 63));
                out[at++] = (char)(0x80 | (u & 63));
            } else {
                out[at++] = (char)(0xf0 | (u >> 18));
                out[at++] = (char)(0x80 | ((u >> 12) & 63));
                out[at++] = (char)(0x80 | ((u >> 6) & 63));
                out[at++] = (char)(0x80 | (u & 63));
            }
            continue;
        }
        const char *from = "\"\\/bfnrt", *to = "\"\\/\b\f\n\r\t";
        const char *hit = strchr(from, (int)c);
        if (!hit || !c)
            break;
        out[at++] = to[hit - from];
    }
    free(out);
    return NULL;
}
static ak_mj *ak_mj_value(ak_mj_reader *r, unsigned depth) {
    ak_mj *v;
    ak_mj_space(r);
    if (depth > 32 || r->p >= r->n || ++r->nodes > AK_TOKENS)
        return NULL;
    v = calloc(1, sizeof *v);
    if (!v) {
        r->nomem = 1;
        return NULL;
    }
    char c = r->s[r->p];
    if (c == '"') {
        v->type = '"';
        v->text = ak_mj_string(r);
        if (!v->text)
            goto bad;
    } else if (c == '{' || c == '[') {
        char end = c == '{' ? '}' : ']';
        ak_mj **tail = &v->child;
        v->type = c;
        r->p++;
        ak_mj_space(r);
        if (r->p < r->n && r->s[r->p] == end) {
            r->p++;
            return v;
        }
        for (;;) {
            char *key = NULL;
            ak_mj *item;
            if (c == '{') {
                ak_mj_space(r);
                key = ak_mj_string(r);
                if (!key)
                    goto bad;
                for (ak_mj *seen = v->child; seen; seen = seen->next)
                    if (!strcmp(seen->key, key)) { /* a duplicate key */
                        free(key);
                        goto bad;
                    }
                ak_mj_space(r);
                if (r->p >= r->n || r->s[r->p++] != ':') {
                    free(key);
                    goto bad;
                }
            }
            item = ak_mj_value(r, depth + 1);
            if (!item) {
                free(key);
                goto bad;
            }
            item->key = key;
            *tail = item;
            tail = &item->next;
            ak_mj_space(r);
            if (r->p >= r->n)
                goto bad;
            if (r->s[r->p] == end) {
                r->p++;
                return v;
            }
            if (r->s[r->p++] != ',')
                goto bad;
        }
    } else if (c == '-' || (c >= '0' && c <= '9')) {
        size_t a = r->p;
        if (c == '-')
            r->p++;
        size_t digits = r->p;
        while (r->p < r->n && r->s[r->p] >= '0' && r->s[r->p] <= '9')
            r->p++;
        if (r->p == digits || (r->s[digits] == '0' && r->p - digits > 1))
            goto bad;
        v->type = '0';
        /* A fraction or an exponent is no integer: type '.', and only for
         * a caller that asked for them. */
        if (r->p < r->n &&
            (r->s[r->p] == '.' || r->s[r->p] == 'e' || r->s[r->p] == 'E')) {
            if (!r->fractions)
                goto bad;
            v->type = '.';
            if (r->s[r->p] == '.') {
                size_t from = ++r->p;
                while (r->p < r->n && r->s[r->p] >= '0' && r->s[r->p] <= '9')
                    r->p++;
                if (r->p == from)
                    goto bad;
            }
            if (r->p < r->n && (r->s[r->p] == 'e' || r->s[r->p] == 'E')) {
                size_t from;
                r->p++;
                if (r->p < r->n && (r->s[r->p] == '+' || r->s[r->p] == '-'))
                    r->p++;
                from = r->p;
                while (r->p < r->n && r->s[r->p] >= '0' && r->s[r->p] <= '9')
                    r->p++;
                if (r->p == from)
                    goto bad;
            }
        }
        v->text = ak_copy(r->s + a, r->p - a);
        if (!v->text) {
            r->nomem = 1;
            goto bad;
        }
    } else {
        static const char *const words[] = {"true", "false", "null"};
        int found = 0;
        for (int i = 0; i < 3 && !found; i++) {
            size_t n = strlen(words[i]);
            if (r->n - r->p >= n && !memcmp(r->s + r->p, words[i], n)) {
                v->type = words[i][0];
                r->p += n;
                found = 1;
            }
        }
        if (!found)
            goto bad;
    }
    return v;
bad:
    ak_mj_free(v);
    return NULL;
}
static int read_document(const void *data, size_t n, int fractions,
                         ak_mj **out) {
    ak_mj_reader r = {data, n, 0, 0, 0, fractions};
    *out = ak_mj_value(&r, 1);
    if (*out) {
        ak_mj_space(&r);
        if (r.p == n)
            return 0;
        ak_mj_free(*out);
        *out = NULL;
    }
    return r.nomem ? -2 : -1;
}
/* 0, -1 unreadable, -2 out of memory. Every number is an integer. */
int ak_mj_parse(const void *data, size_t n, ak_mj **out) {
    return read_document(data, n, 0, out);
}
/* As ak_mj_parse, and a number with a fraction or an exponent reads as
 * type '.', its text kept as written. */
int ak_mj_parse_numbers(const void *data, size_t n, ak_mj **out) {
    return read_document(data, n, 1, out);
}
const ak_mj *ak_mj_get(const ak_mj *object, const char *key) {
    if (!object || object->type != '{')
        return NULL;
    for (const ak_mj *v = object->child; v; v = v->next)
        if (!strcmp(v->key, key))
            return v;
    return NULL;
}
const char *ak_mj_text(const ak_mj *v) {
    return v && v->type == '"' ? v->text : NULL;
}
/* A non-negative integer; a negative one or another type fails. */
int ak_mj_u64(const ak_mj *v, uint64_t *out) {
    uint64_t n = 0;
    if (!v || v->type != '0' || v->text[0] == '-')
        return -1;
    for (const char *s = v->text; *s; s++) {
        unsigned d = (unsigned)(*s - '0');
        if (n > (UINT64_MAX - d) / 10)
            return -1;
        n = n * 10 + d;
    }
    *out = n;
    return 0;
}
size_t ak_mj_count(const ak_mj *list) {
    size_t n = 0;
    for (const ak_mj *v = list ? list->child : NULL; v; v = v->next)
        n++;
    return n;
}
int ak_mj_only(const ak_mj *object, const char *const *allowed, size_t n) {
    for (const ak_mj *v = object->child; v; v = v->next) {
        size_t i = 0;
        while (i < n && strcmp(v->key, allowed[i]))
            i++;
        if (i == n)
            return 0;
    }
    return 1;
}
