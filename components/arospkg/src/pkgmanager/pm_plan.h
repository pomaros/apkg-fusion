/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Tomasz Staniak <https://tomaszstaniak.com>
 *
 * The words PkgManager shows around an operation, made from what the engine
 * says: a plan read back from its presentation text (apkg_plan_format, the
 * text apkg prints before --confirm), the line of the progress gauge, and a
 * refusal with what to do about it. Plain C with no Zune and no engine
 * calls, so the host tests read the same code the window runs. The engine's
 * text stays the authority: when a plan cannot be read here the window shows
 * that text as it is, and it is always one click away. */
#ifndef PM_PLAN_H
#define PM_PLAN_H
#include <stddef.h>

#define PM_PLAN_MAX 64
#define PM_PLAN_REQS 24
#define PM_PLAN_CHANNELS 16

typedef struct {
    char name[256];
    char version[96];
    unsigned long long revision;
    char publisher[72];
    int  selected;                  /* installed once the plan is carried out */
    int  changed;                   /* the plan has files of it to change */
    int  verified;                  /* "Signature: verified" */
    int  unsigned_;                 /* migrated from the classic client */
    int  create, replace, remove, preserve;   /* files and drawers */
    unsigned long long write_bytes, remove_bytes;
    int  system;                    /* placed as a system package */
    unsigned long long system_bytes;
    char refused[300];              /* Update all: why it has no plan */
} pm_plan_pkg;

typedef struct {
    char action[48];                /* the plan's first line: "Resolve/install", "Remove", ... */
    int  n;
    pm_plan_pkg v[PM_PLAN_MAX];
    int  nchannels;
    char channels[PM_PLAN_CHANNELS][33];
    int  nreq;
    char req[PM_PLAN_REQS][200];    /* "PACKAGE needs TYPE ID: STATE (DETAIL)" */
    int  req_missing;               /* a requirement is missing or undetermined */
    int  system;                    /* a system package is placed */
    int  overflow;                  /* more packages than PM_PLAN_MAX */
} pm_plan;

/* Read the engine's plan text. 0 when it was a plan (its first line names
   one and its sections are as apkg_plan_format writes them), -1 otherwise;
   `out` then holds what was read. */
int  pm_plan_parse(const char *text, pm_plan *out);
pm_plan_pkg *pm_plan_find(pm_plan *, const char *name);
/* Update all: `from` added to `into`; a package in both keeps the newer
   facts (from). Returns -1 when `into` is full. */
int  pm_plan_merge(pm_plan *into, const pm_plan *from);
/* A package of `p` that changes and is not in `shown` with the same
   version, or NULL: the plan made now is not the one the user accepted. */
const pm_plan_pkg *pm_plan_unshown(const pm_plan *p, const pm_plan *shown);

/* Update all: the plans of several names in one text, as the worker sends
   it for confirmation. Each name has a section: "--- NAME ---" and its
   plan as the engine wrote it, or "--- NAME refused ---" and the refusal as
   the Shell prints it (MESSAGE: SUBJECT) on one line. */
#define PM_PLAN_SECTION_OPEN  "--- "
#define PM_PLAN_SECTION_CLOSE " ---"
#define PM_PLAN_REFUSED       " refused"
/* Every section of such a text merged into `out`. 0 when at least one
   section was read, -1 otherwise. `plans` (may be NULL) gets the number of
   sections that hold a plan. */
int  pm_plan_parse_all(const char *text, pm_plan *out, int *plans);

/* What the window knows that the plan does not say. */
typedef struct {
    /* The version installed now, or NULL/"" when the name is not installed. */
    const char *(*installed_version)(void *user, const char *name);
    /* The configured source with this channel id, or NULL. */
    const char *(*channel_source)(void *user, const char *channel_id);
    void *user;
    const char *requested;          /* the package the user chose; NULL for Update all */
    const char *title;              /* "Install folio", "Update all", ... */
} pm_plan_ctx;

/* What the user reads before Proceed: what is installed, updated and
   removed, how much is written, from where, what the system must provide,
   and whether it runs now or needs a restart. Text with the \33b/\33n
   markup of the window's text views. Returns the length written. */
size_t pm_plan_format(const pm_plan *, const pm_plan_ctx *, char *out, size_t n);
/* "3.4 MB", "220 KB", "17 bytes". */
void pm_size_text(unsigned long long bytes, char *out, size_t n);

/* The gauge's line for one engine event: the phase as a word, the package
   and the amount ("Downloading folio: 1.2 MB of 3.4 MB"). `unit` is the
   engine's (bytes, files, packages, or ""). Returns the percentage to
   show, or -1 when the total is not known. */
int  pm_progress_text(int phase, const char *unit, const char *subject,
                      unsigned long long done, unsigned long long total, int total_known,
                      char *out, size_t n);

/* What a restart has to do with an outcome. */
typedef enum {
    PM_RESTART_NONE = 0,
    PM_RESTART_CLOSE,               /* close the program that holds a file, or restart */
    PM_RESTART_SYSTEM,              /* only from another boot: not done while AROS runs */
    PM_RESTART_RECOVER,             /* interrupted: recovery, after a restart if a file is held */
    PM_RESTART_PROGRAM              /* PkgManager itself was replaced: start it again */
} pm_restart;

/* A refusal as the Shell prints it ("MESSAGE: SUBJECT") and, on its own
   line, what to do. `status` is the engine's apkg_status. Returns what a
   restart has to do with it. `root` is named in the recovery command. */
pm_restart pm_explain(int status, const char *message, const char *subject, const char *root,
                      char *what, size_t whatn, char *todo, size_t todon);
#endif
