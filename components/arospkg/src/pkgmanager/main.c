/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Tomasz Staniak <https://tomaszstaniak.com>
 * Copyright (c) 2026 John Knipper
 *
 * PkgManager -- the Zune front end of apkg. The window of arospkg 0.8 over
 * the common engine: the rows are the one catalogue the enabled Software
 * Sources give (apkg source-search) and what the root has installed, every
 * change is a signed plan made and carried out by the engine in the worker
 * (common_worker.c), and the plan is shown before anything is changed. The
 * only decisions here are what is listed and which button is enabled. */
#include "job.h"
#include "apkg.h"
#include "apkg_client.h"
#include "rexx.h"
#include "rexxcmd.h"
#include "../about.h"
#include "pic.h"
#include "links.h"
#include "pm_sources.h"
#include "pm_plan.h"
#include "pm_present.h"
#include "pm_media.h"
#include "pm_similar.h"
#include <dos/dostags.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/muimaster.h>
#include <proto/graphics.h>
#include <proto/diskfont.h>
#include <proto/workbench.h>
#include <graphics/text.h>
#include <libraries/mui.h>
#include <libraries/gadtools.h>
#include <clib/alib_protos.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <strings.h>
#include <time.h>

#ifndef APKG_FUSION
#error "this PkgManager is built on the common engine: compile with -DAPKG_FUSION"
#endif

/* A text that does not fit its place ends in "..." where Zune can do that
   (MUIA_Text_Shorten, as in MUI 5). A Zune without the attribute ignores it
   and clips the text. Defined here for SDKs whose headers lack it. */
#ifndef MUIA_Text_Shorten
#define MUIA_Text_Shorten            0x80428bbd
#define MUIV_Text_Shorten_ElideRight 5
#endif

#ifdef PM_TEST_VERSION
#define PM_VERSION PM_TEST_VERSION
#else
#define PM_VERSION "0.9.0"
#endif
#define PM_DATE "15.12.2026"

enum { ID_SEARCH = 1, ID_INSTALL, ID_REMOVE, ID_UPDATE, ID_CANCEL, ID_SELECT, ID_FILTER,
       ID_UPGRADE, ID_ROLLBACK, ID_PROCEED, ID_DECLINE, ID_ABOUT, ID_ABOUT_CLOSE, ID_OPEN, ID_RUN, ID_VERIFY,
       ID_SYSUPDATES, ID_MAIN, ID_DETAILS, ID_BACK, ID_QUIT, ID_ROWCLICK, ID_ROWDOUBLE, ID_ONLYINST,
       ID_UPGRADEALL, ID_PREFS, ID_PREFS_CLOSE, ID_SRC_SELECT, ID_SRC_CLICK, ID_SRC_DOUBLE, ID_SRC_ADD,
       ID_SRC_REMOVE, ID_SRC_TOGGLE, ID_SRC_REFRESH, ID_SYS_SET, ID_ADD_OK, ID_ADD_CANCEL, ID_TECH,
       ID_PREV, ID_NEXT, ID_SIMILAR, ID_SIMILAR_GO, ID_SIMILAR_CLOSE };

static Object *app, *win, *menus, *str_search, *lst_side, *lst_sidelist, *txt_view, *lst, *lst_list,
              *gauge, *grp_progress, *btn_cancel,
              *btn_open, *btn_details, *btn_upall, *btn_update,
              *btn_main2, *btn_open2, *btn_remove2, *btn_back, *grp_head,
              *win_confirm, *btn_proceed, *btn_decline, *btn_tech,
              /* The page's pictures: the icon, and the screenshots in a strip */
              *pic_icon2, *pic_car[PM_SHOTS], *grp_car, *virt_car, *grp_carnav, *btn_prev, *btn_next, *txt_caption,
              *win_about, *btn_about_close, *btn_sysupdates,
              *pg_main, *reg_page, *txt_name, *txt_name2, *txt_facts, *txt_sum2, *txt_facts2,
              /* Preferences: Software Sources and System Updates */
              *win_prefs, *reg_prefs, *lst_src, *lst_srclist, *btn_src_add, *btn_src_remove, *btn_src_toggle,
              *btn_src_refresh, *btn_prefs_close, *txt_sys, *cyc_sys, *btn_sys_set,
              /* Add a source */
              *win_add, *str_add_name, *str_add_url, *str_add_id, *btn_add_ok, *btn_add_cancel,
              /* Similar projects, from a project index (pm_similar.h) */
              *win_similar, *str_similar, *txt_similar, *btn_similar, *btn_similar_go, *btn_similar_close;
static int auto_yes;              /* --yes: confirm without asking; for tests */
static int no_auto;               /* --no-auto: nothing is fetched at the start; for tests */
static int no_view;               /* --no-text-view: the plain fallback; for tests */
static job cur;
static struct MsgPort *port;      /* the worker's messages arrive here */
static char root[PKG_MAXPATH] = "SYS:Packages";
static int quit_pending;          /* close asked for while a job ran */
static char last_phase[16]; static int last_can_cancel;
static int confirming;            /* a plan is shown and the window waits for the user */
static int common_waiting;        /* ...a plan the worker made, waiting in the worker */
static int rexx_quit;             /* QUIT arrived with nothing running */
static int start_updates;         /* --updates: open with the Updates view */
static char start_similar[PM_SIMILAR_WORDS + 1]; /* --similar: ask the project index at the start */
static char *common_preview_text; /* the plan shown, AllocVec'd by the worker */
static char *upall_names;         /* Update all: the names, one per line */
static int upall_count;           /* ...and how many */
static char log_path[PKG_MAXPATH];
static char self_program[PKG_MAXPATH];
/* The plan as the user reads it, made from common_preview_text, and which
   of the two the confirmation shows. A plan that would change the running
   system cannot be accepted here (confirm_blocked). */
static char *confirm_readable;
static int confirm_tech, confirm_blocked;
static pm_plan plan_shown;

/* The catalogue's pictures, dates and longer texts (pm_present.h): an
   unsigned presentation layer, kept beside the root (pm_media.h). The
   screenshots' place is sized for the screen (title_font_open). */
static pm_present pres;
#define CAR_GAP 8
static int car_w = 480, car_h = 300;
/* What the kept indexes say about the name whose page is shown. */
static pm_details det;
static char det_name[256];
static char catalogue_url[512] = PM_CATALOGUE_URL;

/* ST_*: the view chosen in the side list; ST_ALL while a category is. */
static int view_state;

/* The catalogue: the sources, their search answer and what is installed,
   read again by every refill; no network. */
static pm_sources srcs;
static pm_apps apps;
static pm_system_source sys_src;
static char cat_line[400];        /* the catalogue's state, first on the status line */

#define MAXJOBS 32
static rx_job jobs[MAXJOBS];
static long next_job = 1;
static rx_job *active;
#define MAXWAITS 16
static struct { rexx_msg *m; long job; char field[24]; } waits[MAXWAITS];

/* Set when the worker starts, cleared only when its PM_DONE was handled. */
static int in_flight;
static int busy_now(void) { return in_flight || confirming; }

static FILE *logf;
static void logline(const char *fmt, ...)
{
    va_list ap;
    if (!logf) return;
    va_start(ap, fmt); vfprintf(logf, fmt, ap); va_end(ap);
    fputc('\n', logf); fflush(logf);
}

/* The views at the top of the side list, then the categories. */
enum { ST_ALL, ST_INSTALLED, ST_UPDATES, ST_RECENT };
/* How many of the newest rows "New and updated" lists, as arospkg 0.8. */
#define RECENT_ROWS 25

/* ------------------------------------------------------------ list display */

/* Each row's pictures, as the list's own images (MUIM_List_CreateImage):
   its small icon, and its button, what a click in the Action column does.
   Made by refill, freed before the rows. */
static APTR   *row_mark, *row_img;
static Object **row_markobj, **row_imgobj;
static int     row_n;
#define ACTION_COLUMN 4
#define ROW_WIDEST_ACTION "Needs restart"

static const char *const glyph_back[12] = {
    "............", ".....#......", "....##......", "...###......", "..##########", ".###########",
    ".###########", "..##########", "...###......", "....##......", ".....#......", "............",
};
static const char *const glyph_on[12] = {
    "############", "#..........#", "#.........##", "#........###", "#.......###.", "##.....###.#",
    "###...###..#", "#.#####....#", "#..###.....#", "#...#......#", "#..........#", "############",
};
static const char *const glyph_off[12] = {
    "############", "#..........#", "#..........#", "#..........#", "#..........#", "#..........#",
    "#..........#", "#..........#", "#..........#", "#..........#", "#..........#", "############",
};

AROS_UFH3S(void, display_func,
    AROS_UFHA(struct Hook *, hook,  A0),
    AROS_UFHA(char **,       array, A2),
    AROS_UFHA(pm_app *,      a,     A1))
{
    AROS_USERFUNC_INIT
    (void)hook;
    if (!a) {
        array[0] = (char *)""; array[1] = (char *)"\33bApplication"; array[2] = (char *)"\33bVersion";
        array[3] = (char *)"\33bRepository"; array[4] = (char *)"\33bAction";
    } else {
        /* One row at a time, drawn before the next: one buffer serves all. */
        static char mark[24], img[24], ver[240];
        long at = (long)(a - apps.v);
        size_t k;
        mark[0] = img[0] = 0;
        if (at >= 0 && at < row_n && row_mark && row_mark[at])
            snprintf(mark, sizeof mark, "\33O[%08lx]", (unsigned long)(IPTR)row_mark[at]);
        else snprintf(mark, sizeof mark, "%s", pm_action_label(a->action));
        if (at >= 0 && at < row_n && row_img && row_img[at])
            snprintf(img, sizeof img, "\33O[%08lx]", (unsigned long)(IPTR)row_img[at]);
        if ((a->action == PM_ACT_UPDATE || a->action == PM_ACT_RESTART) && a->installed_version[0])
            k = (size_t)snprintf(ver, sizeof ver, "%s -> %s", a->installed_version, a->version);
        else k = (size_t)snprintf(ver, sizeof ver, "%s", a->installed && a->installed_version[0] ? a->installed_version : a->version);
        /* In "New and updated" the version says what is new, and since when. */
        if (view_state == ST_RECENT && a->news_kind && k < sizeof ver)
            snprintf(ver + k, sizeof ver - k, "  \33b%s %s\33n", a->news_kind == 1 ? "new" : "updated", a->news_day);
        array[0] = img;
        array[1] = a->name;
        array[2] = ver;
        array[3] = a->source[0] ? a->source : (char *)(a->installed ? "(installed only)" : "-");
        array[4] = mark;
    }
    AROS_USERFUNC_EXIT
}
static struct Hook display_hook;

static void row_images_free(void)
{
    int i;
    for (i = 0; i < row_n; i++) {
        if (row_mark && row_mark[i]) DoMethod(lst_list, MUIM_List_DeleteImage, (IPTR)row_mark[i]);
        if (row_markobj && row_markobj[i]) MUI_DisposeObject(row_markobj[i]);
        if (row_img && row_img[i]) DoMethod(lst_list, MUIM_List_DeleteImage, (IPTR)row_img[i]);
        if (row_imgobj && row_imgobj[i]) MUI_DisposeObject(row_imgobj[i]);
    }
    free(row_mark); free(row_markobj); free(row_img); free(row_imgobj);
    row_mark = NULL; row_markobj = NULL; row_img = NULL; row_imgobj = NULL; row_n = 0;
}

static void row_images_make(void)
{
    int i;
    if (apps.n <= 0) return;
    row_mark = (APTR *)calloc((size_t)apps.n, sizeof *row_mark);
    row_markobj = (Object **)calloc((size_t)apps.n, sizeof *row_markobj);
    row_img = (APTR *)calloc((size_t)apps.n, sizeof *row_img);
    row_imgobj = (Object **)calloc((size_t)apps.n, sizeof *row_imgobj);
    if (!row_mark || !row_markobj || !row_img || !row_imgobj) {
        free(row_mark); free(row_markobj); free(row_img); free(row_imgobj);
        row_mark = NULL; row_markobj = NULL; row_img = NULL; row_imgobj = NULL;
        return;
    }
    row_n = apps.n;
    for (i = 0; i < apps.n; i++) {
        char path[PKG_MAXPATH];
        Object *o;
        if (apps.v[i].action != PM_ACT_NONE && (o = pic_label_button(pm_action_label(apps.v[i].action), ROW_WIDEST_ACTION))) {
            row_mark[i] = (APTR)DoMethod(lst_list, MUIM_List_CreateImage, (IPTR)o, 0);
            if (row_mark[i]) row_markobj[i] = o; else MUI_DisposeObject(o);
        }
        /* The catalogue's small icon of the application, when it is here. */
        if (!pm_media_icon_small(root, apps.v[i].name, path, sizeof path)) continue;
        if (!(o = pic_new(PM_ICON_SMALL_W, PM_ICON_SMALL_H, 0, 1, 0))) continue;
        if (pic_set(o, path, NULL, 0) != 0) { MUI_DisposeObject(o); continue; }
        row_img[i] = (APTR)DoMethod(lst_list, MUIM_List_CreateImage, (IPTR)o, 0);
        if (row_img[i]) row_imgobj[i] = o; else MUI_DisposeObject(o);
    }
}

static Object *main_button(void)
{
    return TextObject,
        MUIA_Frame, MUIV_Frame_Button,
        MUIA_Background, MUII_FILL,
        MUIA_Font, MUIV_Font_Button,
        MUIA_Text_Contents, (IPTR)"Install",
        MUIA_Text_PreParse, (IPTR)"\33c\33b",
        MUIA_InputMode, MUIV_InputMode_RelVerify,
        MUIA_CycleChain, 1,
        MUIA_HorizWeight, 160,
    End;
}

static Object *glyph_button(const char *const *rows_, int size, const char *label, const char *help)
{
    Object *glyph = pic_new(size, size, 0, 0, 0);
    pic_set_glyph(glyph, rows_, size, size);
    return HGroup,
        MUIA_Frame, MUIV_Frame_Button,
        MUIA_Background, MUII_ButtonBack,
        MUIA_InputMode, MUIV_InputMode_RelVerify,
        MUIA_CycleChain, 1,
        MUIA_HorizWeight, 0,
        MUIA_ShortHelp, (IPTR)help,
        Child, (VGroup, Child, VSpace(0), Child, glyph, Child, VSpace(0), End),
        label ? Child : TAG_IGNORE, label ? (IPTR)(TextObject,
            MUIA_Font, MUIV_Font_Button,
            MUIA_Text_Contents, (IPTR)label,
        End) : 0,
    End;
}

/* The package's name in the screen's font, half as large again. */
static struct TextFont *title_font;
static void title_font_open(void)
{
    struct Screen *scr = LockPubScreen(NULL);
    /* Screenshots as large as the screen leaves room for, as arospkg 0.8. */
    if (scr && scr->Height < 700) { car_w = 352; car_h = 220; }
    else if (scr && scr->Height >= 900) { car_w = 640; car_h = 400; }
    if (scr && scr->Font && scr->Font->ta_Name) {
        struct TextAttr ta = *scr->Font;
        ta.ta_YSize = (UWORD)(ta.ta_YSize * 3 / 2);
        title_font = OpenDiskFont(&ta);
    }
    if (scr) UnlockPubScreen(NULL, scr);
}

static Object *name_text(void)
{
    return TextObject,
        MUIA_Font, title_font ? (IPTR)title_font : (IPTR)MUIV_Font_Big,
        MUIA_Text_Contents, (IPTR)"",
        MUIA_Text_PreParse, (IPTR)"\33b",
        MUIA_Text_SetMin, FALSE,
        MUIA_Text_Shorten, MUIV_Text_Shorten_ElideRight,
    End;
}

static Object *summary_text(void)
{
    return TextObject,
        MUIA_Text_Contents, (IPTR)"",
        MUIA_Text_SetMin, FALSE,
        MUIA_Text_Shorten, MUIV_Text_Shorten_ElideRight,
    End;
}

static void status_plain(const char *text)
{
    lk_begin(LK_STATUS);
    lk_add_plain(LK_STATUS, text);
    lk_end(LK_STATUS);
}

static void status(const char *text)
{
    lk_show1(LK_STATUS, text);
}


/* An engine refusal as the Shell prints it: MESSAGE: SUBJECT. */
static void common_err_text(char *out, size_t n, const pkg_err *e, int code)
{
    if (e->summary[0] && e->subject[0]) snprintf(out, n, "%s: %s", e->summary, e->subject);
    else if (e->summary[0]) snprintf(out, n, "%s", e->summary);
    else snprintf(out, n, "refused (status %d)", code);
}

static void err_line(const char *what, const apkg_error *e, int code, char *out, size_t n)
{
    const apkg_error_view *v = e ? apkg_error_get(e) : NULL;
    if (v && v->message.size)
        snprintf(out, n, "%s: %.*s%s%.*s", what, (int)v->message.size, v->message.data,
                 v->subject.size ? ": " : "", (int)v->subject.size, v->subject.data ? v->subject.data : "");
    else snprintf(out, n, "%s (status %d)", what, code);
}

/* ---------------------------------------------------------------- filters */

#define MAXCAT 32
static char  cat_names[MAXCAT][32];
static int   cat_count;
static char  cat_chosen[32];
static char upd_label[48] = "Updates";
static STRPTR state_entries[] = { (STRPTR)"All applications", (STRPTR)"Installed", (STRPTR)upd_label,
                                  (STRPTR)"New and updated", NULL };
#define SIDE_VIEWS 4
#define SIDE_FIRST_CAT (SIDE_VIEWS + 1)
static int only_installed;
static Object *chk_inst;
static APTR side_badge;
static Object *side_badgeobj;
static char last_term[256];

static void top_category(const char *cat, char *out, size_t n)
{
    size_t k = strcspn(cat, "/");
    if (k >= n) k = n - 1;
    memcpy(out, cat, k); out[k] = 0;
}

