/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Tomasz Staniak <https://tomaszstaniak.com>
 * Plans, progress and refusals in the words of the window (pm_plan.h). */
#include "pm_plan.h"
#include "apkg.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int starts(const char *line, size_t len, const char *word)
{
    size_t n = strlen(word);
    return len >= n && !memcmp(line, word, n);
}

static void copy_field(char *out, size_t n, const char *from, size_t len)
{
    if (len >= n) len = n - 1;
    memcpy(out, from, len);
    out[len] = 0;
}

pm_plan_pkg *pm_plan_find(pm_plan *p, const char *name)
{
    int i;
    for (i = 0; i < p->n; i++) if (!strcmp(p->v[i].name, name)) return &p->v[i];
    return NULL;
}

static pm_plan_pkg *pkg_add(pm_plan *p, const char *name, size_t len)
{
    char n[256];
    pm_plan_pkg *k;
    copy_field(n, sizeof n, name, len);
    if ((k = pm_plan_find(p, n)) != NULL) return k;
    if (p->n >= PM_PLAN_MAX) { p->overflow = 1; return NULL; }
    k = &p->v[p->n++];
    memset(k, 0, sizeof *k);
    snprintf(k->name, sizeof k->name, "%s", n);
    return k;
}

/* "Selected: NAME VERSION revision N" */
static pm_plan_pkg *selected_line(pm_plan *p, const char *s, size_t len)
{
    const char *end = s + len, *rev = NULL, *q, *sp;
    pm_plan_pkg *k;
    for (q = s; q + 10 <= end; q++) if (!memcmp(q, " revision ", 10)) rev = q;
    if (!rev) return NULL;
    for (sp = rev - 1; sp > s && *sp != ' '; sp--) ;
    if (sp <= s) return NULL;
    if (!(k = pkg_add(p, s, (size_t)(sp - s)))) return NULL;
    copy_field(k->version, sizeof k->version, sp + 1, (size_t)(rev - sp - 1));
    k->revision = strtoull(rev + 10, NULL, 10);
    k->selected = 1;
    return k;
}

/* "; 123 bytes" in a file line */
static unsigned long long line_bytes(const char *s, size_t len)
{
    const char *end = s + len, *q;
    for (q = s; q + 2 < end; q++)
        if (q[0] == ';' && q[1] == ' ' && q[2] >= '0' && q[2] <= '9') {
            char *after;
            unsigned long long v = strtoull(q + 2, &after, 10);
            if (after < end && !strncmp(after, " bytes", 6)) return v;
        }
    return 0;
}

