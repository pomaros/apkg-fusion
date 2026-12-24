/* What the window and the worker share. One job at a time, by design: the
 * window disables its buttons while one runs, and the root lock in libpkg
 * would refuse a second anyway. */
#ifndef PKGMANAGER_JOB_H
#define PKGMANAGER_JOB_H

#include "../libpkg/pkg.h"
#include "../libpkg/release.h"
#include "../libpkg/selfup.h"
#include <exec/ports.h>
#ifdef APKG_FUSION
#include "common_catalogue.h"
#include "rexxcmd.h"
#endif

typedef enum { JOB_NONE, JOB_INSTALL, JOB_REMOVE, JOB_UPDATE,
               JOB_PREVIEW_UPGRADE, JOB_UPGRADE, JOB_PREVIEW_ROLLBACK, JOB_ROLLBACK,
               JOB_CHECK_RELEASE, JOB_VERIFY, JOB_RUN,
               JOB_SU_LOCATE, JOB_SU_STAGE, JOB_COMMON_INSTALL,
               JOB_COMMON_DISCOVER, JOB_COMMON_RECOMPARE, JOB_COMMON_SOURCE_LOAD, JOB_COMMON_ATTESTATION,
               JOB_COMMON_SELF_UPDATE, JOB_COMMON_SOURCE_INSTALL,
               JOB_COMMON_SOURCE_ADD, JOB_COMMON_SOURCE_REMOVE,
               JOB_COMMON_SOURCE_LIST,
               /* PkgManager 0.9: every enabled Software Source at once */
               JOB_COMMON_SOURCES_REFRESH, JOB_COMMON_UPGRADE_ALL,
               /* The catalogue's pictures and dates (pm_media.c): no engine */
               JOB_PRESENT_FETCH, JOB_PRESENT_GALLERY,
               /* Similar projects from a project index (pm_similar.c): the
                  engine's request, no root */
               JOB_SIMILAR } job_kind;
#ifdef APKG_FUSION
/* ARexx mutations still use the window's common-plan approval flow. */
static inline job_kind job_for_common_rexx(rx_cmd command) {
    switch (command) {
    case RXC_UPDATE: return JOB_COMMON_SOURCES_REFRESH;
    case RXC_UPGRADEALL: return JOB_COMMON_UPGRADE_ALL;
    case RXC_INSTALL: case RXC_UPGRADE: return JOB_COMMON_SOURCE_INSTALL;
    case RXC_REMOVE: return JOB_REMOVE;
    case RXC_RUN: return JOB_RUN;
    case RXC_VERIFY: return JOB_VERIFY;
    case RXC_ROLLBACK: return JOB_ROLLBACK;
    default: return JOB_NONE;
    }
}
/* Shared by the native dispatcher and the window's cancellation setup. */
static inline int job_uses_common_engine(job_kind kind) {
    switch (kind) {
    case JOB_COMMON_INSTALL: case JOB_RUN: case JOB_VERIFY: case JOB_CHECK_RELEASE: case JOB_COMMON_DISCOVER:
    case JOB_COMMON_RECOMPARE: case JOB_COMMON_SOURCE_LOAD:
    case JOB_COMMON_ATTESTATION: case JOB_COMMON_SELF_UPDATE:
    case JOB_COMMON_SOURCE_INSTALL: case JOB_COMMON_SOURCE_ADD:
    case JOB_COMMON_SOURCE_REMOVE: case JOB_COMMON_SOURCE_LIST:
    case JOB_COMMON_SOURCES_REFRESH: case JOB_COMMON_UPGRADE_ALL:
        return 1;
    default: return 0;
    }
}
#endif

/* Updating arospkg (libpkg/selfup.h): what the worker finds and stages for
   the window, which shows it and decides. Too big for a message, and only
   one job is ever out, so the window owns it and the worker fills it in. */
typedef struct {
    char        program[PKG_MAXPATH];  /* this PkgManager's file */
    su_install  in;
    su_where    where;
    su_facts    facts;
    pkg_release rel;
    su_stage    st;
    char        stage_dir[PKG_MAXPATH];
    char        c_path[PKG_MAXPATH];   /* an unrecorded C:apkg to ask about */
    char        c_version[48];
    int         located;               /* JOB_CHECK_RELEASE: in/where describe this installation */
} su_job;

struct pm_msg_s;