/* The categories the rows name; rows without one are under the views only. */
static void rebuild_categories(void)
{
    static char title[48];
    int i, n = 0, active_row = view_state;
    for (i = 0; i < apps.n && n < MAXCAT; i++) {
        char top[32]; int j, seen = 0;
        top_category(apps.v[i].category, top, sizeof top);
        if (!top[0]) continue;
        for (j = 0; j < n; j++) if (!strcmp(cat_names[j], top)) { seen = 1; break; }
        if (!seen) snprintf(cat_names[n++], sizeof cat_names[0], "%s", top);
    }
    for (i = 1; i < n; i++) {
        char tmp[32]; int j = i;
        snprintf(tmp, sizeof tmp, "%s", cat_names[i]);
        while (j > 0 && strcmp(cat_names[j - 1], tmp) > 0) { memcpy(cat_names[j], cat_names[j - 1], sizeof tmp); j--; }
        memcpy(cat_names[j], tmp, sizeof tmp);
    }
    cat_count = n;
    SetAttrs(lst_side, MUIA_List_Quiet, TRUE, TAG_DONE);
    DoMethod(lst_side, MUIM_List_Clear);
    if (side_badge) DoMethod(lst_sidelist, MUIM_List_DeleteImage, (IPTR)side_badge);
    if (side_badgeobj) MUI_DisposeObject(side_badgeobj);
    side_badge = NULL; side_badgeobj = NULL;
    snprintf(upd_label, sizeof upd_label, "Updates");
    if (apps.updates + apps.restarts) {
        char num[12];
        snprintf(num, sizeof num, "%d", apps.updates + apps.restarts);
        if ((side_badgeobj = pic_badge(num)) != NULL)
            side_badge = (APTR)DoMethod(lst_sidelist, MUIM_List_CreateImage, (IPTR)side_badgeobj, 0);
        if (side_badge) snprintf(upd_label, sizeof upd_label, "Updates  \33O[%08lx]", (unsigned long)(IPTR)side_badge);
        else {
            if (side_badgeobj) MUI_DisposeObject(side_badgeobj);
            side_badgeobj = NULL;
            snprintf(upd_label, sizeof upd_label, "Updates (%d)", apps.updates + apps.restarts);
        }
    }
    for (i = 0; i < SIDE_VIEWS; i++) DoMethod(lst_side, MUIM_List_InsertSingle, (IPTR)state_entries[i], MUIV_List_Insert_Bottom);
    if (n) DoMethod(lst_side, MUIM_List_InsertSingle, (IPTR)"", MUIV_List_Insert_Bottom);
    for (i = 0; i < n; i++) {
        DoMethod(lst_side, MUIM_List_InsertSingle, (IPTR)cat_names[i], MUIV_List_Insert_Bottom);
        if (cat_chosen[0] && !strcmp(cat_names[i], cat_chosen)) active_row = SIDE_FIRST_CAT + i;
    }
    if (cat_chosen[0] && active_row < SIDE_FIRST_CAT) cat_chosen[0] = 0;
    SetAttrs(lst_side, MUIA_List_Quiet, FALSE, TAG_DONE);
    /* MUIA_NoNotify: setting the active row here must not read as the
       user's choice, which would refill, which comes back here. */
    SetAttrs(lst_side, MUIA_NoNotify, TRUE, MUIA_List_Active, active_row, TAG_DONE);
    snprintf(title, sizeof title, "%s", cat_chosen[0] ? cat_chosen :
             view_state == ST_UPDATES ? "Updates" : (const char *)state_entries[view_state]);
    if (cat_chosen[0] && title[0] >= 'a' && title[0] <= 'z') title[0] = (char)(title[0] - 'a' + 'A');
    SetAttrs(txt_view, MUIA_Text_Contents, (IPTR)title, TAG_DONE);
}

static int passes_filters(const pm_app *a, const char *term)
{
    if (only_installed && !a->installed) return 0;
    if (cat_chosen[0]) {
        char top[32];
        top_category(a->category, top, sizeof top);
        if (strcmp(top, cat_chosen)) return 0;
    }
    if (view_state == ST_INSTALLED && !a->installed) return 0;
    if (view_state == ST_UPDATES && a->action != PM_ACT_UPDATE && a->action != PM_ACT_RESTART) return 0;
    if (view_state == ST_RECENT && !a->news_rank) return 0;
    return pm_app_matches(a, term);
}

/* ------------------------------------------------------------------ rows */

static long long now_utc(void)
{
    return (long long)time(NULL);
}

static void sources_read(void)
{
    char *text = NULL;
    apkg_error *e = NULL;
    memset(&srcs, 0, sizeof srcs);
    if (apkg_client_source_list_format(root, 0, &text, &e) == APKG_OK && pm_sources_parse(text, &srcs) != 0)
        logline("source list: unexpected line");
    apkg_client_text_free(text); apkg_error_free(e);
    text = NULL; e = NULL;
    if (apkg_client_system_source_get(root, 0, &text, &e) != APKG_OK || pm_system_parse(text, &sys_src) != 0)
        memset(&sys_src, 0, sizeof sys_src);
    apkg_client_text_free(text); apkg_error_free(e);
}

/* What the root has installed, as pm_apps_build reads it. */
static char *installed_lines(apkg_status *code)
{
    pm_common_installed *in = NULL;
    size_t total = 1, i, k = 0;
    char *out;
    *code = pm_common_installed_read(root, NULL, &in, NULL);
    if (*code) return NULL;
    for (i = 0; i < in->count; i++)
        total += in->rows[i].view.name.value.size + strlen(in->rows[i].version_label ? in->rows[i].version_label : "")
                 + (in->rows[i].summary ? strlen(in->rows[i].summary) : 0)
                 + (in->rows[i].category ? strlen(in->rows[i].category) : 0) + 4;
    out = malloc(total);
    if (!out) { FreeVec(in); *code = APKG_NOMEM; return NULL; }
    out[0] = 0;
    for (i = 0; i < in->count; i++) {
        const pm_common_installed_row *r = &in->rows[i];
        k += (size_t)snprintf(out + k, total - k, "%.*s\t%s\t%s\t%s\n", (int)r->view.name.value.size,
                              r->view.name.value.data, r->version_label ? r->version_label : "",
                              r->summary ? r->summary : "", r->category ? r->category : "");
    }
    FreeVec(in);
    return out;
}

/* The presentation layer onto the rows: the day each became news when the
   catalogue has the row's exact version, the rows of "New and updated", and
   a summary or category where the signed index has none. Decides nothing. */
static void present_apply(void)
{
    const char **days;
    int *order, i, n;
    if (!pres.n || apps.n <= 0) return;
    days = (const char **)calloc((size_t)apps.n, sizeof *days);
    order = (int *)calloc((size_t)apps.n, sizeof *order);
    for (i = 0; i < apps.n; i++) {
        pm_app *a = &apps.v[i];
        int exact = 0;
        const pm_prec *r = pm_present_find(&pres, a->name, a->source[0] ? a->version : a->installed_version, &exact);
        if (!r) continue;
        if (exact) a->news_kind = pm_present_news(r, a->news_day);
        if (!a->summary[0]) snprintf(a->summary, sizeof a->summary, "%s", r->summary);
        if (!a->category[0]) snprintf(a->category, sizeof a->category, "%s", r->category);
        if (days && a->news_kind && a->source[0]) days[i] = a->news_day;
    }
    if (days && order) {
        n = pm_present_recent(days, apps.n, RECENT_ROWS, order);
        for (i = 0; i < n; i++) apps.v[order[i]].news_rank = i + 1;
    }
    free(days); free(order);
}

static void present_load(void)
{
    pm_present_free(&pres);
    if (pm_media_load(root, &pres) != 0) logline("pictures and dates: none kept yet");
    else logline("pictures and dates: %d records for %s %s", pres.n, pm_present_arch(), pm_present_abi());
}

static void catalogue_read(void)
{
    char *json = NULL, *inst;
    apkg_error *e = NULL;
    apkg_status sc, ic;
    int enabled = 0, kept = 0, i, newest_at = -1;
    long long newest = -1;
    pm_apps_free(&apps);
    sources_read();
    for (i = 0; i < srcs.n; i++) {
        long long at = pm_utc_seconds(srcs.v[i].fetched);
        if (!srcs.v[i].enabled) continue;
        enabled++;
        if (srcs.v[i].has_index) kept++;
        if (at > newest) { newest = at; newest_at = i; }
    }
    sc = enabled ? apkg_client_source_search(root, "", 1, &json, &e) : APKG_NOT_FOUND;
    inst = installed_lines(&ic);
    if (pm_apps_build(sc == APKG_OK ? json : NULL, inst, &apps) != 0) {
        logline("catalogue: the search answer could not be read");
        pm_apps_build(NULL, inst, &apps);
    }
    present_apply();
    if (!srcs.n)
        snprintf(cat_line, sizeof cat_line, "\33bNo Software Sources\33n -- add one in Settings > Preferences.");
    else if (!enabled)
        snprintf(cat_line, sizeof cat_line, "\33bEvery Software Source is disabled\33n -- see Settings > Preferences.");
    else if (sc != APKG_OK) {
        char why[300];
        err_line("the catalogue cannot be read", e, sc, why, sizeof why);
        snprintf(cat_line, sizeof cat_line, "\33b%s\33n -- choose Refresh.", why);
    } else if (!kept)
        snprintf(cat_line, sizeof cat_line, "\33bNo index fetched yet\33n -- choose Refresh.");
    else {
        char age[96] = "";
        size_t k;
        if (newest_at >= 0) pm_source_freshness(&srcs.v[newest_at], now_utc(), age, sizeof age);
        k = (size_t)snprintf(cat_line, sizeof cat_line, "%d of %d source%s enabled%s%s. ", enabled, srcs.n,
                             srcs.n == 1 ? "" : "s", age[0] ? ", newest index " : "", age);
        if (!apps.updates) k += (size_t)snprintf(cat_line + k, sizeof cat_line - k, "Installed applications are up to date.");
        else k += (size_t)snprintf(cat_line + k, sizeof cat_line - k, "\33b%d update%s available\33n: Update all installs %s.",
                                   apps.updates, apps.updates == 1 ? "" : "s", apps.updates == 1 ? "it" : "them");
        if (apps.restarts && k < sizeof cat_line)
            snprintf(cat_line + k, sizeof cat_line - k, " \33b%d system update%s\33n need%s a restart.", apps.restarts,
                     apps.restarts == 1 ? "" : "s", apps.restarts == 1 ? "s" : "");
    }
    if (ic != APKG_OK && ic != APKG_NOT_FOUND) {
        size_t k = strlen(cat_line);
        snprintf(cat_line + k, sizeof cat_line - k, " The installed packages cannot be read (status %d).", (int)ic);
    }
    logline("catalogue: sources=%d enabled=%d kept=%d search=%d installed=%d rows=%d updates=%d",
            srcs.n, enabled, kept, (int)sc, (int)ic, apps.n, apps.updates);
    apkg_client_text_free(json); apkg_error_free(e); free(inst);
}

static void status_list(const char *msg)
{
    static char both[700];
    snprintf(both, sizeof both, "%s  %s", cat_line, msg);
    status(both);
}

static void show_detail(void);

/* Read the sources, the catalogue and the root again, and show the rows
 * that pass the filters, keeping `keep` selected. */
static void refill(const char *term, const char *keep, const char *why)
{
    int i, rank, again = -1, shown = 0, inst = 0;
    char msg[400];
    SetAttrs(lst, MUIA_List_Quiet, TRUE, TAG_DONE);
    DoMethod(lst, MUIM_List_Clear);
    row_images_free();
    det_name[0] = 0;                /* the kept indexes may have changed */
    catalogue_read();
    row_images_make();
    rebuild_categories();
    for (i = 0; i < apps.n; i++) if (apps.v[i].installed) inst++;
    /* "New and updated" lists by day, newest first; the others by name. */
    for (rank = view_state == ST_RECENT ? 1 : 0; rank <= (view_state == ST_RECENT ? RECENT_ROWS : 0); rank++)
        for (i = 0; i < apps.n; i++) {
            if (rank && apps.v[i].news_rank != rank) continue;
            if (!passes_filters(&apps.v[i], term)) continue;
            DoMethod(lst, MUIM_List_InsertSingle, (IPTR)&apps.v[i], MUIV_List_Insert_Bottom);
            if (keep && !strcmp(apps.v[i].name, keep)) again = shown;
            shown++;
        }
    logline("refill (%s) term=\"%s\" rows=%d shown=%d installed=%d keep=%s", why, term ? term : "",
            apps.n, shown, inst, keep ? keep : "-");
    if (!apps.n) snprintf(msg, sizeof msg, "nothing to list");
    else if (shown == 0 && view_state == ST_UPDATES) snprintf(msg, sizeof msg, "%s", inst ? "no updates" : "nothing is installed");
    else if (shown == 0 && view_state == ST_RECENT)
        snprintf(msg, sizeof msg, "%s", pres.n ? "nothing new with a known date" :
                 "no dates yet: the catalogue of pictures and dates is fetched with Refresh");
    else if (shown == 0)
        snprintf(msg, sizeof msg, "no %sapplications match%s%s%s", only_installed ? "installed " : "",
                 term && *term ? " \"" : "", term && *term ? term : "", term && *term ? "\"" : "");
    else snprintf(msg, sizeof msg, "%d application%s%s%s%s", shown, shown == 1 ? "" : "s",
                  shown < apps.n ? " shown" : "", term && *term ? " matching " : "", term && *term ? term : "");
    status_list(msg);
    SetAttrs(lst, MUIA_List_Quiet, FALSE, TAG_DONE);
    DoMethod(lst_list, MUIM_List_Redraw, MUIV_List_Redraw_All);
    if (again >= 0) SetAttrs(lst, MUIA_List_Active, again, TAG_DONE);
    show_detail();
}

static pm_app *selected(void)
{
    IPTR act = (IPTR)MUIV_List_Active_Off; pm_app *a = NULL;
    GetAttr(MUIA_List_Active, lst, &act);
    if ((LONG)act == MUIV_List_Active_Off) return NULL;
    DoMethod(lst, MUIM_List_GetEntry, act, (IPTR)&a);
    return a;
}

static void refill_keep(const char *why)
{
    IPTR t = 0; pm_app *a = selected(); char keep[256] = "";
    if (a) snprintf(keep, sizeof keep, "%s", a->name);
    GetAttr(MUIA_String_Contents, str_search, &t);
    refill((const char *)t, keep[0] ? keep : NULL, why);
}

static void search_acknowledged(void)
{
    IPTR t = 0;
    GetAttr(MUIA_String_Contents, str_search, &t);
    if (!strcmp((const char *)t, last_term)) return;
    snprintf(last_term, sizeof last_term, "%s", (const char *)t);
    refill_keep("search");
}

/* The buttons of the selected application, under the list and on its page. */
static int main_action;
static struct { int install, run, upgrade, rollback, verify, open, remove, restart; } can;

static void show_actions(int off)
{
    pm_app *a = selected();
    const char *label = can.upgrade ? "Update" : can.restart ? "Needs restart" : can.install ? "Install" : can.run ? "Run"
                      : a && a->installed ? "Run" : "Install";
    main_action = can.upgrade ? ID_UPGRADE : can.restart ? 0 : can.install ? ID_INSTALL : can.run ? ID_RUN : 0;
    {
        /* The page's header is laid out again when its buttons change. */
        static int was_open = -1, was_remove = -1;
        static const char *was_label;
        int change = was_open != !!can.open || was_remove != !!can.remove || was_label != label;
        if (change) DoMethod(grp_head, MUIM_Group_InitChange);
        SetAttrs(btn_main2, MUIA_Text_Contents, (IPTR)label, MUIA_Disabled, off || !main_action, TAG_DONE);
        SetAttrs(btn_open2,   MUIA_ShowMe, can.open, MUIA_Disabled, off, TAG_DONE);
        SetAttrs(btn_remove2, MUIA_ShowMe, can.remove, MUIA_Disabled, off, TAG_DONE);
        if (change) DoMethod(grp_head, MUIM_Group_ExitChange);
        was_open = !!can.open; was_remove = !!can.remove; was_label = label;
    }
    SetAttrs(btn_open,    MUIA_ShowMe, can.open, MUIA_Disabled, off, TAG_DONE);
    SetAttrs(btn_details, MUIA_Disabled, !a, TAG_DONE);
    DoMethod(menus, MUIM_SetUData, ID_DETAILS,  MUIA_Menuitem_Enabled, a != NULL);
    DoMethod(menus, MUIM_SetUData, ID_INSTALL,  MUIA_Menuitem_Enabled, !off && can.install);
    DoMethod(menus, MUIM_SetUData, ID_RUN,      MUIA_Menuitem_Enabled, !off && can.run);
    DoMethod(menus, MUIM_SetUData, ID_UPGRADE,  MUIA_Menuitem_Enabled, !off && can.upgrade);
    DoMethod(menus, MUIM_SetUData, ID_ROLLBACK, MUIA_Menuitem_Enabled, !off && can.rollback);
    DoMethod(menus, MUIM_SetUData, ID_VERIFY,   MUIA_Menuitem_Enabled, !off && can.verify);
    DoMethod(menus, MUIM_SetUData, ID_OPEN,     MUIA_Menuitem_Enabled, !off && can.open);
    DoMethod(menus, MUIM_SetUData, ID_REMOVE,   MUIA_Menuitem_Enabled, !off && can.remove);
    DoMethod(menus, MUIM_SetUData, ID_UPDATE,   MUIA_Menuitem_Enabled, !off);
    SetAttrs(btn_upall,  MUIA_ShowMe, apps.updates > 0, MUIA_Disabled, off, TAG_DONE);
    SetAttrs(btn_update, MUIA_Disabled, off, TAG_DONE);
    DoMethod(menus, MUIM_SetUData, ID_UPGRADEALL, MUIA_Menuitem_Enabled, !off && apps.updates > 0);
}

static const char *page_titles[] = { "About", "Details", NULL };

static int page_is_open(void)
{
    IPTR at = 0;
    GetAttr(MUIA_Group_ActivePage, pg_main, &at);
    return at == 1;
}

/* ------------------------------------------------------------ pictures */

/* What the drawer of pictures holds for the selected application (local
 * files only). The screenshots of the catalogue are fetched by the worker
 * the first time the application's page is opened. Every place a picture
 * goes has a fixed size, so a missing one changes no layout. */
static pm_media_files media_now;
static char media_id[256];
static int shot_now;
static char caption[200];

static void show_shot(int i)
{
    if (i < 0 || i >= media_now.nshots) return;
    shot_now = i;
    /* The strip moves so that this picture starts at its left edge. */
    SetAttrs(virt_car, MUIA_Virtgroup_Left, i * (car_w + CAR_GAP), TAG_DONE);
    snprintf(caption, sizeof caption, "\33c%s%s(%d of %d)", media_now.caption[i],
             media_now.caption[i][0] ? "  " : "", i + 1, media_now.nshots);
    SetAttrs(txt_caption, MUIA_Text_Contents, (IPTR)caption, TAG_DONE);
    SetAttrs(btn_prev, MUIA_Disabled, i == 0, TAG_DONE);
    SetAttrs(btn_next, MUIA_Disabled, i + 1 >= media_now.nshots, TAG_DONE);
}

static const pm_prec *present_of(const pm_app *a, int *exact)
{
    if (exact) *exact = 0;
    return a ? pm_present_find(&pres, a->name, a->source[0] ? a->version : a->installed_version, exact) : NULL;
}

static void show_media(const pm_app *a)
{
    int i, same = a && !strcmp(media_id, a->name);
    if (!pic_icon2) return;
    if (!a) { memset(&media_now, 0, sizeof media_now); media_id[0] = 0; }
    else pm_media_get(root, a->name, present_of(a, NULL), &media_now);
    if (!same) shot_now = 0;
    snprintf(media_id, sizeof media_id, "%s", a ? a->name : "");
    pic_set(pic_icon2, media_now.icon, NULL, 0);
    /* The strip holds the pictures there are; without any it is not in the
       page and the text below has the room. */
    DoMethod(virt_car, MUIM_Group_InitChange);
    for (i = 0; i < PM_SHOTS; i++) {
        int on = i < media_now.nshots && pic_set(pic_car[i], media_now.shot[i], NULL, 0) == 0;
        if (!on) pic_set(pic_car[i], "", NULL, 0);
        SetAttrs(pic_car[i], MUIA_ShowMe, on, TAG_DONE);
    }
    DoMethod(virt_car, MUIM_Group_ExitChange);
    SetAttrs(grp_car, MUIA_ShowMe, media_now.nshots > 0, TAG_DONE);
    SetAttrs(grp_carnav, MUIA_ShowMe, media_now.nshots > 0, TAG_DONE);
    if (media_now.nshots) show_shot(shot_now < media_now.nshots ? shot_now : 0);
}