int pm_plan_parse(const char *text, pm_plan *out)
{
    const char *p = text ? text : "";
    pm_plan_pkg *sel = NULL, *folder = NULL, *sys = NULL;
    int line = 0, reqs = 0, seen = 0;
    memset(out, 0, sizeof *out);
    while (*p) {
        size_t len = strcspn(p, "\n");
        const char *s = p;
        p += len;
        if (*p) p++;
        if (len && s[len - 1] == '\r') len--;
        if (line++ == 0) { copy_field(out->action, sizeof out->action, s, len); continue; }
        if (!len) { sel = NULL; folder = NULL; reqs = 0; continue; }
        if (reqs && starts(s, len, "  ")) {
            if (out->nreq < PM_PLAN_REQS) copy_field(out->req[out->nreq++], sizeof out->req[0], s + 2, len - 2);
            {
                char l[200];
                copy_field(l, sizeof l, s, len);
                if (strstr(l, ": missing (") || strstr(l, ": undetermined (")) out->req_missing = 1;
            }
            continue;
        }
        reqs = 0;
        if (starts(s, len, "System requirements")) { reqs = 1; continue; }
        if (starts(s, len, "Channel: ")) {
            if (out->nchannels < PM_PLAN_CHANNELS && len - 9 == 32)
                copy_field(out->channels[out->nchannels++], sizeof out->channels[0], s + 9, 32);
            continue;
        }
        if (starts(s, len, "Selected: ")) { sel = selected_line(out, s + 10, len - 10); seen = 1; continue; }
        if (sel && starts(s, len, "Publisher: ")) {
            copy_field(sel->publisher, sizeof sel->publisher, s + 11, len - 11);
            if (!strcmp(sel->publisher, "none")) sel->publisher[0] = 0;
            continue;
        }
        if (sel && starts(s, len, "Signature: ")) {
            sel->verified = starts(s, len, "Signature: verified");
            sel->unsigned_ = starts(s, len, "Signature: none");
            continue;
        }
        if (starts(s, len, "Package folder: ")) {
            folder = pkg_add(out, s + 16, len - 16);
            if (folder) folder->changed = 1;
            seen = 1;
            continue;
        }
        if (folder) {
            int *count = starts(s, len, "Create ") ? &folder->create : starts(s, len, "Replace ") ? &folder->replace
                       : starts(s, len, "Remove ") ? &folder->remove : starts(s, len, "Preserve ") ? &folder->preserve : NULL;
            if (count) {
                unsigned long long b = line_bytes(s, len);
                (*count)++;
                if (count == &folder->create || count == &folder->replace) folder->write_bytes += b;
                else if (count == &folder->remove) folder->remove_bytes += b;
                continue;
            }
            folder = NULL;
        }
        if (starts(s, len, "System package: ")) {
            const char *paren = memchr(s + 16, '(', len - 16);
            size_t n = paren ? (size_t)(paren - (s + 16)) : len - 16;
            while (n && s[16 + n - 1] == ' ') n--;
            sys = pkg_add(out, s + 16, n);
            if (sys) { sys->system = 1; sys->changed = 1; }
            out->system = 1;
            seen = 1;
            continue;
        }
        if (sys && starts(s, len, "Bytes to write: ")) { sys->system_bytes = strtoull(s + 16, NULL, 10); continue; }
    }
    return out->action[0] && seen ? 0 : -1;
}

int pm_plan_merge(pm_plan *into, const pm_plan *from)
{
    int i, j;
    if (!into->action[0]) snprintf(into->action, sizeof into->action, "%s", from->action);
    for (i = 0; i < from->n; i++) {
        const pm_plan_pkg *f = &from->v[i];
        pm_plan_pkg *t = pm_plan_find(into, f->name);
        if (!t) {
            if (into->n >= PM_PLAN_MAX) { into->overflow = 1; return -1; }
            into->v[into->n++] = *f;
        } else if (f->changed || f->refused[0] || !t->changed) {
            int was = t->changed;
            *t = *f;
            t->changed |= was && !f->refused[0];
        }
    }
    for (i = 0; i < from->nchannels; i++) {
        for (j = 0; j < into->nchannels && strcmp(into->channels[j], from->channels[i]); j++) ;
        if (j == into->nchannels && into->nchannels < PM_PLAN_CHANNELS)
            memcpy(into->channels[into->nchannels++], from->channels[i], sizeof into->channels[0]);
    }
    for (i = 0; i < from->nreq; i++) {
        for (j = 0; j < into->nreq && strcmp(into->req[j], from->req[i]); j++) ;
        if (j == into->nreq && into->nreq < PM_PLAN_REQS)
            memcpy(into->req[into->nreq++], from->req[i], sizeof into->req[0]);
    }
    into->req_missing |= from->req_missing;
    into->system |= from->system;
    into->overflow |= from->overflow;
    return 0;
}