typedef struct {
    job_kind        kind;
    long            seq;        /* the job's number; every message carries it */
#ifdef APKG_FUSION
    char            id[256]; /* complete common name, including terminator */
#else
    char            id[PKG_MAXID];
#endif
    char            root[PKG_MAXPATH];
    char            index[PKG_MAXPATH];
    char            index_url[512];
    char            current[16];  /* JOB_CHECK_RELEASE: this PkgManager's version */
    struct MsgPort *reply;      /* the window's port; the worker sends here */
    int             confirmed;  /* JOB_INSTALL: the user accepted a plan with more steps */
    char            plan_sig[700];  /* ...namely this one, step by step (plan_signature) */
    volatile int    cancel;     /* set by the window, read by the callback  */
    volatile int    running;
    /* The final message, allocated by job_start before the worker exists:
       an operation must never end with nothing to say so because memory ran
       out after the work was done. */
    struct pm_msg_s *done;
    char            common_package[4096]; /* signed local package directory */
    int             common_action;
    char            common_pool[4096];
    char            common_executable[4096]; /* JOB_COMMON_SELF_UPDATE: this program */
    char            common_profile[4096]; /* explicit discovery cache destination */
    volatile int    common_decision;      /* 0 waiting, 1 approve, -1 decline */
#ifdef APKG_FUSION
    const pm_common_catalogue *common_observation; /* UI retains until PM_DONE */
    apkg_cancel    *common_cancel; /* UI owns until PM_DONE; worker borrows */
    /* JOB_COMMON_UPGRADE_ALL: the names the user confirmed, one per line;
       UI-owned until PM_DONE. Each plan of the list is approved as made. */
    const char     *common_names;
    /* Update all: the name being planned or carried out, for the gauge;
       written and read by the worker only. */
    char            common_current[64];
    int             common_at, common_pass;
#endif
    /* Work that is not an operation on the root (JOB_PRESENT_*,
       JOB_SIMILAR): run by the worker in place of the engine call, with the
       job as its argument. */
    pkg_status    (*run)(void *job, pkg_err *);
    su_job         *su;         /* JOB_SU_*: the window's record of the update */
} job;

/* Every message the worker sends. PM_PROGRESS carries one pkg_progress_ev,
 * copied, because the event's strings belong to the worker's stack frame.
 * PM_DONE carries the outcome. The window frees each with FreeVec. */
enum { PM_PROGRESS = 1, PM_DONE = 2, PM_COMMON_PREVIEW = 3, PM_COMMON_PROGRESS = 4 };

typedef struct pm_msg_s {
    struct Message msg;
    int            kind;
    long           seq;         /* job.seq of the job it reports on */
    char           phase[16];
    char           id[PKG_MAXID];
    unsigned long  done, total;
    int            can_cancel;
    pkg_status     status;
    pkg_err        err;
    pkg_plan       plan;        /* filled for the preview jobs */
    pkg_release    rel;         /* filled for JOB_CHECK_RELEASE */
    pkg_verify_result ver;      /* JOB_VERIFY: the counts */
    char          *listing;     /* JOB_VERIFY: one line per file, AllocVec'd; the window frees it */
    pkg_run_result run;         /* JOB_RUN: what was started */
    pkg_removal    rem;         /* JOB_REMOVE: what was kept in place */
    char          *common_preview, *common_record; /* AllocVec ownership to UI */
#ifdef APKG_FUSION
    pm_common_catalogue *common_catalogue; /* one AllocVec, ownership to UI */
#endif
    unsigned long long common_done, common_total, common_event_sequence;
    unsigned char common_operation_id[16];
    int common_phase;
    int            common_total_known, common_status, common_outcome;
    int            common_profile_saved; /* successful atomic settings write */
    char           note[200];   /* a replacement recovery finished when the root was opened */
    /* JOB_COMMON_UPGRADE_ALL: how many, how many done, failed, the first
       failure's name, and whether a cancel stopped the rest. */
    int            all_n, all_done, all_failed, all_stopped;
    char           all_first[256];
    /* What happened to each name, for the user: updated, not updated and
       why (to try again), changed since it was shown (to confirm again),
       not reached after a stop. Names already current are left out. */
    char           all_report[640];
    /* PM_COMMON_PROGRESS: the engine event's unit and subject, and under
       Update all which name of how many, in which pass (1 planning, 2
       carrying out). */
    char           common_unit[16];
    char           common_subject[128];
    char           all_current[64];
    int            all_at, all_pass;
} pm_msg;

/* Start the worker process for `j`. Returns 0 on success; the worker will
 * send PM_DONE exactly once, whatever happens. -1 when the final message or
 * the process could not be had; nothing was started then. */
int job_start(job *j);
#ifdef APKG_FUSION
pkg_status pm_common_install(job *, pkg_err *);
pkg_status pm_common_channel_query(const char *, const char *, const char *, char **, pkg_err *);
#endif

/* The steps of an install plan as one string, so the worker can tell the
   plan it is about to run from the one the user accepted. */
void plan_signature(const pkg_install_plan *pl, char *out, size_t n);
void job_set_slow(int ms);      /* testing only */
void job_test_nomem(void);      /* testing only */
long job_wait_gone(long report_ms, void (*still)(long ms));

#endif