static rx_job *begin(job_kind kind, const char *pkg, const char *origin);
static void gallery_fetch(const pm_app *a);
static void show_detail(void);

static void page_open(int tab)
{
    pm_app *a = selected();
    if (!a) return;
    if (tab >= 0) SetAttrs(reg_page, MUIA_Group_ActivePage, tab, TAG_DONE);
    SetAttrs(pg_main, MUIA_Group_ActivePage, 1, TAG_DONE);
    /* The page reads more than the line under the list: again, now. */
    show_detail();
    DoMethod(grp_head, MUIM_Group_InitChange);
    DoMethod(grp_head, MUIM_Group_ExitChange);
    if (media_now.nshots) show_shot(shot_now < media_now.nshots ? shot_now : 0);
    logline("page of %s opened, tab %d, pictures %d%s", a->name, tab, media_now.nshots, media_now.due ? ", gallery due" : "");
    if (media_now.due && !busy_now() && !no_auto) gallery_fetch(a);
}

static void page_close(void)
{
    SetAttrs(pg_main, MUIA_Group_ActivePage, 0, TAG_DONE);
}

/* The last Verify, shown in the Details of the package it was made for. */
static struct { char name[256]; char *text; } last_verify;

static const pm_source *source_of(const pm_app *a)
{
    return a && a->source[0] ? pm_sources_find(&srcs, a->source) : NULL;
}

/* What the kept indexes say about the selected name: read when its page is
   shown, and kept until another name is or the list is read again. */
static const pm_offer *offer_of(const pm_app *a)
{
    char *json = NULL;
    if (!a || !a->source[0]) return NULL;
    if (strcmp(det_name, a->name)) {
        memset(&det, 0, sizeof det);
        snprintf(det_name, sizeof det_name, "%s", a->name);
        if (apkg_client_source_details(root, a->name, &json, NULL) != APKG_OK || pm_details_parse(json, &det) != 0)
            logline("details of %s: not read", a->name);
        apkg_client_text_free(json);
    }
    return pm_details_chosen(&det);
}

typedef struct { char *out; size_t n, k; } text_buf;
static void tb_add(text_buf *b, const char *fmt, ...)
{
    va_list ap;
    int w;
    if (b->k + 1 >= b->n) return;
    va_start(ap, fmt);
    w = vsnprintf(b->out + b->k, b->n - b->k, fmt, ap);
    va_end(ap);
    if (w > 0) b->k = (size_t)w >= b->n - b->k ? b->n - 1 : b->k + (size_t)w;
}

/* Under the list one line for the selected application; on its page "About"
 * (what it is, its version, size, licence and links, where it comes from,
 * who signed it, whether it is built for this system, and the catalogue's
 * dates and notes) and "Details" (the engine's inspection of the installed
 * package, as apkg info prints it). */
static void show_detail(void)
{
    static char head[900], about[6000], phead[800], name[260], sum[220];
    char ver[240], size[32] = "";
    pm_app *a = selected();
    const pm_source *s;
    const pm_offer *o = NULL;
    const pm_prec *r;
    int exact = 0, page = page_is_open();
    char *info = NULL;
    text_buf b;
    memset(&can, 0, sizeof can);
    if (!a) {
        SetAttrs(txt_name,  MUIA_Text_Contents, (IPTR)"", TAG_DONE);
        SetAttrs(txt_name2, MUIA_Text_Contents, (IPTR)"", TAG_DONE);
        SetAttrs(txt_facts, MUIA_Text_Contents, (IPTR)"", TAG_DONE);
        SetAttrs(txt_sum2,  MUIA_Text_Contents, (IPTR)"", TAG_DONE);
        SetAttrs(txt_facts2, MUIA_Text_Contents, (IPTR)"\n", TAG_DONE);
        lk_show1(LK_PKGABOUT, "");
        lk_show1(LK_DETAIL, "");
        show_media(NULL);
        show_actions(busy_now());
        return;
    }
    s = source_of(a);
    r = present_of(a, &exact);
    if (page) o = offer_of(a);
    if (o && o->archive_bytes) pm_size_text(o->archive_bytes, size, sizeof size);
    else if (r && exact && r->size > 0) pm_size_text((unsigned long long)r->size, size, sizeof size);
    if (a->action == PM_ACT_UPDATE) snprintf(ver, sizeof ver, "%s, %s available", a->installed_version, a->version);
    else if (a->action == PM_ACT_RESTART)
        snprintf(ver, sizeof ver, "%s, %s at the next restart", a->installed_version, a->version);
    else snprintf(ver, sizeof ver, "%s", a->installed && a->installed_version[0] ? a->installed_version : a->version);
    snprintf(head, sizeof head, "%s \267 %s%s%s%s%s", ver, a->installed ? "installed" : "not installed",
             a->source[0] ? " \267 from " : "", a->source, a->authority[0] ? ", signed by " : "", a->authority);
    snprintf(phead, sizeof phead, "%s \267 %s%s%s\n%s", ver, a->installed ? "installed" : "not installed",
             size[0] ? " \267 download " : "", size, pm_state_text(a->state));
    snprintf(name, sizeof name, "%s", a->name);
    snprintf(sum, sizeof sum, "%s", a->summary);
    SetAttrs(txt_name,  MUIA_Text_Contents, (IPTR)name, TAG_DONE);
    SetAttrs(txt_name2, MUIA_Text_Contents, (IPTR)name, TAG_DONE);
    SetAttrs(txt_facts, MUIA_Text_Contents, (IPTR)head, TAG_DONE);
    SetAttrs(txt_sum2,  MUIA_Text_Contents, (IPTR)sum, TAG_DONE);
    SetAttrs(txt_facts2, MUIA_Text_Contents, (IPTR)phead, TAG_DONE);
    if (page) show_media(a);

    b.out = about; b.n = sizeof about; b.k = 0; about[0] = 0;
    if (a->summary[0]) tb_add(&b, "%s\n\n", a->summary);
    tb_add(&b, "\33bVersion:\33n %s", a->version[0] ? a->version : a->installed_version);
    if (a->revision) tb_add(&b, " (revision %llu)", a->revision);
    if (a->action == PM_ACT_UPDATE) tb_add(&b, " -- installed: %s, so an update is available", a->installed_version);
    else if (a->action == PM_ACT_RESTART) tb_add(&b, " -- installed: %s; the update waits for a restart", a->installed_version);
    else if (a->installed) tb_add(&b, " -- installed");
    tb_add(&b, "\n");
    if (size[0]) tb_add(&b, "\33bDownload:\33n %s\n", size);
    if (o && o->license[0]) tb_add(&b, "\33bLicence:\33n %s\n", o->license);
    else if (r && exact && r->license[0]) tb_add(&b, "\33bLicence:\33n %s\n", r->license);
    if (o && o->repository[0]) tb_add(&b, "\33bWebsite:\33n %s\n", o->repository);
    else if (r && r->project[0]) tb_add(&b, "\33bWebsite:\33n %s\n", r->project);
    if (a->category[0]) tb_add(&b, "\33bCategory:\33n %s\n", a->category);
    if (!strcmp(a->state, "unavailable")) tb_add(&b, "\33bCompatibility:\33n no build for this system\n");
    else if (o) tb_add(&b, "\33bCompatibility:\33n %s (%s)\n", o->target_matches ? "built for this system" : "built for another system", o->target);
    else if (a->source[0] || a->installed) tb_add(&b, "\33bCompatibility:\33n built for this system (see Details)\n");
    if (r && exact && (r->runs_on[0] || r->not_on[0]))
        tb_add(&b, "\33bTested on:\33n %s%s%s\n", r->runs_on[0] ? r->runs_on : "-", r->not_on[0] ? "; does not run on " : "", r->not_on);
    if (r && exact && r->tested[0]) tb_add(&b, "\33bRuntime test:\33n %s\n", r->tested);
    tb_add(&b, "\33bRepository:\33n %s", a->source[0] ? a->source : "no enabled Software Source offers it");
    if (s) tb_add(&b, " -- %s", s->endpoint);
    tb_add(&b, "\n");
    if (a->authority[0]) tb_add(&b, "\33bPublisher:\33n %s\n", a->authority);
    if (o)
        tb_add(&b, "\33bSignature:\33n %s; %s\n",
               !strcmp(o->signature, "valid") ? "verified" : !strcmp(o->signature, "absent") ? "none" : o->signature,
               !strcmp(o->trust, "accepted") ? "the publisher is accepted by this system's policy"
               : !strcmp(o->trust, "rejected") ? "the publisher is NOT accepted by this system's policy"
                                               : "the publisher's standing is not known");
    else if (a->source[0] && !strcmp(a->state, "install"))
        tb_add(&b, "\33bSignature:\33n verified when it is installed; the publisher is accepted by this system's policy\n");
    if (a->also[0]) tb_add(&b, "\33bAlso offered by:\33n %s\n", a->also);
    if (r && exact && (r->app_first_added[0] || r->updated[0])) {
        tb_add(&b, "\33bPublished:\33n");
        if (r->app_first_added[0]) tb_add(&b, " first %s", r->app_first_added);
        if (r->updated[0]) tb_add(&b, "%s this version %s", r->app_first_added[0] ? ";" : "", r->updated);
        tb_add(&b, "\n");
    }
    if (r && exact && r->review[0]) tb_add(&b, "\33bReview:\33n %s\n", r->review);
    if (pm_state_text(a->state)[0]) tb_add(&b, "\n%s\n", pm_state_text(a->state));
    if (r && exact && r->notes[0]) tb_add(&b, "\n\33bNotes\33n\n%s\n", r->notes);
    if (r) tb_add(&b, "\nPictures, dates, notes, review and test reports come from the arospkg catalogue. They are "
                      "not part of the signed package and decide nothing about it.\n");
    lk_show1(LK_PKGABOUT, about);

    /* Details: the engine's own inspection, target (CPU and ABI) included. */
    lk_begin(LK_DETAIL);
    if (a->installed && last_verify.text && !strcmp(last_verify.name, a->name)) {
        lk_add_report(LK_DETAIL, last_verify.text);
        lk_add_plain(LK_DETAIL, "\n\n");
    }
    if (a->installed && apkg_client_info(root, a->name, NULL, &info, NULL) == APKG_OK && info)
        lk_add_report(LK_DETAIL, info);
    else if (a->installed)
        lk_add_plain(LK_DETAIL, "The installed package could not be inspected.");
    else {
        char text[1400];
        snprintf(text, sizeof text, "name %s\nversion %s\nrevision %llu\nsource %s\naddress %s\nchannel %s\npublisher %s\n"
                 "state %s\ntarget %s\n",
                 a->name, a->version, a->revision, a->source, s ? s->endpoint : "-", s ? s->channel : "-",
                 a->authority[0] ? a->authority : "-", a->state, o ? o->target : "this system's");
        lk_add_report(LK_DETAIL, text);
    }
    lk_end(LK_DETAIL);
    apkg_client_text_free(info);

    can.install = a->action == PM_ACT_INSTALL;
    can.upgrade = a->action == PM_ACT_UPDATE;
    can.restart = a->action == PM_ACT_RESTART;
    can.run = can.open = can.verify = can.remove = can.rollback = a->installed;
    show_actions(busy_now());
}

/* Open folder: the drawer the engine records for the package. */
static void open_folder(const char *name)
{
    char *folder = NULL, line[PKG_MAXPATH + 200];
    apkg_error *e = NULL;
    apkg_status code = apkg_client_folder(root, name, &folder, &e);
    if (code == APKG_OK) {
        struct Library *WorkbenchBase = OpenLibrary((CONST_STRPTR)"workbench.library", 0);
        BOOL opened = FALSE;
        if (WorkbenchBase) { opened = OpenWorkbenchObjectA((STRPTR)folder, NULL); CloseLibrary(WorkbenchBase); }
        snprintf(line, sizeof line, opened ? "opened %s" : "could not open %s", folder);
    } else err_line("the folder is not known", e, code, line, sizeof line);
    logline("open folder %s: %s", name, line);
    status(line);
    apkg_client_text_free(folder); apkg_error_free(e);
}

/* ------------------------------------------------------------------ jobs */

static void prefs_busy(void);

static void busy(int on)
{
    SetAttrs(btn_cancel,  MUIA_Disabled, TRUE, TAG_DONE);
    SetAttrs(gauge, MUIA_Gauge_Current, 0, MUIA_Gauge_InfoText, (IPTR)(on ? "starting" : ""), TAG_DONE);
    SetAttrs(grp_progress, MUIA_ShowMe, on, TAG_DONE);
    if (on) show_actions(1); else show_detail();
    prefs_busy();
    SetAttrs(btn_similar_go, MUIA_Disabled, on, TAG_DONE);
}

static const char *opname(job_kind k)
{
    switch (k) {
    case JOB_COMMON_SOURCE_INSTALL: return "install";
    case JOB_REMOVE: return "remove";
    case JOB_UPGRADE: return "upgrade";
    case JOB_ROLLBACK: return "rollback";
    case JOB_CHECK_RELEASE: return "check";
    case JOB_VERIFY: return "verify";
    case JOB_RUN: return "run";
    case JOB_COMMON_SELF_UPDATE: return "self-update";
    case JOB_COMMON_SOURCES_REFRESH: return "update";
    case JOB_COMMON_UPGRADE_ALL: return "upgrade-all";
    case JOB_COMMON_SOURCE_ADD: return "source-add";
    case JOB_COMMON_SOURCE_REMOVE: return "source-remove";
    case JOB_PRESENT_FETCH: return "pictures";
    case JOB_PRESENT_GALLERY: return "screenshots";
    case JOB_SIMILAR: return "similar";
    default: return "none";
    }
}

static rx_job *find_job(long id)
{
    rx_job *j;
    if (id <= 0) id = next_job - 1;
    if (id <= 0 || id >= next_job || id < next_job - MAXJOBS) return NULL;
    j = &jobs[(id - 1) % MAXJOBS];
    return j->id == id ? j : NULL;
}

static void reply_job(rexx_msg *m, const rx_job *j, const char *field);

/* A job becomes final exactly once, here; every waiting script is told. */
static void finish(rx_job *j, rx_jobstate st, const char *error, const char *message)
{
    int i;
    j->state = st;
    j->can_cancel = 0;
    snprintf(j->error, sizeof j->error, "%s", error ? error : "");
    snprintf(j->message, sizeof j->message, "%s", message ? message : "");
    logline("job %ld %s %s %s%s%s%s%s", j->id, j->op, j->package[0] ? j->package : "-",
            rx_statename(st), j->error[0] ? " " : "", j->error, j->message[0] ? ": " : "", j->message);
    for (i = 0; i < MAXWAITS; i++)
        if (waits[i].m && waits[i].job == j->id) {
            rexx_msg *m = waits[i].m;
            waits[i].m = NULL;
            reply_job(m, j, waits[i].field);
        }
    if (j == active) active = NULL;
}

/* What the worker is to do it on: a package or source name, and for a new
   source or the update of arospkg its address and channel id; for the
   screenshots of an application, its version. */
typedef struct { const char *id, *endpoint, *channel, *version; } job_args;

static int start(job_kind kind, const job_args *ja)
{
    if (in_flight) return -1;
    memset(&cur, 0, sizeof cur);
    cur.seq = active ? active->id : 0;
    if (ja && ja->id && strlen(ja->id) >= sizeof cur.id) return -1;
    snprintf(cur.id, sizeof cur.id, "%s", ja && ja->id ? ja->id : "");
    snprintf(cur.root, sizeof cur.root, "%s", root);
    snprintf(cur.current, sizeof cur.current, "%s", PM_VERSION);
    cur.reply = port;
    switch (kind) {
    case JOB_REMOVE: case JOB_ROLLBACK:
        /* Through the shared action table, as apkg remove and apkg
           rollback-last: the argument is the package's name. */
        cur.common_action = kind == JOB_REMOVE ? APKG_CLIENT_REMOVE : APKG_CLIENT_ROLLBACK_LAST;
        snprintf(cur.common_package, sizeof cur.common_package, "%s", cur.id);
        kind = JOB_COMMON_INSTALL;
        break;
    case JOB_UPGRADE: kind = JOB_COMMON_SOURCE_INSTALL; break;
    case JOB_COMMON_SOURCE_ADD: case JOB_COMMON_SELF_UPDATE: case JOB_CHECK_RELEASE:
        if (!ja || !ja->endpoint || !ja->channel) return -1;
        snprintf(cur.common_package, sizeof cur.common_package, "%s", ja->endpoint);
        snprintf(cur.common_pool, sizeof cur.common_pool, "%s", ja->channel);
        if (kind != JOB_COMMON_SOURCE_ADD) {
            snprintf(cur.common_executable, sizeof cur.common_executable, "%s", self_program);
            cur.common_action = kind == JOB_CHECK_RELEASE;
        }
        break;
    case JOB_COMMON_UPGRADE_ALL: cur.common_names = upall_names; break;
    case JOB_PRESENT_FETCH: case JOB_PRESENT_GALLERY:
        /* Not the engine's: the catalogue's pictures and dates. */
        cur.run = pm_media_job;
        snprintf(cur.index_url, sizeof cur.index_url, "%s", catalogue_url);
        if (ja && ja->version) snprintf(cur.common_pool, sizeof cur.common_pool, "%s", ja->version);
        break;
    case JOB_SIMILAR:
        /* The engine's request to a project index: the words and the
           index's URL template. No root is opened. */
        if (!ja || !ja->endpoint || !ja->channel || strlen(ja->channel) >= sizeof cur.index_url) return -1;
        cur.run = pm_similar_job;
        snprintf(cur.common_package, sizeof cur.common_package, "%s", ja->endpoint);
        snprintf(cur.index_url, sizeof cur.index_url, "%s", ja->channel);
        break;
    default: break;
    }
    cur.kind = kind;
    if (apkg_cancel_create(&cur.common_cancel) != APKG_OK) return -1;
    last_phase[0] = 0; last_can_cancel = 0;
    busy(1);
    status(kind == JOB_COMMON_SOURCE_INSTALL || kind == JOB_COMMON_INSTALL || kind == JOB_COMMON_SOURCE_REMOVE
               ? "working out the plan..." :
           kind == JOB_COMMON_SOURCES_REFRESH ? "fetching the indexes of the Software Sources..." :
           kind == JOB_COMMON_UPGRADE_ALL ? "working out the plan of every update..." :
           kind == JOB_PRESENT_FETCH ? "fetching the catalogue's pictures and dates..." :
           kind == JOB_PRESENT_GALLERY ? "fetching the screenshots..." :
           kind == JOB_SIMILAR ? "asking the project index..." :
           kind == JOB_VERIFY ? "checking the installed files..." :
           kind == JOB_RUN ? "starting..." :
           kind == JOB_COMMON_SOURCE_ADD ? "reading the new source..." :
           kind == JOB_CHECK_RELEASE ? "asking the Software Source for a newer arospkg..." :
           kind == JOB_COMMON_SELF_UPDATE ? "looking for a newer arospkg..." : "working...");
    if (job_start(&cur) != 0) {
        apkg_cancel_free(cur.common_cancel); cur.common_cancel = NULL;
        busy(0); status("could not start the worker"); return -1;
    }
    in_flight = 1;
    /* The catalogue's pictures are fetched file by file, and the cancel
       flag is read between them, at any time. */
    if (kind == JOB_PRESENT_FETCH || kind == JOB_PRESENT_GALLERY) {
        last_can_cancel = 1;
        SetAttrs(btn_cancel, MUIA_Disabled, FALSE, TAG_DONE);
    }
    return 0;
}