int pm_plan_parse_all(const char *text, pm_plan *out, int *plans)
{
    const char *p = text ? text : "";
    pm_plan *one = malloc(sizeof *one);
    int sections = 0, with_plan = 0;
    size_t open = strlen(PM_PLAN_SECTION_OPEN), close = strlen(PM_PLAN_SECTION_CLOSE);
    memset(out, 0, sizeof *out);
    if (plans) *plans = 0;
    if (!one) return -1;
    while (*p) {
        size_t len = strcspn(p, "\n");
        const char *body, *next;
        char name[256];
        int refused;
        if (len <= open + close || memcmp(p, PM_PLAN_SECTION_OPEN, open) || memcmp(p + len - close, PM_PLAN_SECTION_CLOSE, close)) {
            p += len; if (*p) p++;
            continue;
        }
        copy_field(name, sizeof name, p + open, len - open - close);
        refused = strlen(name) > strlen(PM_PLAN_REFUSED)
                  && !strcmp(name + strlen(name) - strlen(PM_PLAN_REFUSED), PM_PLAN_REFUSED);
        if (refused) name[strlen(name) - strlen(PM_PLAN_REFUSED)] = 0;
        body = p + len; if (*body) body++;
        /* The section runs to the next header line. */
        for (next = body; *next; ) {
            size_t l = strcspn(next, "\n");
            if (l > open + close && !memcmp(next, PM_PLAN_SECTION_OPEN, open) && !memcmp(next + l - close, PM_PLAN_SECTION_CLOSE, close))
                break;
            next += l; if (*next) next++;
        }
        sections++;
        if (refused) {
            pm_plan_pkg *k = pkg_add(out, name, strlen(name));
            if (k) {
                copy_field(k->refused, sizeof k->refused, body, strcspn(body, "\n"));
                if (!k->refused[0]) snprintf(k->refused, sizeof k->refused, "refused");
                k->changed = 0;
            }
        } else {
            size_t n = (size_t)(next - body);
            char *copy = malloc(n + 1);
            if (copy) {
                memcpy(copy, body, n); copy[n] = 0;
                if (pm_plan_parse(copy, one) == 0) { pm_plan_merge(out, one); with_plan++; }
                free(copy);
            }
        }
        p = next;
    }
    free(one);
    if (!out->action[0]) snprintf(out->action, sizeof out->action, "Update all");
    if (plans) *plans = with_plan;
    return sections ? 0 : -1;
}

const pm_plan_pkg *pm_plan_unshown(const pm_plan *p, const pm_plan *shown)
{
    int i, j;
    for (i = 0; i < p->n; i++) {
        const pm_plan_pkg *k = &p->v[i], *s = NULL;
        if (!k->changed) continue;
        for (j = 0; j < shown->n; j++) if (!strcmp(shown->v[j].name, k->name)) { s = &shown->v[j]; break; }
        if (!s || !s->changed || s->refused[0] || s->selected != k->selected || s->system != k->system
            || (k->selected && (strcmp(s->version, k->version) || s->revision != k->revision)))
            return k;
    }
    return NULL;
}

void pm_size_text(unsigned long long b, char *out, size_t n)
{
    const unsigned long long mb = 1024ULL * 1024, gb = mb * 1024;
    if (b < 1024) snprintf(out, n, "%llu byte%s", b, b == 1 ? "" : "s");
    else if (b < mb) snprintf(out, n, "%llu KB", (b + 512) / 1024);
    else {
        /* Tenths, rounded: 3565158 bytes are 3.4 MB. */
        unsigned long long unit = b < gb ? mb : gb, tenths = (b * 10 + unit / 2) / unit;
        snprintf(out, n, "%llu.%llu %s", tenths / 10, tenths % 10, unit == mb ? "MB" : "GB");
    }
}

typedef struct { char *out; size_t n, k; } buf;

static void put(buf *b, const char *fmt, ...)
#ifdef __GNUC__
    __attribute__((format(printf, 2, 3)))
#endif
    ;
static void put(buf *b, const char *fmt, ...)
{
    va_list ap;
    int w;
    if (b->k >= b->n) return;
    va_start(ap, fmt);
    w = vsnprintf(b->out + b->k, b->n - b->k, fmt, ap);
    va_end(ap);
    if (w < 0) return;
    b->k = (size_t)w >= b->n - b->k ? b->n - 1 : b->k + (size_t)w;
}

static const char *iv_of(const pm_plan_ctx *c, const char *name)
{
    const char *v = c && c->installed_version ? c->installed_version(c->user, name) : NULL;
    return v && v[0] ? v : NULL;
}