static rx_job *begin_args(job_kind kind, const job_args *ja, const char *origin);
static void gallery_fetch(const pm_app *a)
{
    job_args ja;
    memset(&ja, 0, sizeof ja);
    ja.id = a->name;
    ja.version = a->source[0] ? a->version : a->installed_version;
    begin_args(JOB_PRESENT_GALLERY, &ja, "page");
}

static void proceed(const char *how);

/* ------------------------------------------------------ similar projects */

/* Whether the window lists an answer: opening it again keeps that. */
static int similar_listed;

static void similar_note(const char *text)
{
    static char note[200];
    snprintf(note, sizeof note, "%s", text);
    SetAttrs(txt_similar, MUIA_Text_Contents, (IPTR)note, TAG_DONE);
}

/* The index is the user's or the distribution's choice, never built in:
   the URL template of APKG_DISCOVER, as apkg discover reads it. 0 when
   there is none that can be used; nothing is sent then. */
static int similar_service(char *out, size_t n)
{
    const char *env = getenv("APKG_DISCOVER");
    out[0] = 0;
    if (!env || !env[0] || strlen(env) >= n) return 0;
    snprintf(out, n, "%s", env);
    return 1;
}

static void similar_unset(void)
{
    lk_begin(LK_SIMILAR);
    lk_add(LK_SIMILAR, "\33bNo project index is set.\33n\n\n", NULL, 0);
    lk_add_plain(LK_SIMILAR,
        "Nothing was sent. PkgManager asks the index named by the APKG_DISCOVER variable: a web address "
        "holding {searchTerms} where the words go, at most 511 characters long. To set it for good, in a Shell:\n\n"
        "    SetEnv SAVE APKG_DISCOVER \"ADDRESS\"\n\n"
        "apkg discover reads the same variable.");
    lk_end(LK_SIMILAR);
    similar_listed = 0;
    similar_note("No project index is set.");
}

/* What the window says before a search. */
static void similar_hint(void)
{
    char service[sizeof cur.index_url], host[80], note[200];
    if (!similar_service(service, sizeof service)) { similar_unset(); return; }
    lk_show1(LK_SIMILAR,
        "Type a name or a few words of description, then Search. The project index answers with the projects "
        "that resemble them, whatever system they are for.\n\n"
        "What it lists is not part of the catalogue: PkgManager neither checks nor installs it. Each entry "
        "leads to the project's own page.");
    pm_similar_host(service, host, sizeof host);
    snprintf(note, sizeof note, "Search sends the words to %s.", host[0] ? host : "the project index");
    similar_note(note);
}

/* The answer, or why there is none. `packed` is the worker's text
   (pm_similar.h), read here and freed by the caller. Every text of a row
   came from the index and is shown as the engine reduced it: one line of
   printable ASCII. The row's link is its address, which the engine kept
   only as a web address. */
static unsigned long similar_done(char *packed, int ok, const char *why)
{
    size_t count = 0, more = 0;
    unsigned long shown = 0;
    char *at = NULL, note[200];
    pm_similar_row r;
    lk_begin(LK_SIMILAR);
    if (!ok || !pm_similar_open(packed, &count, &more, &at)) {
        lk_add(LK_SIMILAR, "\33bThe project index gave no answer.\33n\n\n", NULL, 0);
        lk_add_plain(LK_SIMILAR, ok ? "its answer could not be read" : why);
        lk_end(LK_SIMILAR);
        similar_listed = 0;
        similar_note("Nothing listed.");
        return 0;
    }
    while (pm_similar_next(&at, &r)) {
        char facts[160] = "";
        size_t k = 0;
        if (shown++) lk_add_plain(LK_SIMILAR, "\n\n");
        {
            /* The engine left no control character in it; an address
               written in a name leads to what it shows. */
            char name[160];
            snprintf(name, sizeof name, "\33b%.150s\33n", r.name[0] ? r.name : "(no name)");
            lk_add(LK_SIMILAR, name, NULL, 0);
        }
        if (r.score >= 0) k = (size_t)snprintf(facts, sizeof facts, "   %d%% alike", r.score);
        if (r.platforms[0] && k < sizeof facts) snprintf(facts + k, sizeof facts - k, "   %.120s", r.platforms);
        lk_add_plain(LK_SIMILAR, facts);
        if (r.description[0]) { lk_add_plain(LK_SIMILAR, "\n"); lk_add_plain(LK_SIMILAR, r.description); }
        if (r.url[0]) { lk_add_plain(LK_SIMILAR, "\n"); lk_add_field(LK_SIMILAR, NULL, r.url); }
    }
    if (!shown) lk_add_plain(LK_SIMILAR, "The project index knows no project that resembles these words.");
    lk_end(LK_SIMILAR);
    similar_listed = 1;
    if (more) snprintf(note, sizeof note, "%lu project%s listed; the index had %lu more.", shown, shown == 1 ? "" : "s", (unsigned long)more);
    else snprintf(note, sizeof note, "%lu project%s listed.", shown, shown == 1 ? "" : "s");
    similar_note(note);
    return shown;
}

/* Search: the words of the field go to the index, through the worker. */
static void similar_go(const char *origin)
{
    IPTR t = 0;
    char service[sizeof cur.index_url], words[PM_SIMILAR_WORDS + 1], host[80], note[200];
    const char *p;
    size_t n;
    job_args ja;
    GetAttr(MUIA_String_Contents, str_similar, &t);
    p = t ? (const char *)t : "";
    while (*p == ' ') p++;
    snprintf(words, sizeof words, "%s", p);
    for (n = strlen(words); n && words[n - 1] == ' '; n--) words[n - 1] = 0;
    if (!words[0]) { similar_note("Type a name or a few words first."); return; }
    if (!similar_service(service, sizeof service)) { similar_unset(); return; }
    if (busy_now()) { similar_note("PkgManager is busy: search again when the operation under way has ended."); return; }
    memset(&ja, 0, sizeof ja);
    ja.endpoint = words;
    ja.channel = service;
    begin_args(JOB_SIMILAR, &ja, origin);
    if (!in_flight) { similar_note("The search could not be started."); return; }
    pm_similar_host(service, host, sizeof host);
    snprintf(note, sizeof note, "Asking %s...", host[0] ? host : "the project index");
    similar_note(note);
}

/* The window, with the words given, or else those of the Search field, or
   else the selected application's name; `go` searches at once. Opening the
   window sends nothing. */
static void similar_open(const char *words, int go)
{
    IPTR t = 0;
    pm_app *a = selected();
    if (!words) {
        GetAttr(MUIA_String_Contents, str_search, &t);
        words = t && *(const char *)t ? (const char *)t : a ? a->name : NULL;
    }
    if (words) SetAttrs(str_similar, MUIA_String_Contents, (IPTR)words, TAG_DONE);
    if (!similar_listed && !in_flight) similar_hint();
    SetAttrs(win_similar, MUIA_Window_Open, TRUE, MUIA_Window_Activate, TRUE, TAG_DONE);
    SetAttrs(win_similar, MUIA_Window_ActiveObject, (IPTR)str_similar, TAG_DONE);
    if (go) similar_go("start");
}

/* Update all: the names of the rows with an update. Their plans are made
 * by the worker, shown together once, and carried out name by name
 * (common_worker.c). System updates are not among them: they wait for a
 * restart, and the plan shown says so. */
static int upgrade_all_gate(rx_job *j)
{
    size_t nk = 0, cap = 1;
    int i;
    for (i = 0; i < apps.n; i++) if (apps.v[i].action == PM_ACT_UPDATE) cap += strlen(apps.v[i].name) + 1;
    if (!apps.updates) {
        const char *why = apps.restarts ? "no update can be made now; the system updates need a restart"
                                        : "every installed application is current";
        finish(j, RXJ_DONE, "", why);
        status(why);
        if (apps.restarts && !auto_yes && strcmp(j->origin, "arexx"))
            MUI_Request(app, win, 0, (STRPTR)"Update all", (STRPTR)"OK",
                        (STRPTR)"Every application is up to date.\n\n"
                                "%ld system update(s) need a restart: system files are never replaced while AROS\n"
                                "runs from them. They are applied from the update boot environment\n"
                                "(Settings > Preferences > System Updates).", (IPTR)apps.restarts);
        return 1;
    }
    free(upall_names);
    if (!(upall_names = malloc(cap))) { finish(j, RXJ_FAILED, "NOMEM", "out of memory"); return 1; }
    upall_names[0] = 0;
    upall_count = 0;
    for (i = 0; i < apps.n; i++)
        if (apps.v[i].action == PM_ACT_UPDATE) {
            nk += (size_t)snprintf(upall_names + nk, cap - nk, "%s\n", apps.v[i].name);
            upall_count++;
        }
    return 0;
}

/* Every operation starts here, from a button or from a script. */
static rx_job *begin_args(job_kind kind, const job_args *ja, const char *origin)
{
    rx_job *j;
    if (busy_now()) return NULL;
    j = &jobs[(next_job - 1) % MAXJOBS];
    memset(j, 0, sizeof *j);
    j->id = next_job++;
    snprintf(j->op, sizeof j->op, "%s", opname(kind));
    snprintf(j->package, sizeof j->package, "%s", ja && ja->id ? ja->id : "");
    snprintf(j->origin, sizeof j->origin, "%s", origin);
    j->state = RXJ_RUNNING;
    active = j;
    logline("job %ld %s %s from %s", j->id, j->op, j->package[0] ? j->package : "-", origin);
    if (kind == JOB_COMMON_UPGRADE_ALL && upgrade_all_gate(j)) return j;
    if (start(kind, ja) != 0) finish(j, RXJ_FAILED, "CANNOTSTART", "could not start the worker");
    return j;
}

static rx_job *begin(job_kind kind, const char *pkg, const char *origin)
{
    job_args ja;
    memset(&ja, 0, sizeof ja);
    ja.id = pkg;
    return begin_args(kind, &ja, origin);
}

/* The plan is in a window of its own, not a requester, so the ARexx port
 * is served while the user reads. */
static void confirm_close(void)
{
    SetAttrs(win_confirm, MUIA_Window_Open, FALSE, TAG_DONE);
    confirming = 0;
}

static const pm_app *app_named(const char *name);
static const char *installed_version_of(void *user, const char *name)
{
    const pm_app *a = app_named(name);
    (void)user;
    return a && a->installed ? a->installed_version : NULL;
}

static const char *source_with_channel(void *user, const char *id)
{
    int i;
    (void)user;
    for (i = 0; i < srcs.n; i++) if (!strcmp(srcs.v[i].channel, id)) return srcs.v[i].name;
    return NULL;
}

/* The plan as the user reads it, from the engine's text (pm_plan.c); the
 * engine's text itself stays behind "Technical details". A plan that cannot
 * be read here is shown as the engine wrote it. */
static void confirm_build(void)
{
    static char title[300];
    pm_plan_ctx c;
    int ok, i;
    size_t cap = 24000, k;
    const pm_app *a = app_named(cur.id);
    free(confirm_readable); confirm_readable = NULL;
    confirm_tech = 0;
    confirm_blocked = 0;
    ok = cur.kind == JOB_COMMON_UPGRADE_ALL ? pm_plan_parse_all(common_preview_text, &plan_shown, NULL) == 0
                                           : pm_plan_parse(common_preview_text, &plan_shown) == 0;
    if (!ok || !(confirm_readable = malloc(cap))) { confirm_tech = 1; return; }
    confirm_blocked = plan_shown.system;
    if (cur.kind == JOB_COMMON_UPGRADE_ALL) snprintf(title, sizeof title, "Update all");
    else if (cur.kind == JOB_COMMON_SELF_UPDATE) snprintf(title, sizeof title, "Update arospkg");
    else if (cur.kind == JOB_COMMON_INSTALL)
        snprintf(title, sizeof title, "%s %s", cur.common_action == APKG_CLIENT_REMOVE ? "Remove" : "Roll back", cur.id);
    else snprintf(title, sizeof title, "%s %s", a && a->installed ? "Update" : "Install", cur.id);
    memset(&c, 0, sizeof c);
    c.installed_version = installed_version_of;
    c.channel_source = source_with_channel;
    c.requested = cur.kind == JOB_COMMON_UPGRADE_ALL ? NULL : cur.id;
    c.title = title;
    k = pm_plan_format(&plan_shown, &c, confirm_readable, cap);
    /* Update all: what waits for a restart, said where the list is. */
    if (cur.kind == JOB_COMMON_UPGRADE_ALL && apps.restarts && k < cap) {
        k += (size_t)snprintf(confirm_readable + k, cap - k, "\n\33bNeeds a restart, not done now\33n\n");
        for (i = 0; i < apps.n && k < cap; i++)
            if (apps.v[i].action == PM_ACT_RESTART)
                k += (size_t)snprintf(confirm_readable + k, cap - k, "  %s %s -> %s: a system package, applied from the "
                                      "update boot environment (Settings > Preferences > System Updates)\n",
                                      apps.v[i].name, apps.v[i].installed_version, apps.v[i].version);
    }
    if (k < cap)
        snprintf(confirm_readable + k, cap - k, confirm_blocked
                 ? "\nCancel closes this window; nothing is changed. Technical details shows the engine's plan."
                 : "\nProceed makes these changes; Cancel leaves everything as it is. Technical details shows the "
                   "engine's plan with every file, size and checksum.");
}

static void confirm_show(void)
{
    int tech = confirm_tech || !confirm_readable;
    lk_show1(LK_CONFIRM, tech ? (common_preview_text ? common_preview_text : "") : confirm_readable);
    SetAttrs(btn_tech, MUIA_Text_Contents, (IPTR)(tech ? "Summary" : "Technical details"),
             MUIA_Disabled, !confirm_readable, TAG_DONE);
    SetAttrs(btn_proceed, MUIA_Disabled, confirm_blocked, TAG_DONE);
}

static void proceed(const char *how)
{
    rx_job *j = active;
    if (!confirming) return;
    if (confirm_blocked) { logline("proceed refused: the plan changes the running system"); return; }
    logline("%s %s %s", j ? j->op : "-", j ? j->package : "-", how);
    if (common_waiting) {
        confirm_close();
        common_waiting = 0;
        rx_common_confirmation(j, 1);
        last_can_cancel = 0;
        SetAttrs(btn_cancel, MUIA_Disabled, TRUE, TAG_DONE);
        status("carrying out the plan...");
        cur.common_decision = 1;
        return;
    }
}

static void decline(const char *how)
{
    rx_job *j = active;
    if (!confirming) return;
    logline("%s %s %s", j ? j->op : "-", j ? j->package : "-", how);
    confirm_close();
    if (common_waiting) {
        /* The worker ends the job; its PM_DONE says it was declined. */
        common_waiting = 0;
        rx_common_confirmation(j, -1);
        cur.common_decision = -1;
        status("declining; nothing is changed");
        return;
    }
    if (j) finish(j, RXJ_DECLINED, "", "nothing changed");
    busy(0);
    status("nothing changed");
}

/* ------------------------------------------------------ updating arospkg */

static void about_text(const char *raw)
{
    lk_begin(LK_RELEASE);
    lk_add(LK_RELEASE, raw, NULL, 0);
    lk_end(LK_RELEASE);
}

/* ------------------------------------------------------- preferences */

static APTR src_on, src_off;
static time_t box_clicked;     /* the last click on a source's box */
static Object *src_onobj, *src_offobj;
static STRPTR sys_entries[PM_SOURCES_MAX + 1];
static char sys_names[PM_SOURCES_MAX][PM_SOURCE_NAME];
static char sys_line[700];

AROS_UFH3S(void, src_display_func,
    AROS_UFHA(struct Hook *, hook,  A0),
    AROS_UFHA(char **,       array, A2),
    AROS_UFHA(pm_source *,   s,     A1))
{
    AROS_USERFUNC_INIT
    (void)hook;
    if (!s) {
        array[0] = (char *)"\33bOn"; array[1] = (char *)"\33bName";
        array[2] = (char *)"\33bIndex"; array[3] = (char *)"\33bAddress";
    } else {
        static char mark[24], fresh[96];
        if (s->enabled && src_on) snprintf(mark, sizeof mark, "\33O[%08lx]", (unsigned long)(IPTR)src_on);
        else if (!s->enabled && src_off) snprintf(mark, sizeof mark, "\33O[%08lx]", (unsigned long)(IPTR)src_off);
        else snprintf(mark, sizeof mark, "%s", s->enabled ? "[x]" : "[ ]");
        pm_source_freshness(s, now_utc(), fresh, sizeof fresh);
        array[0] = mark;
        array[1] = s->name;
        array[2] = fresh;
        array[3] = s->endpoint;
    }
    AROS_USERFUNC_EXIT
}
static struct Hook src_display_hook;

static pm_source *src_selected(void)
{
    IPTR act = (IPTR)MUIV_List_Active_Off; pm_source *s = NULL;
    GetAttr(MUIA_List_Active, lst_src, &act);
    if ((LONG)act == MUIV_List_Active_Off) return NULL;
    DoMethod(lst_src, MUIM_List_GetEntry, act, (IPTR)&s);
    return s;
}

static void src_show(void)
{
    static char text[1200];
    pm_source *s = src_selected();
    int off = busy_now();
    if (!s) lk_show1(LK_PREFS, srcs.n ? "Select a source." : "No Software Sources yet. Add one with its address and channel id, as its publisher gives them.");
    else {
        snprintf(text, sizeof text, "\33b%s\33n (%s)\naddress %s\nchannel %s\nindex: %s%s%s%s%s",
                 s->name, s->enabled ? "enabled" : "disabled", s->endpoint, s->channel,
                 s->has_index ? "kept" : "none", s->published[0] ? ", published " : "", s->published,
                 s->sequence[0] ? ", sequence " : "", s->sequence);
        lk_show1(LK_PREFS, text);
    }
    SetAttrs(btn_src_remove,  MUIA_Disabled, off || !s, TAG_DONE);
    SetAttrs(btn_src_toggle,  MUIA_Disabled, off || !s, TAG_DONE);
    SetAttrs(btn_src_refresh, MUIA_Disabled, off || !s || !s->enabled, TAG_DONE);
    SetAttrs(btn_src_add,     MUIA_Disabled, off, TAG_DONE);
}

static void sys_show(void)
{
    int i, at = pm_system_index(&srcs, &sys_src);
    for (i = 0; i < srcs.n && i < PM_SOURCES_MAX; i++) {
        snprintf(sys_names[i], sizeof sys_names[i], "%s", srcs.v[i].name);
        sys_entries[i] = (STRPTR)sys_names[i];
    }
    sys_entries[i] = NULL;
    if (!srcs.n) snprintf(sys_line, sizeof sys_line, "No Software Sources are configured, so none can supply the system package.");
    else if (!sys_src.set) snprintf(sys_line, sizeof sys_line, "No source supplies the system package yet. Choose one of the configured sources.");
    else if (at < 0)
        snprintf(sys_line, sizeof sys_line, "The system package comes from %s (channel %s), which is not one of the configured sources.",
                 sys_src.endpoint, sys_src.channel);
    else snprintf(sys_line, sizeof sys_line, "The system package (%s) comes from %s.", sys_src.package[0] ? sys_src.package : "aros-base",
                  srcs.v[at].name);
    SetAttrs(txt_sys, MUIA_Text_Contents, (IPTR)sys_line, TAG_DONE);
    /* A cycle cannot be empty: it keeps a dash when there is nothing. */
    if (!srcs.n) { static char none[] = "-"; sys_entries[0] = (STRPTR)none; sys_entries[1] = NULL; }
    SetAttrs(cyc_sys, MUIA_NoNotify, TRUE, MUIA_Cycle_Entries, (IPTR)sys_entries,
             MUIA_Cycle_Active, at >= 0 ? at : 0, MUIA_Disabled, busy_now() || !srcs.n, TAG_DONE);
    SetAttrs(btn_sys_set, MUIA_Disabled, busy_now() || !srcs.n, TAG_DONE);
}

static int prefs_open(void)
{
    IPTR open = FALSE;
    if (win_prefs) GetAttr(MUIA_Window_Open, win_prefs, &open);
    return open != FALSE;
}

static void prefs_fill(const char *keep)
{
    int i, again = -1;
    if (!prefs_open()) return;
    if (!src_onobj) {
        /* The list's images can be made once its window is open. */
        if ((src_onobj = pic_new(12, 12, 0, 1, 0))) {
            pic_set_glyph(src_onobj, glyph_on, 12, 12);
            src_on = (APTR)DoMethod(lst_srclist, MUIM_List_CreateImage, (IPTR)src_onobj, 0);
        }
        if ((src_offobj = pic_new(12, 12, 0, 1, 0))) {
            pic_set_glyph(src_offobj, glyph_off, 12, 12);
            src_off = (APTR)DoMethod(lst_srclist, MUIM_List_CreateImage, (IPTR)src_offobj, 0);
        }
    }
    SetAttrs(lst_src, MUIA_List_Quiet, TRUE, TAG_DONE);
    DoMethod(lst_src, MUIM_List_Clear);
    for (i = 0; i < srcs.n; i++) {
        DoMethod(lst_src, MUIM_List_InsertSingle, (IPTR)&srcs.v[i], MUIV_List_Insert_Bottom);
        if (keep && !strcmp(keep, srcs.v[i].name)) again = i;
    }
    SetAttrs(lst_src, MUIA_List_Quiet, FALSE, TAG_DONE);
    if (again >= 0) SetAttrs(lst_src, MUIA_List_Active, again, TAG_DONE);
    src_show();
    sys_show();
}

static void prefs_busy(void)
{
    if (prefs_open()) { src_show(); sys_show(); }
}

/* The catalogue again, and the source list here again: srcs is read anew
   by the refill, so the list must not keep pointers into the old one. */
static void sources_changed(const char *keep, const char *why)
{
    if (prefs_open()) DoMethod(lst_src, MUIM_List_Clear);
    refill_keep(why);
    prefs_fill(keep);
}

static void src_toggle(void)
{
    pm_source *s = src_selected();
    char name[PM_SOURCE_NAME], line[400];
    apkg_error *e = NULL;
    apkg_status code;
    int want;
    if (!s || busy_now()) return;
    snprintf(name, sizeof name, "%s", s->name);
    want = !s->enabled;
    code = apkg_client_source_enable(root, name, want, &e);
    if (code == APKG_OK) snprintf(line, sizeof line, "%s %s", name, want ? "enabled" : "disabled; its applications are no longer listed");
    else err_line(want ? "cannot enable the source" : "cannot disable the source", e, code, line, sizeof line);
    logline("source %s %s: %d", name, want ? "enable" : "disable", (int)code);
    apkg_error_free(e);
    sources_changed(name, "source enabled");
    status(line);
}

static void sys_set(void)
{
    IPTR at = 0;
    char line[400];
    apkg_error *e = NULL;
    apkg_status code;
    GetAttr(MUIA_Cycle_Active, cyc_sys, &at);
    if (busy_now() || (int)at >= srcs.n) return;
    code = apkg_client_system_source_set(root, srcs.v[at].name, NULL, NULL, &e);
    if (code == APKG_OK) snprintf(line, sizeof line, "system updates now come from %s", srcs.v[at].name);
    else err_line("cannot choose the source of system updates", e, code, line, sizeof line);
    apkg_error_free(e);
    sources_changed(srcs.v[at].name, "system source");
    status(line);
}

static void add_open(void)
{
    if (busy_now()) return;
    SetAttrs(str_add_name, MUIA_String_Contents, (IPTR)"", TAG_DONE);
    SetAttrs(str_add_url,  MUIA_String_Contents, (IPTR)"", TAG_DONE);
    SetAttrs(str_add_id,   MUIA_String_Contents, (IPTR)"", TAG_DONE);
    SetAttrs(win_add, MUIA_Window_Open, TRUE, MUIA_Window_Activate, TRUE, TAG_DONE);
    SetAttrs(win_add, MUIA_Window_ActiveObject, (IPTR)str_add_name, TAG_DONE);
}

static void add_ok(void)
{
    IPTR n = 0, u = 0, c = 0;
    char id[33], why[200], name[PM_SOURCE_NAME], url[PM_SOURCE_URL];
    job_args ja;
    GetAttr(MUIA_String_Contents, str_add_name, &n);
    GetAttr(MUIA_String_Contents, str_add_url, &u);
    GetAttr(MUIA_String_Contents, str_add_id, &c);
    if (pm_source_check_add(&srcs, (const char *)n, (const char *)u, (const char *)c, id, why, sizeof why) != 0) {
        MUI_Request(app, win_add, 0, (STRPTR)"Add a Software Source", (STRPTR)"OK", (STRPTR)"%s", (IPTR)why);
        return;
    }
    snprintf(name, sizeof name, "%s", (const char *)n);
    snprintf(url, sizeof url, "%s", (const char *)u);
    SetAttrs(win_add, MUIA_Window_Open, FALSE, TAG_DONE);
    memset(&ja, 0, sizeof ja);
    ja.id = name; ja.endpoint = url; ja.channel = id;
    begin_args(JOB_COMMON_SOURCE_ADD, &ja, "window");
}

static void src_remove(void)
{
    pm_source *s = src_selected();
    if (!s || busy_now()) return;
    begin(JOB_COMMON_SOURCE_REMOVE, s->name, "window");
}

/* ------------------------------------------------------------ messages */

static void close_requested(void);

/* The newest progress of the job, drawn once per batch of messages: the
 * worker may send many between two looks at the port. */
static pm_msg progress_last;
static int progress_dirty;

static void progress_show(void)
{
    static char info[200];
    const pm_msg *m = &progress_last;
    char what[160];
    int pct;
    if (!progress_dirty) return;
    progress_dirty = 0;
    pct = pm_progress_text(m->common_phase, m->common_unit, m->common_subject, m->common_done, m->common_total,
                           m->common_total_known, what, sizeof what);
    /* Update all says which name of how many, and whether its plan is
       being made (before the one confirmation) or carried out (after). */
    if (cur.kind == JOB_COMMON_UPGRADE_ALL && m->all_current[0]) {
        if (snprintf(info, sizeof info, "Update all, %d of %d %s -- %s", m->all_at, upall_count,
                     m->all_pass == 1 ? "planned" : "installed", what) >= (int)sizeof info)
            info[sizeof info - 1] = 0;
    } else snprintf(info, sizeof info, "%s", what);
    SetAttrs(gauge, MUIA_Gauge_Current, pct < 0 ? 0 : pct, MUIA_Gauge_InfoText, (IPTR)info, TAG_DONE);
    SetAttrs(btn_cancel, MUIA_Disabled, !m->can_cancel || quit_pending, TAG_DONE);
}

/* Returns 1 when the window should now quit. */
static int on_message(pm_msg *m)
{
    if (!in_flight || m->seq != cur.seq) {
        logline("message for job %ld ignored: job %ld is out%s", m->seq, cur.seq, in_flight ? "" : " (none)");
        FreeVec(m->common_preview); m->common_preview = NULL;
        FreeVec(m->common_record); m->common_record = NULL;
        FreeVec(m->common_catalogue); m->common_catalogue = NULL;
        return 0;
    }
    if (m->kind == PM_COMMON_PREVIEW) {
        /* The engine's plan; the window shows it in words, and the engine's
           own text one click away. */
        if (quit_pending || cur.cancel) { cur.common_decision = -1; FreeVec(m->common_preview); m->common_preview = NULL; return 0; }
        FreeVec(common_preview_text);
        common_preview_text = m->common_preview; m->common_preview = NULL;
        common_waiting = confirming = 1;
        rx_common_confirmation(active, 0);
        snprintf(last_phase, sizeof last_phase, "confirm"); last_can_cancel = 1;
        SetAttrs(gauge, MUIA_Gauge_InfoText, (IPTR)"waiting for your decision", TAG_DONE);
        status("waiting for your decision: read the plan, then Proceed or Cancel");
        confirm_build();
        logline("plan shown: %s, %d package%s%s", confirm_readable ? "summarised" : "as the engine wrote it", plan_shown.n,
                plan_shown.n == 1 ? "" : "s", confirm_blocked ? ", changes the running system: cannot be accepted here" : "");
        if (auto_yes) {
            if (confirm_blocked) decline("declined automatically (--yes): the plan changes the running system");
            else proceed("confirmed automatically (--yes)");
            return 0;
        }
        SetAttrs(win_confirm, MUIA_Window_Open, TRUE, TAG_DONE);
        /* Floattext lays its text out only in an open window. */
        confirm_show();
        SetAttrs(win_confirm, MUIA_Window_ActiveObject, (IPTR)(confirm_blocked ? btn_decline : btn_proceed), TAG_DONE);
        return 0;
    }
    if (m->kind == PM_COMMON_PROGRESS) {
        /* Kept, and drawn once the messages waiting now are read. */
        rx_common_progress(active, m->common_phase, m->common_done, m->common_total, m->common_total_known, m->can_cancel);
        if (active) snprintf(last_phase, sizeof last_phase, "%s", active->phase);
        last_can_cancel = m->can_cancel;
        progress_last = *m;
        progress_dirty = 1;
        return 0;
    }
    if (m->kind == PM_DONE) {
        job_kind kind = cur.kind;
        rx_job *j = active;
        int code = m->common_status, ok = code == APKG_OK, declined = cur.common_decision < 0 && !cur.cancel;
        /* Started by a button or a menu: the user is there to read a
           requester. Not at the start, nor from a script. */
        int from_window = j && !strcmp(j->origin, "window");
        pm_restart restart = PM_RESTART_NONE;
        static char line[1000];
        char why[700], todo[700] = "", name[256];
        snprintf(name, sizeof name, "%s", cur.id);
        /* As the Shell says it, and what to do about it. */
        if (!ok && code != APKG_CANCELLED)
            restart = pm_explain(code, m->err.summary, m->err.subject, root, why, sizeof why, todo, sizeof todo);
        else common_err_text(why, sizeof why, &m->err, code);
        in_flight = 0; common_waiting = 0;
        progress_dirty = 0;
        if (confirming) confirm_close();
        FreeVec(common_preview_text); common_preview_text = NULL;
        free(confirm_readable); confirm_readable = NULL;
        apkg_cancel_free(cur.common_cancel); cur.common_cancel = NULL;
        logline("done %s %s status=%d outcome=%d%s%s", opname(kind), name, code, m->common_outcome, ok ? "" : " ", ok ? "" : why);
        if (kind == JOB_VERIFY) {
            if (ok && m->common_record) {
                snprintf(last_verify.name, sizeof last_verify.name, "%s", name);
                FreeVec(last_verify.text); last_verify.text = m->common_record; m->common_record = NULL;
                snprintf(line, sizeof line, "File check complete for %s: see Details", name);
            } else snprintf(line, sizeof line, "cannot verify %s: %s", name, why);
        } else if (kind == JOB_RUN) {
            if (ok) snprintf(line, sizeof line, "started %s", name);
            else snprintf(line, sizeof line, "cannot start %s: %s", name, why);
        } else if (kind == JOB_PRESENT_FETCH || kind == JOB_PRESENT_GALLERY) {
            /* Pictures and dates are optional: a failure is said, not shown
               as an error of the catalogue. */
            if (ok) snprintf(line, sizeof line, "%s", kind == JOB_PRESENT_FETCH ? "pictures and dates of the catalogue fetched"
                                                                               : "screenshots fetched");
            else if (code == APKG_CANCELLED) snprintf(line, sizeof line, "fetching the pictures was cancelled");
            else snprintf(line, sizeof line, "the %s could not be fetched (%s); the list works without them",
                          kind == JOB_PRESENT_FETCH ? "catalogue's pictures and dates" : "screenshots", why);
            todo[0] = 0;
        } else if (kind == JOB_SIMILAR) {
            /* The answer and the reason are the similar window's: the
               main window says only that it is there. */
            unsigned long listed = similar_done(m->common_record, ok, why);
            if (ok) snprintf(line, sizeof line, "the project index listed %lu project%s", listed, listed == 1 ? "" : "s");
            else snprintf(line, sizeof line, "the project index could not be asked: %s", why);
            todo[0] = 0;
            restart = PM_RESTART_NONE;
        } else if (kind == JOB_COMMON_SOURCES_REFRESH) {
            if (ok) snprintf(line, sizeof line, "%s refreshed", *name ? name : "Software Sources");
            else snprintf(line, sizeof line, "refresh: %s", why);
            logline("refresh report: %s", m->common_record ? m->common_record : "-");
        } else if (kind == JOB_COMMON_UPGRADE_ALL) {
            size_t k;
            if (declined) { k = (size_t)snprintf(line, sizeof line, "nothing changed"); todo[0] = 0; }
            else if (!m->all_done && !m->all_failed && !m->all_stopped)
                k = (size_t)snprintf(line, sizeof line, "every installed application is current");
            else k = (size_t)snprintf(line, sizeof line, "updated %d of %d application%s", m->all_done, m->all_n,
                                      m->all_n == 1 ? "" : "s");
            if (!declined && m->all_report[0] && k < sizeof line)
                /* Each name and what happened to it: updated, not updated
                   and why, changed since shown, not reached. */
                k += (size_t)snprintf(line + k, sizeof line - k, " - %s", m->all_report);
            else if (!declined && m->all_failed && k < sizeof line)
                k += (size_t)snprintf(line + k, sizeof line - k, "; %d could not be updated, the first %s: %s", m->all_failed,
                                      m->all_first, why);
            if (!declined && m->all_stopped && k < sizeof line)
                k += (size_t)snprintf(line + k, sizeof line - k, "; stopped, the rest is as it was");
            if (m->note[0] && !m->all_report[0] && k < sizeof line) snprintf(line + k, sizeof line - k, " (%s)", m->note);
            if (!declined && m->all_report[0]) logline("update all: %s", m->all_report);
            ok = !m->all_failed;
            if (m->all_stopped || declined) todo[0] = 0;
        } else if (kind == JOB_CHECK_RELEASE || kind == JOB_COMMON_SELF_UPDATE) {
            about_text(m->common_record ? m->common_record : ok ? "arospkg is current." : why);
            if (ok && kind == JOB_COMMON_SELF_UPDATE && m->common_outcome == APKG_COMMITTED) {
                snprintf(line, sizeof line, "arospkg updated: close PkgManager and start it again to use the new one");
                restart = PM_RESTART_PROGRAM;
            } else if (ok) snprintf(line, sizeof line, "%s", kind == JOB_CHECK_RELEASE ? "checked: see About" : "arospkg is current");
            else if (code == APKG_CANCELLED) snprintf(line, sizeof line, "update cancelled; nothing was changed");
            else snprintf(line, sizeof line, "cannot update arospkg: %s", why);
        } else {
            const char *verb = kind == JOB_COMMON_SOURCE_INSTALL ? "install" : kind == JOB_COMMON_SOURCE_ADD ? "add the source"
                             : kind == JOB_COMMON_SOURCE_REMOVE ? "remove the source"
                             : cur.common_action == APKG_CLIENT_REMOVE ? "remove" : "roll back";
            const char *past = kind == JOB_COMMON_SOURCE_INSTALL ? (m->common_outcome == APKG_UNCHANGED ? "already current:" : "installed")
                             : kind == JOB_COMMON_SOURCE_ADD ? "added the source" : kind == JOB_COMMON_SOURCE_REMOVE ? "removed the source"
                             : cur.common_action == APKG_CLIENT_REMOVE ? "removed" : "rolled back";
            if (ok) snprintf(line, sizeof line, "%s %s", past, name);
            else if (code == APKG_CANCELLED) snprintf(line, sizeof line, "%s", cur.common_decision < 0 ? "nothing changed" : "cancelled; nothing was changed");
            else snprintf(line, sizeof line, "cannot %s %s: %s", verb, name, why);
        }
        if (m->common_outcome == APKG_NEEDS_RECOVERY) {
            snprintf(line, sizeof line, "the operation needs recovery; nothing else is done until it is recovered");
            restart = PM_RESTART_RECOVER;
            snprintf(todo, sizeof todo, "The operation was interrupted. Run in a Shell: apkg recover %s -- if it says a file "
                     "is in use, restart AROS first.", root);
        }
        if (j) {
            rx_jobstate st = kind == JOB_COMMON_UPGRADE_ALL
                ? (declined ? RXJ_DECLINED : m->all_failed ? RXJ_FAILED : m->all_stopped ? RXJ_CANCELLED : RXJ_DONE)
                : rx_common_result(code, m->common_outcome, cur.cancel ? 0 : cur.common_decision);
            finish(j, st, ok ? "" : code == APKG_CONFLICT ? "CONFLICT" : code == APKG_NETWORK ? "NETWORK" :
                   code == APKG_NOT_FOUND ? "NOTFOUND" : code == APKG_CANCELLED ? "" : "FAILED", line);
        }
        FreeVec(m->common_record); m->common_record = NULL;
        FreeVec(m->common_catalogue); m->common_catalogue = NULL;
        if (quit_pending) return 1;
        busy(0);
        if (kind == JOB_VERIFY || kind == JOB_RUN || kind == JOB_CHECK_RELEASE) show_detail();
        else if (kind == JOB_PRESENT_FETCH) {
            present_load();
            refill_keep("pictures");
        } else if (kind == JOB_PRESENT_GALLERY) {
            pm_app *a = selected();
            if (a && !strcmp(a->name, name)) show_media(a);
        } else if (kind == JOB_SIMILAR) {
            /* Nothing of the catalogue or the root has changed. */
        } else if (kind == JOB_COMMON_SOURCE_ADD || kind == JOB_COMMON_SOURCE_REMOVE || kind == JOB_COMMON_SOURCES_REFRESH) {
            sources_changed(name, "sources");
            /* A new source has no index yet: it is fetched at once. */
            if (kind == JOB_COMMON_SOURCE_ADD && ok && !no_auto) {
                status(line);
                begin(JOB_COMMON_SOURCES_REFRESH, name, "window");
                return 0;
            }
            /* After a refresh of every source, the catalogue's pictures and
               dates, which describe what the sources now offer. */
            if (kind == JOB_COMMON_SOURCES_REFRESH && !*name && j && strcmp(j->origin, "arexx") && !no_auto && !auto_yes) {
                status(line);
                begin(JOB_PRESENT_FETCH, NULL, "window");
                return 0;
            }
        } else {
            IPTR t = 0;
            GetAttr(MUIA_String_Contents, str_search, &t);
            refill((const char *)t, name[0] ? name : NULL, "done");
        }
        status(line);
        /* What went wrong and what to do, or what a restart has to do with
           it, in a requester when the user started it here. */
        if (from_window && !auto_yes && (todo[0] || restart == PM_RESTART_PROGRAM)) {
            const char *title = restart == PM_RESTART_SYSTEM ? "Needs a restart"
                              : restart == PM_RESTART_PROGRAM ? "Start PkgManager again"
                              : restart == PM_RESTART_RECOVER ? "Recovery required"
                              : restart == PM_RESTART_CLOSE ? "A file is in use" : "PkgManager";
            if (restart == PM_RESTART_PROGRAM)
                MUI_Request(app, win, 0, (STRPTR)title, (STRPTR)"OK",
                            (STRPTR)"The new arospkg is installed. This window still runs the previous one:\n"
                                    "close PkgManager and start it again.", NULL);
            else
                MUI_Request(app, win, 0, (STRPTR)title, (STRPTR)"OK", (STRPTR)"\33b%s\33n\n\n%s", (IPTR)line, (IPTR)todo);
        }
        return 0;
    }
    return 0;
}