/* One package's change, as a line under "What changes". */
static void pkg_line(buf *b, const pm_plan_pkg *k, const pm_plan_ctx *c)
{
    char w[32], r[32];
    const char *iv = iv_of(c, k->name);
    int requested = c && c->requested && !strcmp(c->requested, k->name);
    pm_size_text(k->write_bytes, w, sizeof w);
    pm_size_text(k->remove_bytes, r, sizeof r);
    if (k->refused[0]) { put(b, "  \33bNot updated:\33n %s -- %s\n", k->name, k->refused); return; }
    if (k->system) {
        pm_size_text(k->system_bytes, w, sizeof w);
        put(b, "  \33bSystem package\33n %s%s%s -> %s: %s of system files (needs a restart)\n", k->name,
            iv ? " " : "", iv ? iv : "", k->version[0] ? k->version : "new", w);
        return;
    }
    if (!k->selected) {
        put(b, "  \33bRemove\33n %s%s%s: %d file%s, %s freed\n", k->name, iv ? " " : "", iv ? iv : "",
            k->remove, k->remove == 1 ? "" : "s", r);
        return;
    }
    if (iv && strcmp(iv, k->version))
        put(b, "  \33bUpdate\33n %s %s -> %s", k->name, iv, k->version);
    else if (iv)
        put(b, "  \33bReinstall\33n %s %s", k->name, k->version);
    else
        put(b, "  \33bInstall\33n %s %s", k->name, k->version);
    if (k->revision) put(b, " (revision %llu)", k->revision);
    put(b, ": ");
    if (c && c->requested && !requested && !iv) put(b, "needed by %s; ", c->requested);
    if (iv) {
        int changed = k->create + k->replace;
        put(b, "%d file%s new or changed", changed, changed == 1 ? "" : "s");
        if (k->preserve) put(b, ", %d kept", k->preserve);
        if (k->remove) put(b, ", %d removed", k->remove);
        put(b, "; %s to write\n", w);
    } else put(b, "%d file%s, %s\n", k->create, k->create == 1 ? "" : "s", w);
}

size_t pm_plan_format(const pm_plan *p, const pm_plan_ctx *c, char *out, size_t n)
{
    buf b;
    int i, changes = 0, updates = 0, unsigned_ = 0, unverified = 0, refused = 0;
    unsigned long long wr = 0, rm = 0;
    char size[32], publishers[300] = "";
    b.out = out; b.n = n; b.k = 0;
    if (!n) return 0;
    out[0] = 0;
    put(&b, "\33b%s\33n\n\n", c && c->title ? c->title : p->action);
    for (i = 0; i < p->n; i++) {
        const pm_plan_pkg *k = &p->v[i];
        if (k->refused[0]) { refused++; continue; }
        if (!k->changed) continue;
        changes++;
        wr += k->system ? k->system_bytes : k->write_bytes;
        rm += k->remove_bytes;
        if (k->selected && iv_of(c, k->name)) updates++;
        if (k->selected && !k->system && !k->verified) { if (k->unsigned_) unsigned_++; else unverified++; }
        if (k->publisher[0] && !strstr(publishers, k->publisher) && strlen(publishers) + strlen(k->publisher) + 3 < sizeof publishers)
            snprintf(publishers + strlen(publishers), sizeof publishers - strlen(publishers), "%s%s",
                     publishers[0] ? ", " : "", k->publisher);
    }
    if (!changes) put(&b, "Nothing is changed: %s\n", refused ? "no package can be updated now." : "everything is current.");
    else {
        put(&b, "\33bWhat changes\33n\n");
        for (i = 0; i < p->n; i++) if (p->v[i].changed && !p->v[i].refused[0]) pkg_line(&b, &p->v[i], c);
        if (p->overflow) put(&b, "  and more (see Technical details)\n");
    }
    if (refused) {
        put(&b, "\n\33bCannot be updated now\33n\n");
        for (i = 0; i < p->n; i++) if (p->v[i].refused[0]) put(&b, "  %s: %s\n", p->v[i].name, p->v[i].refused);
    }
    if (changes) {
        put(&b, "\n");
        if (p->nchannels) {
            put(&b, "\33bFrom:\33n ");
            for (i = 0; i < p->nchannels; i++) {
                const char *s = c && c->channel_source ? c->channel_source(c->user, p->channels[i]) : NULL;
                put(&b, "%s%s", i ? ", " : "", s ? s : p->channels[i]);
            }
            put(&b, "\n");
        }
        if (publishers[0]) put(&b, "\33bPublisher:\33n %s\n", publishers);
        put(&b, "\33bSignatures:\33n %s\n", unverified ? "NOT all verified -- see Technical details"
                                        : unsigned_ ? "some packages carry none (migrated from arospkg 0.8)"
                                                    : "verified for every package");
        pm_size_text(wr, size, sizeof size);
        put(&b, "\33bDisk:\33n %s to write", size);
        if (rm) { pm_size_text(rm, size, sizeof size); put(&b, ", %s freed", size); }
        put(&b, "\n");
        if (p->nreq) {
            if (!p->req_missing)
                put(&b, "\33bThis system:\33n provides what the package%s need%s (%d check%s)\n",
                    changes == 1 ? "" : "s", changes == 1 ? "s" : "", p->nreq, p->nreq == 1 ? "" : "s");
            else {
                put(&b, "\33bThis system does not provide everything:\33n\n");
                for (i = 0; i < p->nreq; i++)
                    if (strstr(p->req[i], ": missing (") || strstr(p->req[i], ": undetermined ("))
                        put(&b, "  %s\n", p->req[i]);
            }
        }
        put(&b, "\n");
        if (p->system)
            put(&b, "\33bNeeds a restart.\33n This plan replaces files of the system itself. They cannot be "
                    "replaced while AROS runs from them, so PkgManager does not carry it out now: the update "
                    "is applied from the update boot environment (Settings > Preferences > System Updates).\n");
        else if (updates)
            put(&b, "\33bRuns now.\33n Close the programs being updated first: a program that is still "
                    "running keeps the old version until it is started again.\n");
        else put(&b, "\33bRuns now.\33n No restart is needed.\n");
    }
    return b.k;
}