/* A close while a job runs: cancel it where that is free, and leave when it
 * reports done -- the worker runs this program's code until then. */
static void close_requested(void)
{
    if (!in_flight) return;
    quit_pending = 1;
    cur.cancel = 1;
    apkg_cancel_request(cur.common_cancel);
    if (active) active->cancel_asked = 1;
    logline("close requested during %s can_cancel=%d", last_phase[0] ? last_phase : "start", last_can_cancel);
    status(last_can_cancel ? "closing: cancelling..." : "closing when the current operation finishes...");
    SetAttrs(btn_cancel, MUIA_Disabled, TRUE, TAG_DONE);
}

static void still_waiting(long ms)
{
    char line[96];
    snprintf(line, sizeof line, "waiting for the worker to end (%ld s)...", ms / 1000);
    status(line);
    logline("worker still present %ld ms after done", ms);
}

/* ----------------------------------------------------------------- ARexx */

/* Queries read the same rows as the window; operations go through begin()
 * like the buttons, with the same confirmation. */
static char rxout[RX_MAXRESULT + 1];
static char last_cmd[128];
static long repeats;
static int quiet;

static void log_command(const char *line)
{
    if (strlen(line) < sizeof last_cmd && !strcmp(line, last_cmd)) { repeats++; quiet = 1; return; }
    if (repeats) logline("arexx> (the line above %ld more times)", repeats);
    repeats = 0; quiet = 0;
    snprintf(last_cmd, sizeof last_cmd, "%s", line);
    logline("arexx> %s", line);
}

static void rx_ok(rexx_msg *m, const char *result)
{
    if (rexx_reply(m, RX_RC_OK, result, NULL) != RX_RC_OK)
        logline("arexx< rc=%d NOMEM no memory for the answer", RX_RC_ERROR);
    else if (!quiet) logline("arexx< rc=0 len=%lu", (unsigned long)strlen(result));
}

static void rx_fail(rexx_msg *m, int rc, const char *fmt, ...)
{
    char error[600];
    va_list ap;
    va_start(ap, fmt); vsnprintf(error, sizeof error, fmt, ap); va_end(ap);
    if (!quiet) logline("arexx< rc=%d %s", rc, error);
    rexx_reply(m, rc, NULL, error);
}

static void reply_job(rexx_msg *m, const rx_job *j, const char *field)
{
    static char out[2048];
    if (rx_format_job(j, field, out, sizeof out) != 0)
        rx_fail(m, RX_RC_FAIL, "BADARGS unknown field \"%s\"; fields: %s", field, rx_job_fields());
    else rx_ok(m, out);
}

static const pm_app *app_named(const char *name)
{
    int i;
    for (i = 0; i < apps.n; i++) if (!strcmp(apps.v[i].name, name)) return &apps.v[i];
    return NULL;
}

/* The rows a query reads. While the window is busy its list keeps the rows
   it shows (the model under them is not replaced); otherwise afresh. */
static void rx_rows(void)
{
    if (!busy_now()) refill_keep("arexx");
}

/* LIST [INSTALLED] [MATCH m]: names, from the same rows as the window. */
static void rx_list(rexx_msg *m, const rx_req *r)
{
    size_t k = 0; int i, over = 0;
    rx_rows();
    rxout[0] = 0;
    for (i = 0; i < apps.n && !over; i++) {
        size_t n = strlen(apps.v[i].name);
        if (r->installed && !apps.v[i].installed) continue;
        if (!r->installed && !apps.v[i].source[0]) continue;
        if (r->match[0] && !pm_app_matches(&apps.v[i], r->match)) continue;
        if (k + n + 2 > sizeof rxout) { over = 1; break; }
        if (k) rxout[k++] = ' ';
        memcpy(rxout + k, apps.v[i].name, n + 1); k += n;
    }
    if (over) rx_fail(m, RX_RC_ERROR, "TOOLONG the list does not fit in one ARexx result; narrow it with MATCH");
    else rx_ok(m, rxout);
}

static const char app_fields[] = "name version revision source publisher state action installed installedversion summary";

static int app_field(const pm_app *a, const char *f, char *out, size_t n)
{
    if (!strcmp(f, "name")) snprintf(out, n, "%s", a->name);
    else if (!strcmp(f, "version")) snprintf(out, n, "%s", a->version);
    else if (!strcmp(f, "revision")) snprintf(out, n, "%llu", a->revision);
    else if (!strcmp(f, "source")) snprintf(out, n, "%s", a->source);
    else if (!strcmp(f, "publisher")) snprintf(out, n, "%s", a->authority);
    else if (!strcmp(f, "state")) snprintf(out, n, "%s", a->state);
    else if (!strcmp(f, "action")) snprintf(out, n, "%s", pm_action_label(a->action));
    else if (!strcmp(f, "installed")) snprintf(out, n, "%s", a->installed ? "yes" : "no");
    else if (!strcmp(f, "installedversion")) snprintf(out, n, "%s", a->installed_version);
    else if (!strcmp(f, "summary")) snprintf(out, n, "%s", a->summary);
    else return -1;
    return 0;
}

/* INFO: an installed package as apkg info shows it, with the catalogue's
   fields beside; one the sources offer by the catalogue's fields. */
static void rx_info(rexx_msg *m, const rx_req *r)
{
    const pm_app *a;
    rx_rows();
    a = app_named(r->package);
    if (!a) { rx_fail(m, RX_RC_ERROR, "NOTFOUND %s is neither offered by an enabled source nor installed", r->package); return; }
    if (r->field[0] && app_field(a, r->field, rxout, sizeof rxout) == 0) { rx_ok(m, rxout); return; }
    if (a->installed) {
        char *text = NULL;
        apkg_status code = pm_common_rexx_info(root, r->package, r->field[0] ? r->field : NULL, &text);
        if (code == APKG_INVALID) rx_fail(m, RX_RC_FAIL, "BADARGS fields: %s; %s", apkg_info_fields(), app_fields);
        else if (code == APKG_LIMIT) rx_fail(m, RX_RC_ERROR, "TOOLONG ask for one FIELD at a time");
        else if (code) rx_fail(m, RX_RC_ERROR, "FAILED inspection refused (status %d)", (int)code);
        else rx_ok(m, text);
        apkg_client_text_free(text);
        return;
    }
    if (r->field[0]) { rx_fail(m, RX_RC_FAIL, "BADARGS fields: %s", app_fields); return; }
    snprintf(rxout, sizeof rxout, "name %s\nversion %s\nrevision %llu\nsource %s\npublisher %s\nstate %s\naction %s\ninstalled %s",
             a->name, a->version, a->revision, a->source, a->authority, a->state, pm_action_label(a->action),
             a->installed ? "yes" : "no");
    rx_ok(m, rxout);
}

static void rx_requirements(rexx_msg *m, const rx_req *r)
{
    const pm_source *s;
    char *text = NULL;
    apkg_error *e = NULL;
    apkg_status code;
    rx_rows();
    s = source_of(app_named(r->package));
    if (!s) { rx_fail(m, RX_RC_ERROR, "NOTFOUND %s is not offered by an enabled source", r->package); return; }
    code = apkg_client_requirements(root, s->endpoint, s->channel, r->package, &text, &e);
    if (code) { char t[500]; err_line("FAILED", e, code, t, sizeof t); rx_fail(m, RX_RC_ERROR, "%s", t); }
    else if (strlen(text) > RX_MAXRESULT) rx_fail(m, RX_RC_ERROR, "TOOLONG the answer does not fit in one ARexx result");
    else rx_ok(m, text);
    apkg_client_text_free(text); apkg_error_free(e);
}

static void window_front(void)
{
    SetAttrs(app, MUIA_Application_Iconified, FALSE, TAG_DONE);
    SetAttrs(win, MUIA_Window_Open, TRUE, TAG_DONE);
    DoMethod(win, MUIM_Window_ToFront);
    SetAttrs(win, MUIA_Window_Activate, TRUE, TAG_DONE);
}

static void filters_clear(int view)
{
    SetAttrs(str_search, MUIA_NoNotify, TRUE, MUIA_String_Contents, (IPTR)"", TAG_DONE);
    last_term[0] = 0; cat_chosen[0] = 0;
    view_state = view;
    only_installed = 0;
    SetAttrs(chk_inst, MUIA_NoNotify, TRUE, MUIA_Selected, FALSE, TAG_DONE);
    page_close();
}

static void rx_show(rexx_msg *m, const rx_req *r)
{
    pm_app *sel;
    if (busy_now()) { rx_fail(m, RX_RC_WARN, "BUSY wait for the current operation before SHOW"); return; }
    filters_clear(ST_ALL);
    refill("", r->package, "arexx show");
    sel = selected();
    if (!sel || strcmp(sel->name, r->package)) { rx_fail(m, RX_RC_ERROR, "NOTFOUND %s is not in the list", r->package); return; }
    DoMethod(lst, MUIM_List_Jump, MUIV_List_Jump_Active);
    window_front();
    rx_ok(m, "");
}

/* OUTDATED [SHOW] [FIELD count|names]: the updates the window lists; without
   a field the count, then the names. */
static void rx_outdated(rexx_msg *m, const rx_req *r)
{
    size_t k;
    int i, names = r->field[0] && !strcmp(r->field, "names"), count = r->field[0] && !strcmp(r->field, "count");
    if (r->field[0] && !names && !count) { rx_fail(m, RX_RC_FAIL, "BADARGS fields: count names"); return; }
    if (r->show && !busy_now()) { filters_clear(ST_UPDATES); refill("", NULL, "arexx outdated show"); window_front(); }
    else rx_rows();
    k = names ? 0 : (size_t)snprintf(rxout, sizeof rxout, "%d", apps.updates);
    rxout[k] = 0;
    for (i = 0; i < apps.n && !count; i++) {
        size_t n = strlen(apps.v[i].name);
        if (apps.v[i].action != PM_ACT_UPDATE) continue;
        if (k + n + 2 > sizeof rxout) { rx_fail(m, RX_RC_ERROR, "TOOLONG the answer does not fit in one ARexx result"); return; }
        if (k) rxout[k++] = ' ';
        memcpy(rxout + k, apps.v[i].name, n + 1); k += n;
    }
    rx_ok(m, rxout);
}

static void rx_start(rexx_msg *m, const rx_req *r)
{
    job_kind kind = r->cmd == RXC_UPDATE ? JOB_COMMON_SOURCES_REFRESH : r->cmd == RXC_INSTALL ? JOB_COMMON_SOURCE_INSTALL :
                    r->cmd == RXC_REMOVE ? JOB_REMOVE : r->cmd == RXC_UPGRADE ? JOB_UPGRADE :
                    r->cmd == RXC_RUN ? JOB_RUN : r->cmd == RXC_VERIFY ? JOB_VERIFY :
                    r->cmd == RXC_UPGRADEALL ? JOB_COMMON_UPGRADE_ALL : JOB_ROLLBACK;
    rx_job *j;
    if (quit_pending || rexx_quit) { rx_fail(m, RX_RC_ERROR, "CLOSING PkgManager is closing"); return; }
    if (busy_now()) {
        rx_job *a = active;
        if (a) rx_fail(m, RX_RC_WARN, "BUSY job %ld (%s%s%s) is %s", a->id, a->op,
                       a->package[0] ? " " : "", a->package, rx_statename(a->state));
        else rx_fail(m, RX_RC_WARN, "BUSY another operation is running");
        return;
    }
    if (kind != JOB_COMMON_SOURCES_REFRESH && kind != JOB_COMMON_UPGRADE_ALL) {
        const pm_app *a;
        rx_rows();
        a = app_named(r->package);
        if (!a || (kind == JOB_COMMON_SOURCE_INSTALL && !a->source[0])
            || (kind != JOB_COMMON_SOURCE_INSTALL && kind != JOB_UPGRADE && !a->installed)) {
            rx_fail(m, RX_RC_ERROR, "NOTFOUND %s %s", r->package,
                    kind == JOB_COMMON_SOURCE_INSTALL ? "is not offered by an enabled source" : "is not installed");
            return;
        }
    }
    snprintf(rxout, sizeof rxout, "%ld", next_job);
    if (!rexx_prepare(m, rxout)) { rx_fail(m, RX_RC_ERROR, "NOMEM no memory for the answer; nothing was started"); return; }
    j = begin(kind, r->package[0] ? r->package : NULL, "arexx");
    if (!j || j->state == RXJ_FAILED) { rx_fail(m, RX_RC_ERROR, "CANNOTSTART could not start the worker"); return; }
    rx_ok(m, rxout);
}

static void rx_jobcmd(rexx_msg *m, const rx_req *r)
{
    rx_job *j = find_job(r->job);
    int i;
    if (!j) {
        if (r->job) rx_fail(m, RX_RC_ERROR, "NOJOB there is no job %ld", r->job);
        else rx_fail(m, RX_RC_ERROR, "NOJOB no job has been started");
        return;
    }
    if (rx_format_job(j, r->field, rxout, sizeof rxout) == -1) {
        rx_fail(m, RX_RC_FAIL, "BADARGS unknown field \"%s\"; fields: %s", r->field, rx_job_fields());
        return;
    }
    if (r->cmd == RXC_WAIT && !rx_final(j->state)) {
        for (i = 0; i < MAXWAITS; i++) if (!waits[i].m) break;
        if (i == MAXWAITS) { rx_fail(m, RX_RC_WARN, "BUSY %d scripts are already waiting", MAXWAITS); return; }
        waits[i].m = m; waits[i].job = j->id;
        snprintf(waits[i].field, sizeof waits[i].field, "%s", r->field);
        logline("arexx wait for job %ld (%s)", j->id, rx_statename(j->state));
        return;
    }
    rx_ok(m, rxout);
}

static void rx_cancel(rexx_msg *m, const rx_req *r)
{
    rx_job *j = find_job(r->job);
    if (!j) { rx_fail(m, RX_RC_ERROR, "NOJOB there is no job %ld", r->job); return; }
    if (rx_final(j->state)) { rx_fail(m, RX_RC_WARN, "FINISHED job %ld is already %s", j->id, rx_statename(j->state)); return; }
    if (j->state == RXJ_CONFIRM) {
        if (!rexx_prepare(m, "declined")) { rx_fail(m, RX_RC_ERROR, "NOMEM no memory for the answer; nothing was done"); return; }
        decline("declined (ARexx CANCEL)"); rx_ok(m, "declined"); return;
    }
    if (j != active || !in_flight || !j->can_cancel) {
        rx_fail(m, RX_RC_WARN, "NOTCANCELLABLE job %ld is in phase %s, which cannot be cancelled",
                j->id, j->phase[0] ? j->phase : "start");
        return;
    }
    if (!rexx_prepare(m, "requested")) { rx_fail(m, RX_RC_ERROR, "NOMEM no memory for the answer; nothing was done"); return; }
    cur.cancel = 1; j->cancel_asked = 1;
    apkg_cancel_request(cur.common_cancel);
    status("cancelling...");
    rx_ok(m, "requested");
}

static void rexx_dispatch(rexx_msg *m, const char *line)
{
    rx_req r; char err[300];
    log_command(line);
    if (rx_parse(line, &r, err, sizeof err) != RX_RC_OK) { rx_fail(m, RX_RC_FAIL, "%s", err); return; }
    switch (r.cmd) {
    case RXC_VERSION:
        snprintf(rxout, sizeof rxout, "PkgManager %s ARexx %d", PM_VERSION, RX_INTERFACE);
        rx_ok(m, rxout); break;
    case RXC_HELP:         rx_ok(m, rx_help()); break;
    case RXC_LIST:         rx_list(m, &r); break;
    case RXC_INFO:         rx_info(m, &r); break;
    case RXC_REQUIREMENTS: rx_requirements(m, &r); break;
    case RXC_SHOW:         rx_show(m, &r); break;
    case RXC_OUTDATED:     rx_outdated(m, &r); break;
    case RXC_UPDATE: case RXC_INSTALL: case RXC_REMOVE: case RXC_UPGRADE: case RXC_ROLLBACK:
    case RXC_RUN: case RXC_VERIFY: case RXC_UPGRADEALL:
        rx_start(m, &r); break;
    case RXC_JOB: case RXC_WAIT: rx_jobcmd(m, &r); break;
    case RXC_CANCEL:       rx_cancel(m, &r); break;
    case RXC_QUIT:
        if (!rexx_prepare(m, "closing")) { rx_fail(m, RX_RC_ERROR, "NOMEM no memory for the answer; nothing was done"); break; }
        if (confirming) decline("declined (ARexx QUIT)");
        if (in_flight) close_requested(); else rexx_quit = 1;
        rx_ok(m, "closing");
        break;
    case RXC_LASTERROR: {
        char text[600];
        snprintf(text, sizeof text, "%s", rexx_lasterror(m));
        rexx_reply(m, RX_RC_OK, text, REXX_KEEP);
    } break;
    default: rx_fail(m, RX_RC_FAIL, "BADCOMMAND"); break;
    }
}

static void rexx_command(rexx_msg *m, const char *line)
{
    rexx_dispatch(m, line);
    quiet = 0;
}

/* ------------------------------------------------------------------ main */

static Object *help_button(const char *label, const char *help)
{
    Object *o = SimpleButton(label);
    if (o) SetAttrs(o, MUIA_ShortHelp, (IPTR)help, TAG_DONE);
    return o;
}