int pm_progress_text(int phase, const char *unit, const char *subject, unsigned long long done,
                     unsigned long long total, int known, char *out, size_t n)
{
    static const char *const words[] = { "Checking", "Downloading", "Preparing", "Installing", "Finishing", "Recovering" };
    const char *word = phase >= 0 && phase < 6 ? words[phase] : "Working";
    char what[48] = "", a[32], t[32];
    int pct = -1;
    size_t k;
    if (subject && subject[0]) {
        /* A name, not a path or a digest: the last part, shortened. */
        const char *s = strrchr(subject, '/');
        s = s ? s + 1 : subject;
        snprintf(what, sizeof what, " %s", s);
        if (strlen(s) > 32) snprintf(what + 30, sizeof what - 30, "...");
    }
    if (known && total) pct = done >= total ? 100 : (int)(done * 100 / total);
    k = (size_t)snprintf(out, n, "%s%s", word, what);
    if (k >= n) return pct;
    if (unit && !strcmp(unit, "bytes")) {
        pm_size_text(done, a, sizeof a);
        pm_size_text(total, t, sizeof t);
        if (known && total) snprintf(out + k, n - k, ": %s of %s", a, t);
        else if (done) snprintf(out + k, n - k, ": %s", a);
        else snprintf(out + k, n - k, "...");
    } else if (known && total)
        snprintf(out + k, n - k, ": %llu of %llu%s%s", done, total, unit && unit[0] ? " " : "", unit ? unit : "");
    else snprintf(out + k, n - k, "...");
    return pct;
}

static int has(const char *s, const char *word)
{
    return s && strstr(s, word) != NULL;
}