int ak_unpack_author_archive(const char *, const char *, char[160]);
static int real_main(int argc, char **argv)
{
    ULONG sigs = 0, portsig, rxsig;
    IPTR ret;
    int i, quit = 0;
    const char *rexxlib = NULL;
    static char title[64];
    static const char *prefs_pages[] = { "Software Sources", "System Updates", NULL };

    /* Channel archives may be rebuilt from authors' ZIP and LHA archives,
     * with the readers this program installs apkg 0.8 packages with. */
    apkg_client_unpacker(ak_unpack_author_archive);

    for (i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--log") && i + 1 < argc) {
            snprintf(log_path, sizeof log_path, "%s", argv[++i]);
            logf = fopen(log_path, "w");
        }
        else if (!strcmp(argv[i], "--root") && i + 1 < argc) snprintf(root, sizeof root, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--slow") && i + 1 < argc) job_set_slow(atoi(argv[++i]));
        else if (!strcmp(argv[i], "--yes")) auto_yes = 1;
        else if (!strcmp(argv[i], "--no-text-view")) no_view = 1;
        else if (!strcmp(argv[i], "--no-auto")) no_auto = 1;
        else if (!strcmp(argv[i], "--updates") || !strcasecmp(argv[i], "UPDATES")) start_updates = 1;
        else if (!strcmp(argv[i], "--rexxlib") && i + 1 < argc) rexxlib = argv[++i];
        else if (!strcmp(argv[i], "--similar") && i + 1 < argc) snprintf(start_similar, sizeof start_similar, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--catalogue") && i + 1 < argc) snprintf(catalogue_url, sizeof catalogue_url, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--test-nomem") && i + 1 < argc) {
            const char *w = argv[++i];
            if (!strcmp(w, "start")) job_test_nomem();
            else if (!strcmp(w, "result")) rexx_test_nomem();
            else if (!strcmp(w, "prepare")) rexx_test_nomem_prepare();
        }

    {
        /* This program's file: what a self-update replaces. */
        char name[256] = "", drawer[PKG_MAXPATH] = "";
        if (!GetProgramName((STRPTR)name, sizeof name) || !name[0]) snprintf(name, sizeof name, "PkgManager");
        if (GetProgramDir() && NameFromLock(GetProgramDir(), (STRPTR)drawer, sizeof drawer)) {
            snprintf(self_program, sizeof self_program, "%s", drawer);
            AddPart((STRPTR)self_program, FilePart((STRPTR)name), sizeof self_program);
        }
    }
    display_hook.h_Entry = (HOOKFUNC)(APTR)AROS_ASMSYMNAME(display_func);
    src_display_hook.h_Entry = (HOOKFUNC)(APTR)AROS_ASMSYMNAME(src_display_func);

    port = CreateMsgPort();
    if (!port) return RETURN_FAIL;
    portsig = 1UL << port->mp_SigBit;

    rexx_open(rexxlib);
    rxsig = rexx_sigmask();
    logline("start PkgManager %s root %s: %s", PM_VERSION, root, rexx_state());
    snprintf(title, sizeof title, "%s", rexx_active() ? "PkgManager" : "PkgManager (no ARexx port)");

    {
        lk_setup ls;
        memset(&ls, 0, sizeof ls);
        ls.status = status_plain;
        ls.log = logline;
        ls.no_view = no_view;
        lk_init(&ls);
    }
    if (!pic_init()) {
        rexx_close("CLOSING PkgManager could not start");
        lk_finish(); lk_free(); DeleteMsgPort(port);
        return RETURN_FAIL;
    }
    {
        /* Everything a button does is in the menu too, by name. */
        static struct NewMenu nm[] = {
            { NM_TITLE, (STRPTR)"Project",        NULL, 0, 0, NULL },
            { NM_ITEM,  (STRPTR)"About...",       (STRPTR)"?", 0, 0, (APTR)ID_ABOUT },
            { NM_ITEM,  NM_BARLABEL,              NULL, 0, 0, NULL },
            { NM_ITEM,  (STRPTR)"Quit",           (STRPTR)"Q", 0, 0, (APTR)ID_QUIT },
            { NM_TITLE, (STRPTR)"Catalogue",      NULL, 0, 0, NULL },
            { NM_ITEM,  (STRPTR)"Refresh",        (STRPTR)"U", 0, 0, (APTR)ID_UPDATE },
            { NM_ITEM,  (STRPTR)"Update all...",  NULL, 0, 0, (APTR)ID_UPGRADEALL },
            { NM_ITEM,  NM_BARLABEL,              NULL, 0, 0, NULL },
            { NM_ITEM,  (STRPTR)"Similar projects...", (STRPTR)"S", 0, 0, (APTR)ID_SIMILAR },
            { NM_TITLE, (STRPTR)"Package",        NULL, 0, 0, NULL },
            { NM_ITEM,  (STRPTR)"Details...",     (STRPTR)"D", 0, 0, (APTR)ID_DETAILS },
            { NM_ITEM,  NM_BARLABEL,              NULL, 0, 0, NULL },
            { NM_ITEM,  (STRPTR)"Install",        (STRPTR)"I", 0, 0, (APTR)ID_INSTALL },
            { NM_ITEM,  (STRPTR)"Update",         NULL, 0, 0, (APTR)ID_UPGRADE },
            { NM_ITEM,  (STRPTR)"Run",            (STRPTR)"R", 0, 0, (APTR)ID_RUN },
            { NM_ITEM,  (STRPTR)"Roll back",      NULL, 0, 0, (APTR)ID_ROLLBACK },
            { NM_ITEM,  (STRPTR)"Verify",         (STRPTR)"V", 0, 0, (APTR)ID_VERIFY },
            { NM_ITEM,  NM_BARLABEL,              NULL, 0, 0, NULL },
            { NM_ITEM,  (STRPTR)"Open folder",    (STRPTR)"O", 0, 0, (APTR)ID_OPEN },
            { NM_ITEM,  (STRPTR)"Remove",         NULL, 0, 0, (APTR)ID_REMOVE },
            { NM_TITLE, (STRPTR)"Settings",       NULL, 0, 0, NULL },
            { NM_ITEM,  (STRPTR)"Preferences...", (STRPTR)"P", 0, 0, (APTR)ID_PREFS },
            { NM_END,   NULL,                     NULL, 0, 0, NULL }
        };
        menus = MUI_MakeObject(MUIO_MenustripNM, (IPTR)nm, 0);
    }
    title_font_open();
    pic_icon2 = pic_new(PM_ICON_W, PM_ICON_H, 0, 0, 0);
    for (i = 0; i < PM_SHOTS; i++) pic_car[i] = pic_new(car_w, car_h, 0, 0, 0);
    app = ApplicationObject,
        MUIA_Application_Title,       (IPTR)"PkgManager",
        MUIA_Application_Author,      (IPTR)AROSPKG_AUTHOR,
        MUIA_Application_Version,     (IPTR)"$VER: PkgManager " PM_VERSION " (" PM_DATE ")",
        MUIA_Application_Description, (IPTR)"Install software from Software Sources",
        MUIA_Application_Base,        (IPTR)"PKGMANAGER",
        SubWindow, (win = WindowObject,
            MUIA_Window_Title, (IPTR)title,
            MUIA_Window_ID,    MAKE_ID('P','K','G','M'),
            MUIA_Window_Menustrip, (IPTR)menus,
            MUIA_Window_LeftEdge, 100, MUIA_Window_TopEdge, 40,
            MUIA_Window_Width, 760,   MUIA_Window_Height, 560,
            WindowContents, (VGroup,
                Child, (pg_main = PageGroup,
                    /* The list and the selected application under it. */
                    Child, (VGroup,
                        Child, (HGroup,
                            Child, (VGroup,
                                MUIA_HorizWeight, 28,
                                Child, (HGroup,
                                    Child, Label2("Search:"),
                                    Child, (str_search = StringObject,
                                        MUIA_Frame, MUIV_Frame_String,
                                        MUIA_CycleChain, 1,
                                        MUIA_ShortHelp, (IPTR)"Names and summaries; Return searches.",
                                    End),
                                End),
                                Child, (lst_side = ListviewObject,
                                    MUIA_CycleChain, 1,
                                    MUIA_Listview_List, (lst_sidelist = ListObject,
                                        MUIA_Frame, MUIV_Frame_InputList,
                                    End),
                                End),
                            End),
                            Child, (BalanceObject, End),
                            Child, (VGroup,
                                Child, (HGroup,
                                    Child, (txt_view = name_text()),
                                    Child, HSpace(0),
                                    Child, (chk_inst = ImageObject,
                                        ImageButtonFrame,
                                        MUIA_InputMode,      MUIV_InputMode_Toggle,
                                        MUIA_Image_Spec,     MUII_CheckMark,
                                        MUIA_Image_FreeVert, TRUE,
                                        MUIA_Background,     MUII_ButtonBack,
                                        MUIA_ShowSelState,   FALSE,
                                        MUIA_CycleChain,     1,
                                        MUIA_ShortHelp,      (IPTR)"List only what is installed of the chosen view or category.",
                                    End),
                                    Child, Label1("Installed only"),
                                    Child, (btn_upall  = SimpleButton("Update all...")),
                                    Child, (btn_update = SimpleButton("Refresh")),
                                End),
                                Child, (lst = ListviewObject,
                                    MUIA_CycleChain, 1,
                                    MUIA_Listview_List, (lst_list = ListObject,
                                        MUIA_Frame,           MUIV_Frame_InputList,
                                        MUIA_List_Format,     (IPTR)",BAR,BAR,BAR,",
                                        MUIA_List_Title,      TRUE,
                                        MUIA_List_DisplayHook, (IPTR)&display_hook,
                                    End),
                                End),
                                Child, (HGroup,
                                    Child, (VGroup,
                                        Child, (txt_name = name_text()),
                                        Child, (txt_facts = TextObject,
                                            MUIA_Font, MUIV_Font_Tiny,
                                            MUIA_Text_Contents, (IPTR)"",
                                            MUIA_Text_SetMin, FALSE,
                                            MUIA_Text_Shorten, MUIV_Text_Shorten_ElideRight,
                                        End),
                                    End),
                                    Child, (VGroup, MUIA_HorizWeight, 0,
                                        Child, VSpace(0),
                                        Child, (HGroup,
                                            Child, (btn_open    = SimpleButton("Open folder")),
                                            Child, (btn_details = SimpleButton("Details...")),
                                            Child, (btn_similar = help_button("Similar...",
                                                "Ask the project index for projects that resemble a name or a few words.")),
                                        End),
                                        Child, VSpace(0),
                                    End),
                                End),
                            End),
                        End),
                    End),
                    /* The page of one application. */
                    Child, (VGroup,
                        Child, (HGroup,
                            Child, (btn_back = glyph_button(glyph_back, 12, "Back", "Back to the list")),
                            Child, HSpace(0),
                        End),
                        Child, (grp_head = HGroup,
                            MUIA_Frame, MUIV_Frame_Group,
                            MUIA_Background, MUII_GroupBack,
                            Child, (VGroup, MUIA_HorizWeight, 0,
                                Child, pic_icon2,
                                Child, VSpace(0),
                            End),
                            Child, (VGroup,
                                Child, (txt_name2 = name_text()),
                                Child, (txt_sum2 = summary_text()),
                                Child, (txt_facts2 = TextObject,
                                    MUIA_Font, MUIV_Font_Tiny,
                                    MUIA_Text_Contents, (IPTR)"\n",
                                    MUIA_Text_SetMin, FALSE,
                                    MUIA_Text_Shorten, MUIV_Text_Shorten_ElideRight,
                                End),
                            End),
                            Child, (VGroup, MUIA_HorizWeight, 0,
                                Child, (btn_main2 = main_button()),
                                Child, (HGroup,
                                    Child, (btn_open2   = SimpleButton("Open folder")),
                                    Child, (btn_remove2 = SimpleButton("Remove")),
                                End),
                                Child, VSpace(0),
                            End),
                        End),
                        /* The screenshots in a strip, one shown at a time. */
                        Child, (grp_car = ScrollgroupObject,
                            MUIA_ShowMe, FALSE,
                            MUIA_Scrollgroup_FreeVert, FALSE,
                            MUIA_Scrollgroup_FreeHoriz, TRUE,
                            MUIA_FixHeight, car_h + 24,
                            MUIA_Scrollgroup_Contents, (virt_car = VirtgroupObject,
                                MUIA_Group_Horiz, TRUE,
                                MUIA_Group_HorizSpacing, CAR_GAP,
                                Child, pic_car[0], Child, pic_car[1], Child, pic_car[2],
                                Child, pic_car[3], Child, pic_car[4], Child, pic_car[5],
                            End),
                        End),
                        Child, (grp_carnav = HGroup,
                            MUIA_ShowMe, FALSE,
                            Child, (btn_prev = SimpleButton("_Previous")),
                            Child, (txt_caption = TextObject,
                                MUIA_Text_Contents, (IPTR)"",
                                MUIA_Text_SetMin, FALSE,
                                MUIA_HorizWeight, 400,
                            End),
                            Child, (btn_next = SimpleButton("_Next")),
                        End),
                        Child, (reg_page = RegisterGroup(page_titles),
                            MUIA_CycleChain, 1,
                            Child, lk_view(LK_PKGABOUT, 6, LK_V_SCROLL, 72),
                            Child, lk_view(LK_DETAIL, 6, LK_V_SCROLL, 72),
                        End),
                    End),
                End),
                /* In the window only while something runs. */
                Child, (grp_progress = HGroup,
                    MUIA_ShowMe, FALSE,
                    Child, (gauge = GaugeObject,
                        MUIA_Frame, MUIV_Frame_Gauge,
                        MUIA_Gauge_Horiz, TRUE,
                        MUIA_Gauge_Max, 100,
                        MUIA_Gauge_Current, 0,
                        MUIA_Gauge_InfoText, (IPTR)"",
                    End),
                    Child, (btn_cancel = SimpleButton("Cancel")),
                End),
                Child, lk_view(LK_STATUS, 2, LK_V_FRAME, 48),
            End),
        End),
        SubWindow, (win_about = WindowObject,
            MUIA_Window_Title, (IPTR)"About PkgManager",
            MUIA_Window_ID, MAKE_ID('P','K','G','A'),
            MUIA_Window_Width, 460,
            WindowContents, (VGroup,
                Child, lk_view(LK_ABOUT, 11, 0, 50),
                Child, lk_view(LK_RELEASE, 6, LK_V_FRAME, 46),
                Child, (HGroup,
                    Child, (btn_sysupdates = SimpleButton("System Updates...")),
                    Child, (btn_about_close = SimpleButton("Close")),
                End),
            End),
        End),
        SubWindow, (win_confirm = WindowObject,
            MUIA_Window_Title, (IPTR)"PkgManager: confirm",
            MUIA_Window_ID,    MAKE_ID('P','K','G','C'),
            MUIA_Window_LeftEdge, 200, MUIA_Window_TopEdge, 140,
            MUIA_Window_Width, 580,
            WindowContents, (VGroup,
                Child, lk_view(LK_CONFIRM, 16, LK_V_SCROLL, 64),
                Child, (HGroup,
                    Child, (btn_proceed = SimpleButton("_Proceed")),
                    Child, (btn_tech = SimpleButton("_Technical details")),
                    Child, (btn_decline = SimpleButton("_Cancel")),
                End),
            End),
        End),
        SubWindow, (win_prefs = WindowObject,
            MUIA_Window_Title, (IPTR)"PkgManager: Preferences",
            MUIA_Window_ID,    MAKE_ID('P','K','G','P'),
            MUIA_Window_Width, 620,
            WindowContents, (VGroup,
                Child, (reg_prefs = RegisterGroup(prefs_pages),
                    MUIA_CycleChain, 1,
                    Child, (VGroup,
                        Child, (lst_src = ListviewObject,
                            MUIA_CycleChain, 1,
                            MUIA_Listview_List, (lst_srclist = ListObject,
                                MUIA_Frame,           MUIV_Frame_InputList,
                                MUIA_List_Format,     (IPTR)",BAR,BAR,",
                                MUIA_List_Title,      TRUE,
                                MUIA_List_DisplayHook, (IPTR)&src_display_hook,
                            End),
                        End),
                        Child, lk_view(LK_PREFS, 4, LK_V_FRAME, 64),
                        Child, (HGroup,
                            Child, (btn_src_add     = help_button("Add...", "Add a source by its name, address and channel id.")),
                            Child, (btn_src_remove  = help_button("Remove...", "Remove the selected source from the list; installed applications stay.")),
                            Child, (btn_src_toggle  = help_button("Enable/Disable", "Leave the selected source out of the catalogue, or take it back in (also: double-click, or click its box).")),
                            Child, (btn_src_refresh = help_button("Refresh", "Fetch the selected source's index now.")),
                        End),
                    End),
                    Child, (VGroup,
                        Child, (txt_sys = TextObject,
                            MUIA_Text_Contents, (IPTR)"",
                            MUIA_Text_SetMin, FALSE,
                        End),
                        Child, (HGroup,
                            Child, Label1("Source:"),
                            Child, (cyc_sys = CycleObject,
                                MUIA_Cycle_Entries, (IPTR)prefs_pages,
                                MUIA_CycleChain, 1,
                            End),
                            Child, (btn_sys_set = help_button("Use for system updates",
                                "Take the system package from the chosen source. This grants nothing: what may be installed stays the root's policy.")),
                        End),
                        Child, VSpace(0),
                    End),
                End),
                Child, (HGroup,
                    Child, HSpace(0),
                    Child, (btn_prefs_close = SimpleButton("Close")),
                End),
            End),
        End),
        SubWindow, (win_add = WindowObject,
            MUIA_Window_Title, (IPTR)"Add a Software Source",
            MUIA_Window_ID,    MAKE_ID('P','K','G','N'),
            MUIA_Window_Width, 460,
            WindowContents, (VGroup,
                Child, (ColGroup(2),
                    Child, Label2("Name:"),
                    Child, (str_add_name = StringObject, MUIA_Frame, MUIV_Frame_String, MUIA_CycleChain, 1,
                        MUIA_String_MaxLen, PM_SOURCE_NAME, MUIA_ShortHelp, (IPTR)"A short name of your choice, such as aros-archives.", End),
                    Child, Label2("Address:"),
                    Child, (str_add_url = StringObject, MUIA_Frame, MUIV_Frame_String, MUIA_CycleChain, 1,
                        MUIA_String_MaxLen, PM_SOURCE_URL, MUIA_ShortHelp, (IPTR)"https://... or a drawer, as the publisher gives it.", End),
                    Child, Label2("Channel id:"),
                    Child, (str_add_id = StringObject, MUIA_Frame, MUIV_Frame_String, MUIA_CycleChain, 1,
                        MUIA_String_MaxLen, 33, MUIA_ShortHelp, (IPTR)"32 hexadecimal digits, published with the source.", End),
                End),
                Child, (HGroup,
                    Child, (btn_add_ok = SimpleButton("Add")),
                    Child, HSpace(0),
                    Child, (btn_add_cancel = SimpleButton("Cancel")),
                End),
            End),
        End),
        SubWindow, (win_similar = WindowObject,
            MUIA_Window_Title, (IPTR)"PkgManager: similar projects",
            MUIA_Window_ID,    MAKE_ID('P','K','G','S'),
            MUIA_Window_Width, 620, MUIA_Window_Height, 440,
            WindowContents, (VGroup,
                Child, (HGroup,
                    Child, Label2("Words:"),
                    Child, (str_similar = StringObject, MUIA_Frame, MUIV_Frame_String, MUIA_CycleChain, 1,
                        MUIA_String_MaxLen, PM_SIMILAR_WORDS + 1,
                        MUIA_ShortHelp, (IPTR)"A name, or a few words of description; Return searches.", End),
                    Child, (btn_similar_go = SimpleButton("_Search")),
                End),
                Child, lk_view(LK_SIMILAR, 14, LK_V_SCROLL, 72),
                Child, (HGroup,
                    Child, (txt_similar = TextObject,
                        MUIA_Text_Contents, (IPTR)"",
                        MUIA_Text_SetMin, FALSE,
                        MUIA_Text_Shorten, MUIV_Text_Shorten_ElideRight,
                    End),
                    Child, (btn_similar_close = SimpleButton("Close")),
                End),
            End),
        End),
    End;

    if (!app) { rexx_close("CLOSING PkgManager could not open its window"); lk_finish(); lk_free(); pic_exit(); DeleteMsgPort(port); return RETURN_FAIL; }

    lk_owner(LK_ABOUT, win_about); lk_owner(LK_RELEASE, win_about);
    lk_owner(LK_DETAIL, win); lk_owner(LK_PKGABOUT, win);
    lk_owner(LK_STATUS, win); lk_owner(LK_CONFIRM, win_confirm);
    lk_owner(LK_PREFS, win_prefs);
    lk_owner(LK_SIMILAR, win_similar);
    lk_begin(LK_ABOUT);
    lk_add(LK_ABOUT, "\33bPkgManager " PM_VERSION "\33n\n\n" AROSPKG_ABOUT_HEAD "\n", NULL, 0);
    lk_add_field(LK_ABOUT, "Project website", AROSPKG_HOMEPAGE);
    lk_add(LK_ABOUT, "\n\n" AROSPKG_ABOUT_TAIL, NULL, 0);
    lk_end(LK_ABOUT);
    about_text("PkgManager and apkg are part of the system. They are updated with it, from the source chosen in Preferences > System Updates.");

#define NOTIFY_PRESS(o, id) DoMethod(o, MUIM_Notify, MUIA_Pressed, FALSE, (IPTR)app, 2, MUIM_Application_ReturnID, id)
    DoMethod(win, MUIM_Notify, MUIA_Window_CloseRequest, TRUE, (IPTR)app, 2, MUIM_Application_ReturnID, MUIV_Application_ReturnID_Quit);
    DoMethod(str_search, MUIM_Notify, MUIA_String_Acknowledge, MUIV_EveryTime, (IPTR)app, 2, MUIM_Application_ReturnID, ID_SEARCH);
    DoMethod(lst_side, MUIM_Notify, MUIA_List_Active, MUIV_EveryTime, (IPTR)app, 2, MUIM_Application_ReturnID, ID_FILTER);
    DoMethod(chk_inst, MUIM_Notify, MUIA_Selected, MUIV_EveryTime, (IPTR)app, 2, MUIM_Application_ReturnID, ID_ONLYINST);
    /* Both on the list itself, not on the view around it. */
    DoMethod(lst_list, MUIM_Notify, MUIA_Listview_ClickColumn, MUIV_EveryTime, (IPTR)app, 2, MUIM_Application_ReturnID, ID_ROWCLICK);
    DoMethod(lst_list, MUIM_Notify, MUIA_Listview_DoubleClick, TRUE, (IPTR)app, 2, MUIM_Application_ReturnID, ID_ROWDOUBLE);
    DoMethod(lst, MUIM_Notify, MUIA_List_Active, MUIV_EveryTime, (IPTR)app, 2, MUIM_Application_ReturnID, ID_SELECT);
    NOTIFY_PRESS(btn_about_close, ID_ABOUT_CLOSE);
    NOTIFY_PRESS(btn_sysupdates, ID_SYSUPDATES);
    DoMethod(win_about, MUIM_Notify, MUIA_Window_CloseRequest, TRUE, (IPTR)app, 2, MUIM_Application_ReturnID, ID_ABOUT_CLOSE);
    NOTIFY_PRESS(btn_main2, ID_MAIN);
    NOTIFY_PRESS(btn_remove2, ID_REMOVE);
    NOTIFY_PRESS(btn_open, ID_OPEN);
    NOTIFY_PRESS(btn_open2, ID_OPEN);
    NOTIFY_PRESS(btn_details, ID_DETAILS);
    NOTIFY_PRESS(btn_upall, ID_UPGRADEALL);
    NOTIFY_PRESS(btn_update, ID_UPDATE);
    SetAttrs(btn_upall,  MUIA_HorizWeight, 0, MUIA_ShortHelp, (IPTR)"Update every installed application that has a newer version, one after the other.", TAG_DONE);
    SetAttrs(btn_update, MUIA_HorizWeight, 0, MUIA_ShortHelp, (IPTR)"Fetch the indexes of the enabled Software Sources again.", TAG_DONE);
    NOTIFY_PRESS(btn_back, ID_BACK);
    NOTIFY_PRESS(btn_cancel, ID_CANCEL);
    NOTIFY_PRESS(btn_proceed, ID_PROCEED);
    NOTIFY_PRESS(btn_decline, ID_DECLINE);
    NOTIFY_PRESS(btn_tech, ID_TECH);
    NOTIFY_PRESS(btn_prev, ID_PREV);
    NOTIFY_PRESS(btn_next, ID_NEXT);
    SetAttrs(btn_tech, MUIA_ShortHelp, (IPTR)"The plan as the engine wrote it: every file, size and checksum.", TAG_DONE);
    /* Esc is Zune's window-close key: in the confirmation it declines. */
    DoMethod(win_confirm, MUIM_Notify, MUIA_Window_CloseRequest, TRUE, (IPTR)app, 2, MUIM_Application_ReturnID, ID_DECLINE);
    DoMethod(win_prefs, MUIM_Notify, MUIA_Window_CloseRequest, TRUE, (IPTR)app, 2, MUIM_Application_ReturnID, ID_PREFS_CLOSE);
    NOTIFY_PRESS(btn_prefs_close, ID_PREFS_CLOSE);
    DoMethod(lst_src, MUIM_Notify, MUIA_List_Active, MUIV_EveryTime, (IPTR)app, 2, MUIM_Application_ReturnID, ID_SRC_SELECT);
    DoMethod(lst_srclist, MUIM_Notify, MUIA_Listview_ClickColumn, MUIV_EveryTime, (IPTR)app, 2, MUIM_Application_ReturnID, ID_SRC_CLICK);
    /* Return on a row, or a double click, enables or disables it. */
    DoMethod(lst_srclist, MUIM_Notify, MUIA_Listview_DoubleClick, TRUE, (IPTR)app, 2, MUIM_Application_ReturnID, ID_SRC_DOUBLE);
    NOTIFY_PRESS(btn_src_add, ID_SRC_ADD);
    NOTIFY_PRESS(btn_src_remove, ID_SRC_REMOVE);
    NOTIFY_PRESS(btn_src_toggle, ID_SRC_TOGGLE);
    NOTIFY_PRESS(btn_src_refresh, ID_SRC_REFRESH);
    NOTIFY_PRESS(btn_sys_set, ID_SYS_SET);
    /* Add: Return moves to the next field and adds from the last; Esc or
       Cancel leaves without a change. */
    NOTIFY_PRESS(btn_add_ok, ID_ADD_OK);
    NOTIFY_PRESS(btn_add_cancel, ID_ADD_CANCEL);
    DoMethod(win_add, MUIM_Notify, MUIA_Window_CloseRequest, TRUE, (IPTR)app, 2, MUIM_Application_ReturnID, ID_ADD_CANCEL);
    DoMethod(str_add_name, MUIM_Notify, MUIA_String_Acknowledge, MUIV_EveryTime, (IPTR)win_add, 3, MUIM_Set, MUIA_Window_ActiveObject, (IPTR)str_add_url);
    DoMethod(str_add_url, MUIM_Notify, MUIA_String_Acknowledge, MUIV_EveryTime, (IPTR)win_add, 3, MUIM_Set, MUIA_Window_ActiveObject, (IPTR)str_add_id);
    DoMethod(str_add_id, MUIM_Notify, MUIA_String_Acknowledge, MUIV_EveryTime, (IPTR)app, 2, MUIM_Application_ReturnID, ID_ADD_OK);
    /* Similar projects: Return in the field searches, as the button does. */
    NOTIFY_PRESS(btn_similar, ID_SIMILAR);
    NOTIFY_PRESS(btn_similar_go, ID_SIMILAR_GO);
    NOTIFY_PRESS(btn_similar_close, ID_SIMILAR_CLOSE);
    DoMethod(str_similar, MUIM_Notify, MUIA_String_Acknowledge, MUIV_EveryTime, (IPTR)app, 2, MUIM_Application_ReturnID, ID_SIMILAR_GO);
    DoMethod(win_similar, MUIM_Notify, MUIA_Window_CloseRequest, TRUE, (IPTR)app, 2, MUIM_Application_ReturnID, ID_SIMILAR_CLOSE);
    SetAttrs(btn_similar_go, MUIA_HorizWeight, 0, TAG_DONE);
    SetAttrs(btn_similar_close, MUIA_HorizWeight, 0, TAG_DONE);
#undef NOTIFY_PRESS

    SetAttrs(btn_cancel, MUIA_Disabled, TRUE, MUIA_HorizWeight, 0, TAG_DONE);
    SetAttrs(win, MUIA_Window_Open, TRUE, TAG_DONE);
    if (start_updates) view_state = ST_UPDATES;
    present_load();
    refill("", NULL, start_updates ? "start updates" : "start");
    /* At the start: enabled sources without an index, or with one older
       than two weeks, are fetched, and the catalogue's pictures and dates
       after them; else those alone when there are none or they are a week
       old. Not under --yes or --no-auto. */
    if (!auto_yes && !no_auto && !busy_now() && pm_sources_stale(&srcs, now_utc())) {
        logline("sources stale or not fetched: refreshing at start");
        begin(JOB_COMMON_SOURCES_REFRESH, NULL, "start");
    } else if (!auto_yes && !no_auto && !busy_now() && srcs.n) {
        long long age = pm_media_age(root, now_utc());
        if (age < 0 || age > PM_CATALOGUE_DAYS * 86400LL) {
            logline("pictures and dates %s: fetching at start", age < 0 ? "not here" : "old");
            begin(JOB_PRESENT_FETCH, NULL, "start");
        }
    }

    /* --similar WORDS: the similar-projects window, asking at once. */
    if (start_similar[0]) similar_open(start_similar, 1);

    while (!quit) {
        ret = DoMethod(app, MUIM_Application_NewInput, (IPTR)&sigs);
        if (ret == MUIV_Application_ReturnID_Quit || ret == ID_QUIT) {
            if (confirming) decline("declined (window closed)");
            if (in_flight) close_requested(); else break;
        }
        switch (ret) {
        case ID_ABOUT: SetAttrs(win_about, MUIA_Window_Open, TRUE, MUIA_Window_Activate, TRUE, TAG_DONE); break;
        case ID_ABOUT_CLOSE: SetAttrs(win_about, MUIA_Window_Open, FALSE, TAG_DONE); break;
        case ID_PREFS:
            SetAttrs(win_prefs, MUIA_Window_Open, TRUE, MUIA_Window_Activate, TRUE, TAG_DONE);
            prefs_fill(NULL);
            SetAttrs(win_prefs, MUIA_Window_ActiveObject, (IPTR)lst_src, TAG_DONE);
            break;
        case ID_PREFS_CLOSE:
            SetAttrs(win_add, MUIA_Window_Open, FALSE, TAG_DONE);
            SetAttrs(win_prefs, MUIA_Window_Open, FALSE, TAG_DONE);
            break;
        case ID_SRC_SELECT: src_show(); break;
        case ID_SRC_CLICK: {
            /* A click on the box toggles it at once. */
            IPTR col = 0;
            GetAttr(MUIA_Listview_ClickColumn, lst_srclist, &col);
            if ((LONG)col == 0) { src_toggle(); box_clicked = time(NULL); }
        } break;
        case ID_SRC_DOUBLE:
            /* Return or a double click on the row; a double click on the
               box was two clicks there and is not a third. */
            if (time(NULL) - box_clicked > 1) src_toggle();
            break;
        case ID_SRC_TOGGLE: src_toggle(); break;
        case ID_SRC_ADD: add_open(); break;
        case ID_SRC_REMOVE: src_remove(); break;
        case ID_SRC_REFRESH: { pm_source *s = src_selected(); if (s && !busy_now()) begin(JOB_COMMON_SOURCES_REFRESH, s->name, "window"); } break;
        case ID_SYS_SET: sys_set(); break;
        case ID_ADD_OK: add_ok(); break;
        case ID_ADD_CANCEL: SetAttrs(win_add, MUIA_Window_Open, FALSE, TAG_DONE); break;
        case ID_SIMILAR: similar_open(NULL, 0); break;
        case ID_SIMILAR_GO: similar_go("window"); break;
        case ID_SIMILAR_CLOSE: SetAttrs(win_similar, MUIA_Window_Open, FALSE, TAG_DONE); break;
        case ID_SEARCH: search_acknowledged(); break;
        case ID_FILTER: {
            IPTR a = (IPTR)MUIV_List_Active_Off;
            char want_cat[32] = "";
            int want_view = ST_ALL;
            GetAttr(MUIA_List_Active, lst_side, &a);
            if ((LONG)a == MUIV_List_Active_Off) break;
            if ((LONG)a >= SIDE_FIRST_CAT && (LONG)a - SIDE_FIRST_CAT < cat_count)
                snprintf(want_cat, sizeof want_cat, "%s", cat_names[a - SIDE_FIRST_CAT]);
            else want_view = (LONG)a < SIDE_VIEWS ? (int)a : ST_ALL;
            /* Only a choice that differs is one: refill sets the row too. */
            if (!strcmp(want_cat, cat_chosen) && want_view == view_state) break;
            snprintf(cat_chosen, sizeof cat_chosen, "%s", want_cat);
            view_state = want_view;
            refill_keep("filter");
        } break;
        case ID_ONLYINST: {
            IPTR on = 0;
            GetAttr(MUIA_Selected, chk_inst, &on);
            if (!!on == only_installed) break;
            only_installed = !!on;
            refill_keep("installed only");
        } break;
        case ID_SELECT:  show_detail(); break;
        case ID_DETAILS: page_open(-1); break;
        case ID_ROWDOUBLE: {
            /* Return or a double click opens the row's page, except on its
               button, where it was two presses of that button. */
            IPTR col = 0;
            GetAttr(MUIA_Listview_ClickColumn, lst_list, &col);
            if ((LONG)col != ACTION_COLUMN) page_open(-1);
        } break;
        case ID_ROWCLICK: {
            IPTR col = 0;
            GetAttr(MUIA_Listview_ClickColumn, lst_list, &col);
            if ((LONG)col == ACTION_COLUMN && selected() && !busy_now()) {
                show_detail();
                if (selected()->action == PM_ACT_INSTALLED || selected()->action == PM_ACT_RESTART) page_open(-1);
                else if (main_action) DoMethod(app, MUIM_Application_ReturnID, main_action);
            }
        } break;
        case ID_BACK:    page_close(); break;
        case ID_MAIN:    if (main_action) DoMethod(app, MUIM_Application_ReturnID, main_action); break;
        case ID_UPDATE:  if (!busy_now()) begin(JOB_COMMON_SOURCES_REFRESH, NULL, "window"); break;
        case ID_UPGRADEALL: if (!busy_now()) begin(JOB_COMMON_UPGRADE_ALL, NULL, "window"); break;
        case ID_INSTALL: { pm_app *a = selected(); if (a && can.install) begin(JOB_COMMON_SOURCE_INSTALL, a->name, "window"); } break;
        case ID_UPGRADE: { pm_app *a = selected(); if (a && can.upgrade) begin(JOB_UPGRADE, a->name, "window"); } break;
        case ID_REMOVE:  { pm_app *a = selected(); if (a && can.remove) begin(JOB_REMOVE, a->name, "window"); } break;
        case ID_OPEN:    { pm_app *a = selected(); if (a && can.open) open_folder(a->name); } break;
        case ID_RUN:     { pm_app *a = selected(); if (a && can.run) begin(JOB_RUN, a->name, "window"); } break;
        case ID_VERIFY:  { pm_app *a = selected(); if (a && can.verify) begin(JOB_VERIFY, a->name, "window"); } break;
        case ID_ROLLBACK:{ pm_app *a = selected(); if (a && can.rollback) begin(JOB_ROLLBACK, a->name, "window"); } break;
        case ID_SYSUPDATES:
            SetAttrs(win_about, MUIA_Window_Open, FALSE, TAG_DONE);
            SetAttrs(win_prefs, MUIA_Window_Open, TRUE, MUIA_Window_Activate, TRUE, TAG_DONE);
            prefs_fill(NULL);
            SetAttrs(reg_prefs, MUIA_Group_ActivePage, 1, TAG_DONE);
            break;
        case ID_CANCEL:
            if (in_flight) {
                cur.cancel = 1;
                apkg_cancel_request(cur.common_cancel);
                if (active) active->cancel_asked = 1;
                status("cancelling...");
            }
            break;
        case ID_PROCEED: proceed("confirmed"); break;
        case ID_DECLINE: decline("declined"); break;
        case ID_TECH:    if (confirming && confirm_readable) { confirm_tech = !confirm_tech; confirm_show(); } break;
        case ID_PREV:    show_shot(shot_now - 1); break;
        case ID_NEXT:    show_shot(shot_now + 1); break;
        }
        if (sigs) {
            sigs = Wait(sigs | portsig | rxsig | lk_signal() | SIGBREAKF_CTRL_C);
            if (sigs & SIGBREAKF_CTRL_C) {
                if (confirming) decline("declined (break)");
                if (in_flight) close_requested(); else break;
            }
            if (sigs & portsig) {
                pm_msg *m;
                while ((m = (pm_msg *)GetMsg(port))) { if (on_message(m)) quit = 1; FreeVec(m); }
                progress_show();
            }
            if (sigs & rxsig) rexx_poll(rexx_command);
            if (sigs & lk_signal()) lk_poll();
        }
        if (rexx_quit && !busy_now()) break;
    }

    /* The worker's last message says the operation ended; the code it ran
       is unloaded only once the worker is gone. */
    logline("worker gone %ld ms after done", job_wait_gone(3000, still_waiting));
    {
        pm_msg *pending;
        while ((pending = (pm_msg *)GetMsg(port))) {
            FreeVec(pending->common_preview); FreeVec(pending->common_record);
            FreeVec(pending->common_catalogue); FreeVec(pending->listing);
            FreeVec(pending);
        }
    }
    for (i = 0; i < MAXWAITS; i++)
        if (waits[i].m) { rexx_reply(waits[i].m, RX_RC_ERROR, NULL, "CLOSING PkgManager has quit"); waits[i].m = NULL; }
    rexx_close("CLOSING PkgManager has quit");
    row_images_free();
    if (side_badge) DoMethod(lst_sidelist, MUIM_List_DeleteImage, (IPTR)side_badge);
    if (side_badgeobj) MUI_DisposeObject(side_badgeobj);
    if (src_on) DoMethod(lst_srclist, MUIM_List_DeleteImage, (IPTR)src_on);
    if (src_off) DoMethod(lst_srclist, MUIM_List_DeleteImage, (IPTR)src_off);
    if (src_onobj) MUI_DisposeObject(src_onobj);
    if (src_offobj) MUI_DisposeObject(src_offobj);
    MUI_DisposeObject(app);
    lk_finish();
    lk_free();
    pic_exit();
    if (title_font) CloseFont(title_font);
    FreeVec(common_preview_text);
    FreeVec(last_verify.text);
    apkg_cancel_free(cur.common_cancel);
    free(upall_names);
    free(confirm_readable);
    pm_present_free(&pres);
    pm_apps_free(&apps);
    DeleteMsgPort(port);
    logline("quit");
    if (logf) fclose(logf);
    return RETURN_OK;
}

int main(int argc, char **argv)
{
    return pkg_run_with_stack(real_main, argc, argv);
}