pm_restart pm_explain(int status, const char *message, const char *subject, const char *root,
                      char *what, size_t whatn, char *todo, size_t todon)
{
    const char *m = message ? message : "";
    pm_restart r = PM_RESTART_NONE;
    const char *t;
    if (m[0] && subject && subject[0]) snprintf(what, whatn, "%s: %s", m, subject);
    else if (m[0]) snprintf(what, whatn, "%s", m);
    else snprintf(what, whatn, "refused (status %d)", status);
    switch (status) {
    case APKG_UNSUPPORTED:
        if (has(m, "running system")) {
            r = PM_RESTART_SYSTEM;
            t = "This changes files of the running system, which is never done while AROS runs from them. "
                "Nothing was written. It needs a restart: the update is applied from the update boot "
                "environment (Settings > Preferences > System Updates).";
        } else t = "This system or this PkgManager cannot do that. Nothing was changed.";
        break;
    case APKG_BUSY:
        if (has(m, "could not finish")) {
            r = PM_RESTART_RECOVER;
            snprintf(todo, todon, "A file was in use, so the update stopped part-way and waits to be finished. "
                     "Close the program that uses it, or restart AROS, then run in a Shell: apkg recover %s", root ? root : "SYS:Packages");
            return r;
        }
        r = PM_RESTART_CLOSE;
        t = "Close the program that uses this file and try again. If none is running, a library or driver may "
            "hold it: restart AROS, then try again. Nothing was written.";
        break;
    case APKG_RECOVERY_REQUIRED:
        snprintf(todo, todon, "An earlier operation was interrupted. Run in a Shell: apkg recover %s -- if it "
                 "says a file is in use, restart AROS first.", root ? root : "SYS:Packages");
        return PM_RESTART_RECOVER;
    case APKG_POLICY:
        if (has(m, "system package")) {
            r = PM_RESTART_SYSTEM;
            t = "System packages are not installed from application sources. They are applied at a restart, "
                "from the source chosen in Settings > Preferences > System Updates.";
        } else t = "This system's package policy does not allow it. Nothing was changed.";
        break;
    case APKG_NETWORK:
        t = has(m, "kept index") ? "The source that offers this build cannot be reached now; only its kept index "
                                    "was read. Try again when it is online, or choose Refresh."
                                  : "Check the network connection and the source's address, then choose Refresh. "
                                    "The kept indexes still list the applications.";
        break;
    case APKG_NOT_FOUND:
        t = has(m, "lists no sources") ? "Add a Software Source in Settings > Preferences."
          : has(m, "disabled") ? "Enable a Software Source in Settings > Preferences."
          : has(m, "no kept index") ? "Refresh that source in Settings > Preferences, or disable it."
          : "Choose Refresh: the sources may no longer offer it, or offer it under another name.";
        break;
    case APKG_CONFLICT:
        t = has(m, "another authority") || has(m, "other authority")
            ? "The installed copy comes from another publisher. Remove it first if you want this build."
            : has(m, "different authors") || has(m, "no defined order")
            ? "Several sources offer this name and disagree. Disable all but one of them in Settings > Preferences, then try again."
            : "Something in the way belongs to another package or was changed by hand. Nothing was changed.";
        break;
    case APKG_TARGET:
        t = "The enabled sources have no build of it for this system (its CPU and ABI).";
        break;
    case APKG_TRUST: case APKG_SIGNATURE:
        t = "This system's policy does not accept the package's signature or publisher. Nothing was installed. "
            "Tell the source's publisher.";
        break;
    case APKG_INTEGRITY:
        t = "A downloaded file did not match its signed checksum. Nothing was installed. Choose Refresh and try "
            "again; if it happens again, tell the source's publisher.";
        break;
    case APKG_STALE:
        t = "Something changed while the plan was shown. Nothing was changed: try again to see the new plan.";
        break;
    case APKG_DEPENDENCY: case APKG_REQUIREMENT:
        t = "Something the package needs is missing or cannot be installed; the message names it. Install that "
            "first, or ask the package's publisher.";
        break;
    case APKG_IO:
        t = "A file could not be read or written. Check that the volume has room and is not write-protected, "
            "then try again.";
        break;
    case APKG_LIMIT:
        t = "This is more than the limits of this system allow. Disable some Software Sources or close other "
            "programs, then try again.";
        break;
    case APKG_NOMEM:
        t = "Close other programs to free memory, then try again.";
        break;
    case APKG_CANCELLED:
        t = "Nothing was changed.";
        break;
    default:
        t = "Nothing was changed.";
        break;
    }
    snprintf(todo, todon, "%s", t);
    return r;
}
