/* niblink-gui: two-pane explorer (PC | HP) on libniblink, SDL3 + Nuklear. Server mode only.
 *   niblink-gui [--dev PATH] [--rate 9600|15360] [--connect] [--upload FILE] [--download LEVEL:FILE]
 *               [--shot FILE.png]
 * The options after --dev are the test automation: run at start in this order; --shot saves the
 * window when the queue is idle and exits. SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software renders
 * without a display. All HP calls run in worker.c; this file never blocks. */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif
#ifdef _WIN32                           /* the POSIX calls used here, as Windows has them */
#define realpath(p, r) _fullpath((r), (p), PATH_MAX)
static struct tm *localtime_r(const time_t *t, struct tm *tm) { return localtime_s(tm, t) ? NULL : tm; }
#endif
#include "nkcfg.h"
#include "worker.h"
#include "help.h"
#include "hpchar.h"
#include "objview.h"
#include "restore.h"
#include "bstore.h"
#include "theme.h"
#include "dbgtext.h"

#define WIN_W 980
#ifndef WIN_H
#define WIN_H 640
#endif
#define FONT_PT 15.0f

/* each window its own SDL window, renderer, Nuklear context and fonts; ctx win ren density are
   the current one's (use_win) */
typedef struct gwin {
    SDL_Window *win;
    SDL_Renderer *ren;
    struct nk_context *ctx;
    struct nk_user_font uf, mf;     /* text, monospaced */
    struct nk_user_font tf, hf, bf; /* About's title, Help's headings, Help's text (1 pt larger) */
    struct nk_user_font cf;         /* Help's code (`...` in the manual): monospaced */
    SDL_Texture *icon;              /* About: the icon (made in this window's renderer) */
    float density;
    int kind;                       /* help: the page it was made for */
    int rem, rx, ry, rw, rh;        /* closed: its place, for the next opening */
    char title[64];
} gwin_t;
enum { GW_MAIN, GW_PV, GW_LC, GW_RO, GW_DBG, GW_CAP, GW_PROP, GW_KPROMPT, GW_KPORT,
       GW_PICK, GW_NAME, GW_BK, GW_RS, GW_DL, GW_ASK, GW_HELP, GW_SET, GW_HIST, GW_BKW, GW_STK, GW_N };
static gwin_t gw[GW_N];
static gwin_t *gcur = &gw[GW_MAIN];
static SDL_Window *mouse_win;           /* the window of the last mouse motion (tooltips only there) */
static struct nk_context *ctx;
static SDL_Window *win;
static SDL_Renderer *ren;
static float density = 1.0f;
#define ufont (gcur->uf)
#define mfont (gcur->mf)
#define tfont (gcur->tf)
#define hfont (gcur->hf)
#define bfont (gcur->bf)
#define cfont (gcur->cf)

static void use_win(gwin_t *g)
{
    gcur = g;
    ctx = g->ctx;
    win = g->win;
    ren = g->ren;
    density = g->density;
}

/* ---- fonts: SF/DejaVu if there, else the Nuklear one; baked in pixels, used in points ---- */
static float font_width(nk_handle h, float height, const char *t, int len)
{
    const struct nk_user_font *p = h.ptr;
    (void)height;
    return p->width(p->userdata, p->height, t, len) / density;
}

static void font_query(nk_handle h, float height, struct nk_user_font_glyph *g, nk_rune c, nk_rune next)
{
    const struct nk_user_font *p = h.ptr;
    (void)height;
    p->query(p->userdata, p->height, g, c, next);
    g->offset.x /= density;
    g->offset.y /= density;
    g->width /= density;
    g->height /= density;
    g->xadvance /= density;
}

/* the first of files that loads, else Nuklear's own; the data stays until the atlas is baked */
static struct nk_font *add_font(struct nk_font_atlas *at, const char *const *files, int nf, float pt,
                                void **data)
{
    /* Latin-1 and the HP's symbols (hpchar.c: Greek, arrows, math, ■ ▶) */
    static const nk_rune ranges[] = { 0x20, 0xFF, 0x0370, 0x03FF, 0x2014, 0x203A, 0x2190, 0x2193,
                                      0x2202, 0x2265, 0x25A0, 0x25B6, 0 };
    size_t sz;
    *data = NULL;
    for (int i = 0; !*data && i < nf; i++)
        *data = SDL_LoadFile(files[i], &sz);
    if (*data) {
        struct nk_font_config c = nk_font_config(pt * density);
        c.range = ranges;
        struct nk_font *f = nk_font_atlas_add_from_memory(at, *data, sz, pt * density, &c);
        if (f)
            return f;
    }
    return nk_font_atlas_add_default(at, 13.0f * density, NULL);
}

static void user_font(struct nk_user_font *u, struct nk_font *f)
{
    *u = f->handle;
    u->userdata = nk_handle_ptr(&f->handle);
    u->height /= density;
    u->width = font_width;
    u->query = font_query;
}

static void setup_fonts(void)
{
    static const char *const files[] = { "/System/Library/Fonts/SFNS.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf" };
    static const char *const mono[] = { "/System/Library/Fonts/SFNSMono.ttf",
                                        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf" };
    struct nk_font_atlas *at = nk_sdl_font_stash_begin(ctx);
    void *d1, *d2, *d3, *d4, *d5, *d6;
    struct nk_font *f = add_font(at, files, 2, FONT_PT, &d1), *m = add_font(at, mono, 2, FONT_PT - 1, &d2);
    struct nk_font *t = add_font(at, files, 2, 27.0f, &d3), *hd = add_font(at, files, 2, FONT_PT + 7, &d4),
                    *bd = add_font(at, files, 2, FONT_PT + 1, &d5), *cd = add_font(at, mono, 2, FONT_PT, &d6);
    nk_sdl_font_stash_end(ctx);
    SDL_free(d1);
    SDL_free(d2);
    SDL_free(d3);
    SDL_free(d4);
    SDL_free(d5);
    SDL_free(d6);
    user_font(&ufont, f);
    user_font(&mfont, m);
    user_font(&tfont, t);
    user_font(&hfont, hd);
    user_font(&bfont, bd);
    user_font(&cfont, cd);
    nk_style_set_font(ctx, &ufont);
}

/* ---- PC side: a directory browser ---- */
typedef struct pcent {
    char name[256];
    int dir;
    unsigned prolog;    /* an HP binary file: its object's prolog, else 0 */
    long size;          /* nibbles: the object's own size in an HP binary file, else 2 * bytes */
    time_t mtime;
    unsigned char mk;   /* (pc_sort: the selection travels with the row) */
} pcent_t;

/* the size of a PC file in nibbles: an HPHP48-/HPHP49- file counts its object (odd sizes show .5 B,
   as on the HP), any other file its bytes; *prolog = the object's prolog, else 0 */
static long pc_nibs(const char *path, long bytes, unsigned *prolog)
{
    char h[7], m[NL_MSGLEN];
    uint8_t *o;
    long n;
    FILE *f;
    *prolog = 0;
    if (bytes < 8 || bytes > (1L << 20) || !(f = fopen(path, "rb")))
        return 2 * bytes;
    int hp = nl_hphead(h, fread(h, 1, 7, f));
    fclose(f);
    if (!hp || nl_read_hpfile(path, &o, &n, m))
        return 2 * bytes;
    if (n >= 5)
        *prolog = (unsigned)nl_nibs_num(o);
    free(o);
    return n;
}

static char pcdir[PATH_MAX];
static char pcedit[PATH_MAX];
static pcent_t *pcl;
static int npc;

/* a plain press on a row of a multi-selection keeps it (a drag may start); released without
   a drag, only that row stays selected (Finder) */
static struct { unsigned char *m; int n, idx, win; } narrow;

/* the PC list's order: a column, ascending or not (prefs pcsort=); folders stay on top */
enum { PCS_NAME, PCS_TYPE, PCS_SIZE, PCS_DATE };
static int pcsort, pcsort_desc;

static int pc_cmp(const void *a, const void *b)
{
    const pcent_t *x = a, *y = b;
    int c = 0;
    if (x->dir != y->dir)
        return y->dir - x->dir;
    switch (pcsort) {
    case PCS_TYPE:                      /* other files after the HP ones */
        c = !x->prolog != !y->prolog ? (x->prolog ? -1 : 1)
            : x->prolog ? strcasecmp(hp_typename(x->prolog), hp_typename(y->prolog)) : 0;
        break;
    case PCS_SIZE: c = (x->size > y->size) - (x->size < y->size); break;
    case PCS_DATE: c = (x->mtime > y->mtime) - (x->mtime < y->mtime); break;
    default: break;
    }
    if (!c)
        c = strcasecmp(x->name, y->name);
    return pcsort_desc ? -c : c;
}

static unsigned char *pcmark;
static int pcsel, trash_arm;      /* defined below */
static char pcfind[128];          /* PC pane filter: names containing it (any case); "" = all */
static int pcfind_focus;          /* Cmd/Ctrl+F: focus the filter field */
/* Settings (set_window), saved in the prefs */
static int pchidden;                    /* Files: the PC pane lists hidden files (.name; prefs pchidden=) */
static int upstr;                       /* Files: a file without HP header goes up as a string at once (else ask; upstr=) */
static int dlnoext;                     /* Files: downloads named NAME, not NAME.hp (dlnoext=) */
static int srvquit;                     /* Connection: quitting NibLink quits the HP's server (srvquit=) */
static char entfile[PATH_MAX];          /* Debugger: the user's entries file ("" = none; entfile=) */
static int memlines = 4;                /* Debugger: lines of a new memory view, 4 8 16 32 (memlines=) */
static const char *const dbgviews_def[3] = { "D0:h:5,D1:h:5,PC:h:4", "D1:r:12", "" };
static char dbgviews[3][200] = { "D0:h:5,D1:h:5,PC:h:4", "D1:r:12", "" };   /* Debugger: the views a session
                                           starts with, as it had them last: ML's [0], RPL's [1] (registers,
                                           @pointers), the address views of both [2]: TARGET:h|r:LINES, ...
                                           (dbgviews=, dbgviewsr=, dbgviewsa=) */
static int test_run;                    /* --shot: a test run (keeps the user's prefs, built-in defaults) */

/* PC entry i shown under the filter (".." always) */
static int pc_shown(int i)
{
    const char *n = pcl[i].name;
    size_t k = strlen(pcfind);
    if (!k || !strcmp(n, ".."))
        return 1;
    for (; *n; n++)
        if (!strncasecmp(n, pcfind, k))
            return 1;
    return 0;
}

/* the list in pcsort's order again (a header click): the selection stays, the anchor goes */
static void pc_sort(void)
{
    int f = npc && !strcmp(pcl[0].name, "..");
    for (int i = 0; i < npc; i++)
        pcl[i].mk = pcmark[i];
    qsort(pcl + f, (size_t)(npc - f), sizeof *pcl, pc_cmp);
    for (int i = 0; i < npc; i++)
        pcmark[i] = pcl[i].mk;
    pcsel = -1;
}

static void pc_scan(const char *dir)
{
    char real[PATH_MAX];
    DIR *d;
    struct dirent *e;
    int cap = 64;
    if (!realpath(dir, real) || !(d = opendir(real))) {
        snprintf(W.status, sizeof W.status, "%s: cannot open", dir);
        W.status_err = 1;
        return;
    }
    free(pcl);
    pcl = malloc((size_t)cap * sizeof *pcl);
    npc = 0;
    if (strcmp(pcdir, real))            /* another folder: the filter goes */
        pcfind[0] = 0;
    snprintf(pcdir, sizeof pcdir, "%s", real);
    snprintf(pcedit, sizeof pcedit, "%s", real);
    while ((e = readdir(d))) {
        char p[PATH_MAX + 300];
        struct stat st;
        if (e->d_name[0] == '.' && (!pchidden || !e->d_name[1] || (e->d_name[1] == '.' && !e->d_name[2])))
            continue;
        if (npc == cap)
            pcl = realloc(pcl, (size_t)(cap *= 2) * sizeof *pcl);
        snprintf(p, sizeof p, "%s/%s", real, e->d_name);
        if (stat(p, &st))
            continue;
        snprintf(pcl[npc].name, sizeof pcl[npc].name, "%s", e->d_name);
        pcl[npc].dir = S_ISDIR(st.st_mode);
        pcl[npc].prolog = 0;
        pcl[npc].size = S_ISREG(st.st_mode) ? pc_nibs(p, (long)st.st_size, &pcl[npc].prolog) : 0;
        pcl[npc].mtime = st.st_mtime;
        npc++;
    }
    closedir(d);
    qsort(pcl, (size_t)npc, sizeof *pcl, pc_cmp);
    free(pcmark);
    pcmark = calloc((size_t)npc + 2, 1);
    narrow.m = NULL;
    pcsel = -1;
    trash_arm = 0;
    if (strcmp(real, "/")) {            /* ".." first: double-click goes up */
        if (npc == cap)
            pcl = realloc(pcl, (size_t)(cap + 1) * sizeof *pcl);
        memmove(pcl + 1, pcl, (size_t)npc * sizeof *pcl);
        memset(&pcl[0], 0, sizeof pcl[0]);
        snprintf(pcl[0].name, sizeof pcl[0].name, "..");
        pcl[0].dir = 1;
        npc++;
    }
}

/* where the PC pane went: Back (the folders before), the last 5 folders (prefs pcrecent=) */
#define PCBACK 32
#define PCRECENT 5
static char pcback[PCBACK][PATH_MAX], pcrecent[PCRECENT][PATH_MAX];
static int npcback, npcrecent;

static void pc_recent(const char *dir)  /* dir to the top of the recent folders */
{
    int i;
    for (i = 0; i < npcrecent && strcmp(pcrecent[i], dir); i++)
        ;
    if (i == npcrecent && npcrecent < PCRECENT)
        npcrecent++;
    if (i == PCRECENT)
        i--;
    memmove(pcrecent[1], pcrecent[0], (size_t)i * sizeof pcrecent[0]);
    snprintf(pcrecent[0], sizeof pcrecent[0], "%s", dir);
}

/* the PC pane to folder dir (Back remembers the one before) */
static void pc_go(const char *dir)
{
    char old[PATH_MAX];
    snprintf(old, sizeof old, "%s", pcdir);
    pc_scan(dir);
    if (!strcmp(old, pcdir))
        return;
    if (npcback == PCBACK)
        memmove(pcback[0], pcback[1], (size_t)--npcback * sizeof pcback[0]);
    snprintf(pcback[npcback++], sizeof pcback[0], "%s", old);
    pc_recent(pcdir);
}

static void pc_back(void)
{
    while (npcback > 0) {               /* (a folder gone since: the one before it) */
        char old[PATH_MAX];
        snprintf(old, sizeof old, "%s", pcdir);
        pc_scan(pcback[--npcback]);
        if (strcmp(old, pcdir)) {
            pc_recent(pcdir);
            return;
        }
    }
}

/* ---- state of the UI ---- */
static char devs[24][NL_DEVLEN];
static int ndev;
static char devedit[512];
static int dev_custom;                  /* "custom" in Devices: the device field editable */
static int rate = 9600;
static int show_hidden;
static int show_help;       /* 1 = help window (at help_sec), 2 = about */
static int help_sec;        /* the help section shown (help.h HS_) */
static void help_open(int sec);
static int help_context(void);
static int pcsel = -1, stksel = -1, dirsel = -1;    /* the anchor: last clicked */
static unsigned char *pcmark;                       /* selected PC entries (npc) */
static unsigned char stkmark[WSTK_MAX];             /* selected stack levels */
static struct { int open, chars, len; char line[1024], sent[1024]; } stw;   /* the stack window (stw_*) */
/* the stack window's own buttons (prefs ubtn=LABEL<tab>COMMAND): the command runs as if typed */
#define UBMAX 16
static struct { char lab[24], cmd[200]; } ubtn[UBMAX];
static int nubtn;
static struct { int idx, llen, clen, first; char lab[24], cmd[200]; } ube = { -1, 0, 0, 0, "", "" };  /* editing button
                                           idx (nubtn: a new one), -1 none */
static int stkstart;                                /* Settings: open the stack window at start (prefs stkstart=) */
#define DIRMAX 4096
static unsigned char dirmark[DIRMAX];               /* selected variables (rows of W.dir) */
static int hpfocus;                                 /* DR_STACK, DR_DIR or DR_PORT: what Download takes */
static int pvfocus;                                 /* DR_STACK, DR_DIR, DR_PORT: what Preview shows */
static int dir_scroll_to = -1;                      /* arrow keys: scroll this row of W.dir into view */
static void pv_open(void);                          /* the preview window (Space) */
static void ro_open(const char *path);              /* the reorder window */
static const char *path_fit(const char *path, float w, const struct nk_user_font *f);
static void dbg_start(const unsigned char *id, int idlen, int lib, int cmd, int port);   /* the debugger window */
static void lc_open(int port, int lib);             /* a library's commands (Debug a command) */
static void dbg_show(void);
static void dbg_req(int sub);
static void dbg_goto(unsigned long a, int rpl);
static int combo_arrow(struct nk_vec2 size);      /* a square drop-down, its arrow centered */
static int pc_dirty;                                /* a download is queued: rescan when idle */
static int trash_arm;                               /* Move to Trash asks once more */
static int purge_arm;                               /* Purge asks once more */
static int arm_menu;                                /* a menu with an armed item was open this frame */

/* a context menu item; en 0: grayed (not connected, HP busy, ...), never fires */
static int mitem(const char *label, int en)
{
    if (!en)
        theme_disable(ctx, 1);
    int c = nk_contextual_item_label(ctx, label, NK_TEXT_LEFT) && en;
    if (!en)
        theme_disable(ctx, 0);
    return c;
}

/* a menu item that arms first (menu stays open, label shows "sure?") and acts on the 2nd click */
static int arm_item(const char *label, int *arm, int en)
{
    nk_bool sel = 0;
    arm_menu = 1;
    if (!en) {
        theme_disable(ctx, 1);
        nk_selectable_label(ctx, label, NK_TEXT_LEFT, &sel);
        theme_disable(ctx, 0);
        return 0;
    }
    if (!*arm) {
        if (nk_selectable_label(ctx, label, NK_TEXT_LEFT, &sel))
            *arm = 1;
        return 0;
    }
    if (nk_contextual_item_label(ctx, label, NK_TEXT_LEFT)) {
        *arm = 0;
        return 1;
    }
    return 0;
}

/* every text field: as nk_edit_string_zero_terminated, and a double click selects all (the
 * select-all key is fed for this one widget; Nuklear handles keys after the click) */
static nk_flags edit_field(nk_flags flags, char *buf, int max, nk_plugin_filter filter)
{
    struct nk_input *in = &ctx->input;
    struct nk_rect b = nk_widget_bounds(ctx);
    struct nk_mouse_button *d = &in->mouse.buttons[NK_BUTTON_DOUBLE];
    struct nk_key *k = &in->keyboard.keys[NK_KEY_TEXT_SELECT_ALL], save = *k;
    int dbl = d->down && d->clicked && NK_INBOX(d->clicked_pos.x, d->clicked_pos.y, b.x, b.y, b.w, b.h);
    if (dbl) {
        k->down = nk_true;
        k->clicked = 1;
    }
    nk_flags r = nk_edit_string_zero_terminated(ctx, flags, buf, max, filter);
    if (dbl)
        *k = save;
    return r;
}

/* Finder-style selection: click = only this, Cmd/Ctrl-click = toggle, Shift-click = range */
static void sel_click(unsigned char *m, int n, int idx, int *anchor)
{
    SDL_Keymod k = SDL_GetModState();
    if (k & (SDL_KMOD_GUI | SDL_KMOD_CTRL))
        m[idx] ^= 1;
    else if ((k & SDL_KMOD_SHIFT) && *anchor >= 0 && *anchor < n) {
        int a = *anchor < idx ? *anchor : idx, b = *anchor < idx ? idx : *anchor;
        memset(m, 0, (size_t)n);
        for (int i = a; i <= b; i++)
            m[i] = 1;
        return;                         /* the anchor stays */
    } else {
        int k = 0;
        for (int i = 0; i < n; i++)
            k += m[i];
        if (m[idx] && k > 1) {          /* press on a selected one: keep all (for a drag) */
            *anchor = idx;
            narrow.m = m, narrow.n = n, narrow.idx = idx, narrow.win = (int)(gcur - gw);
            return;
        }
        memset(m, 0, (size_t)n);
        m[idx] = 1;
    }
    *anchor = idx;
}

static struct nk_rect menu_now, menu_last;  /* the open right-click menu (this / last frame) */

/* a press at (x, y) on the menu open in the last frame: not for the rows under it */
static int on_menu(float x, float y)
{
    return menu_last.w > 0 && NK_INBOX(x, y, menu_last.x, menu_last.y, menu_last.w, menu_last.h);
}

/* nk_contextual_begin, the menu moved up/left so it fits in the window (else it is cut off). It
   opens at the mouse, but only while the mouse and the right click are on the trigger: all three
   move by the same amount (a row near the bottom never opened its menu) */
/* Nuklear's menus are DYNAMIC popups: no background behind the rows, the gaps between them
   showed what lies under the menu. Called right after a menu (or right-click menu) opens */
static void mfill(void)
{
    nk_fill_rect(nk_window_get_canvas(ctx), ctx->current->bounds, 0, ctx->style.window.background);
}

static nk_bool ctx_menu(struct nk_vec2 size, struct nk_rect trigger)
{
    struct nk_vec2 m = ctx->input.mouse.pos, d = { 0, 0 };
    struct nk_vec2 *cp = &ctx->input.mouse.buttons[NK_BUTTON_RIGHT].clicked_pos, c = *cp;
    struct nk_rect wb = ctx->current->bounds;
    nk_bool r;
    /* only the visible part: a row scrolled out of its list lies over the pane next to it (a right
       click on the stack opened a port row's menu) */
    struct nk_rect cl = ctx->current->layout->clip;
    float x0 = trigger.x > cl.x ? trigger.x : cl.x, y0 = trigger.y > cl.y ? trigger.y : cl.y;
    float x1 = trigger.x + trigger.w < cl.x + cl.w ? trigger.x + trigger.w : cl.x + cl.w;
    float y1 = trigger.y + trigger.h < cl.y + cl.h ? trigger.y + trigger.h : cl.y + cl.h;
    if (x1 <= x0 || y1 <= y0)
        return 0;
    trigger = nk_rect(x0, y0, x1 - x0, y1 - y0);
    if (m.x + size.x > wb.x + wb.w)
        d.x = wb.x + wb.w - size.x - m.x;
    if (m.y + size.y > wb.y + wb.h)
        d.y = wb.y + wb.h - size.y - m.y;
    ctx->input.mouse.pos.x += d.x, ctx->input.mouse.pos.y += d.y;
    cp->x += d.x, cp->y += d.y;
    trigger.x += d.x, trigger.y += d.y;
    r = nk_contextual_begin(ctx, 0, size, trigger);
    if (r)
        mfill();
    ctx->input.mouse.pos = m;
    *cp = c;
    if (r)
        menu_now = ctx->current->bounds;
    return r;
}

/* the name dialog (ask_name, name_window) */
enum { NA_SAVE = 1, NA_STORE, NA_RENAME, NA_CRDIR };
static struct {
    int open, kind, focus;
    long level;
    char buf[256];
    long next[WSTK_MAX];        /* NA_STORE of several levels: the ones still to ask, in order */
    int nnext, total;
    unsigned char oid[128];     /* NA_RENAME: the variable's name (HP characters) */
    int oidl;
} nameask;
/* the Properties window: what the selection holds and how long its transfer takes */
static struct {
    int open;
    char what[160], note[160];
    long nib;                   /* the objects' size */
    long wire;                  /* upload: nibbles on the wire (F3 where it is smaller); -1: download */
    int items;
    unsigned long sig;          /* the selection it was made for (0: make it again) */
} props;
/* the Backup dialog (backup_window) */
static struct {
    int open, focus, home;
    uint64_t mask;              /* ticked ports: bit k = port k (k < 64) */
    char buf[256];
    int store, full;            /* store: into the backup folder (incremental, OP_IBACKUP), else one .zip;
                                   full: read everything again */
    char name[64];              /* the calculator (store) */
    char names[16][64], dates[16][20];  /* the calculators in the backup folder, their latest backup */
    int nnames;
    int guessing, gseq, edited; /* store: asked which calculator the HP looks like (W.bkg_seq once
                                   answered); edited: the name typed or picked meanwhile (kept) */
    char guess[64];             /* the answer ("" none) and how much of the HP matches */
    int gpct;
} bk;

/* the Restore dialog (restore_window) */
static struct {
    int open, ask, all, auto_go;        /* ask: item asked about (vars, then ports at nv+j), -1 none;
                                           all 1 overwrite, 2 skip; auto_go (test): 1 overwrite, 2 skip */
    int home, hidden;                   /* home: 0 leave, 1 variable by variable, 2 ROM RESTORE */
    char path[1024], name[256];
    rsset_t s;
    unsigned char *act, *clash, *ptick;
    unsigned char *vtick;               /* per HOME entry: restore it (rs.home 1) */
    int flags;                          /* the flags back (STOF), if the backup has them */
    int quiet;                          /* from the Backups window: no dialog, runs once the listing is in */
} rs;

/* queued downloads (dl_add, dl_pump, dl_window) */
#define DLQ 64
static struct {
    wreq_t r[DLQ];
    int n, pos, all;            /* pos: the next to decide; all 1 overwrite, 2 skip */
    int asking;
} dlq;
static int dl_auto;             /* test (dlauto:over|skip): answer the asks with 1 Overwrite all / 2 Skip all */

static const char *fbase(const char *p)
{
    const char *b = strrchr(p, '/');
    return b ? b + 1 : p;
}

/* the Move/Copy/Upload to ... picker's state (code further down) */
#define PICKMAX 64
typedef struct {
    char path[1024];                    /* XS_PC */
    unsigned char id[128];
    int idlen, isdir, libnum;
    long size;
    char name[200];
} pitem_t;

static struct {
    int open, move, src, srcport, sel;  /* sel: -1 none, -2 HOME, >= 0 tree index, -100-k port k */
    int n, ask, all;                    /* ask: index of the item asked about; all: 1 overwrite, 2 skip */
    pitem_t it[PICKMAX];
    unsigned char over[PICKMAX];        /* 0 go, 1/2 overwrite (PURGE/PGDIR), 3 skip */
} pick;

/* right click on a row: select it alone unless it is selected already */
static int row_rclick(struct nk_rect gb, unsigned char *m, int n, int idx, int *anchor)
{
    struct nk_rect b = nk_widget_bounds(ctx);
    b.w = gb.w;
    if (pick.open || nameask.open || bk.open || rs.open || dlq.asking || !nk_input_is_mouse_hovering_rect(&ctx->input, gb) ||
        !nk_input_mouse_clicked(&ctx->input, NK_BUTTON_RIGHT, b) ||
        on_menu(ctx->input.mouse.buttons[NK_BUTTON_RIGHT].clicked_pos.x,
                ctx->input.mouse.buttons[NK_BUTTON_RIGHT].clicked_pos.y))
        return 0;
    if (!m[idx]) {
        memset(m, 0, (size_t)n);
        m[idx] = 1;
        *anchor = idx;
    }
    return 1;
}
static int quit_app;

/* the serial devices, without macOS's ones that are no cable (Bluetooth, debug consoles) */
static void scan_devs(void)
{
    char all[24][NL_DEVLEN];
    int n = nl_port_list(all, 24);
    ndev = 0;
    for (int i = 0; i < n; i++)
        if (!strstr(all[i], "Bluetooth") && !strstr(all[i], "debug-console") && !strstr(all[i], "wlan-debug"))
            memcpy(devs[ndev++], all[i], NL_DEVLEN);
}

static int usb_dev(const char *d)
{
    return strstr(d, "usbserial") || strstr(d, "usbmodem") || strstr(d, "SLAB") || strstr(d, "ttyUSB") ||
           strstr(d, "ttyACM");
}

/* exactly one USB serial adapter: the device (the saved one is missing or none was chosen) */
static void dev_autopick(void)
{
    const char *one = NULL;
    int n = 0;
    for (int i = 0; i < ndev; i++)
        if (usb_dev(devs[i]))
            one = devs[i], n++;
    if (n == 1)
        snprintf(devedit, sizeof devedit, "%s", one);
}

/* settings: device, rate, PC folder, in SDL's pref folder (~/Library/Application Support/niblink) */
static char *pref_file(void)
{
    static char p[PATH_MAX];
    char *d = SDL_GetPrefPath(NULL, "niblink");
    if (!d)
        return NULL;
    snprintf(p, sizeof p, "%sniblink.ini", d);
    SDL_free(d);
    return p;
}

/* entry names for the debugger: the shipped entries.txt (the app's Resources, else next to the
 * build directory), then the user's own (pref folder entries.txt, Settings' entries file, then
 * --entries FILE): later files first at an address (nl_sym.c, formats there) */
nl_syms_t syms;
static int nsyms_user;
static const char *ent_extra;           /* --entries FILE */
static int syms_pending;                /* Settings changed the entries file: reload once the worker is idle */
static int syms_model = 'G';            /* the model whose names are loaded (the connected HP's) */

static void syms_load(const char *extra)
{
    ent_extra = extra;
    char p[PATH_MAX];
    W.syms = &syms;
    syms.model = syms_model;
    const char *b = SDL_GetBasePath(), *d;
    if (b) {
        snprintf(p, sizeof p, "%sentries.txt", b);
        if (nl_syms_load(&syms, p) < 0) {
            snprintf(p, sizeof p, "%s../entries.txt", b);
            nl_syms_load(&syms, p);
        }
    }
    char *f = pref_file();
    if (f && (d = strrchr(f, '/'))) {
        snprintf(p, sizeof p, "%.*s/entries.txt", (int)(d - f), f);
        int k = nl_syms_load(&syms, p);
        nsyms_user += k > 0 ? k : 0;
    }
    if (entfile[0]) {
        int k = nl_syms_load(&syms, entfile);
        nsyms_user += k > 0 ? k : 0;
    }
    if (extra) {
        int k = nl_syms_load(&syms, extra);
        if (k < 0)
            fprintf(stderr, "--entries %s: can't open\n", extra);
        nsyms_user += k > 0 ? k : 0;
    }
}

/* the names again (the worker reads them only while it runs a request: reloaded when it is idle) */
static void syms_reload(void)
{
    if (w_busy()) {
        syms_pending = 1;
        return;
    }
    syms_pending = 0;
    nl_syms_free(&syms);
    nsyms_user = 0;
    syms_load(ent_extra);
}

static int kport_pref = -1;             /* the port NIBLINK was last installed into (prefs) */
static int kport_lite;                  /* a GX: install the light NIBLINK (no compression; prefs) */
/* Settings (set_window): the backup folder, ask for a backup at connect; the calculator backed up last.
   Default folder: ~/Documents/NibLink_backups (Windows: %USERPROFILE%; the port should take
   FOLDERID_Documents, Documents may be redirected) */
static char bkdir[PATH_MAX];
static int bkask;
static char bkname[64];                /* (old prefs: the one name for every connection) */
/* the calculator backed up last over each connection (the real HP's serial port, Emu48's virtual
   cable): Back up again and the dialog start from it (prefs bkcalc=DEV<tab>NAME, newest first) */
#define BKCONN_MAX 8
static struct { char dev[512], name[64]; } bkconn[BKCONN_MAX];
static int nbkconn;
static int theme_mode;                  /* TH_AUTO / TH_LIGHT / TH_DARK (prefs theme=) */
static int bkkeep;                      /* keep the newest bkkeep backups per calculator (0 = all; prefs bkkeep=) */
static int bkw_auto;                    /* test op bkwarn:anyway|other|cancel */
static int bksel_store = 1, bksel_home = 1;     /* the Backup dialog's last choice (prefs bksel=) */
static unsigned long long bksel_mask = ~0ULL;

static void bkdir_default(void)
{
    const char *h = getenv("HOME");
#ifdef _WIN32
    if (!h)
        h = getenv("USERPROFILE");
#endif
    struct stat st;                     /* no Documents folder (some Linux setups): the home folder */
    snprintf(bkdir, sizeof bkdir, "%s/Documents", h ? h : ".");
    int docs = !stat(bkdir, &st) && S_ISDIR(st.st_mode);
    snprintf(bkdir, sizeof bkdir, "%s%s/NibLink_backups", h ? h : ".", docs ? "/Documents" : "");
}

static void prefs_load(void)
{
    char *f = pref_file(), l[PATH_MAX + 16];
    FILE *fp = f ? fopen(f, "r") : NULL;
    if (!fp)
        return;
    while (fgets(l, sizeof l, fp)) {
        l[strcspn(l, "\n")] = 0;
        if (!strncmp(l, "dev=", 4))
            snprintf(devedit, sizeof devedit, "%s", l + 4);
        else if (!strncmp(l, "rate=", 5))
            rate = atoi(l + 5) == 15360 ? 15360 : 9600;
        else if (!strncmp(l, "pcdir=", 6))
            snprintf(pcdir, sizeof pcdir, "%s", l + 6);
        else if (!strncmp(l, "kport=", 6))
            kport_pref = atoi(l + 6);
        else if (!strncmp(l, "klite=", 6))
            kport_lite = atoi(l + 6) != 0;
        else if (!strncmp(l, "bkdir=", 6) && l[6])
            snprintf(bkdir, sizeof bkdir, "%s", l + 6);
        else if (!strncmp(l, "bkask=", 6))
            bkask = atoi(l + 6) != 0;
        else if (!strncmp(l, "bkname=", 7))
            snprintf(bkname, sizeof bkname, "%s", l + 7);
        else if (!strncmp(l, "bkcalc=", 7) && strchr(l + 7, '\t') && nbkconn < BKCONN_MAX) {
            char *tb = strchr(l + 7, '\t');
            snprintf(bkconn[nbkconn].dev, sizeof bkconn[0].dev, "%.*s", (int)(tb - (l + 7)), l + 7);
            snprintf(bkconn[nbkconn++].name, sizeof bkconn[0].name, "%s", tb + 1);
        }
        else if (!strncmp(l, "bkkeep=", 7))
            bkkeep = atoi(l + 7) > 0 ? atoi(l + 7) : 0;
        else if (!strncmp(l, "pchidden=", 9))
            pchidden = atoi(l + 9) != 0;
        else if (!strncmp(l, "upstr=", 6))
            upstr = atoi(l + 6) != 0;
        else if (!strncmp(l, "dlnoext=", 8))
            dlnoext = atoi(l + 8) != 0;
        else if (!strncmp(l, "srvquit=", 8))
            srvquit = atoi(l + 8) != 0;
        else if (!strncmp(l, "dbgviews=", 9))
            snprintf(dbgviews[0], sizeof dbgviews[0], "%s", l + 9);
        else if (!strncmp(l, "dbgviewsr=", 10))
            snprintf(dbgviews[1], sizeof dbgviews[1], "%s", l + 10);
        else if (!strncmp(l, "dbgviewsa=", 10))
            snprintf(dbgviews[2], sizeof dbgviews[2], "%s", l + 10);
        else if (!strncmp(l, "memlines=", 9)) {
            int k = atoi(l + 9);
            memlines = k == 8 || k == 16 || k == 32 ? k : 4;
        } else if (!strncmp(l, "entfile=", 8))
            snprintf(entfile, sizeof entfile, "%s", l + 8);
        else if (!strncmp(l, "stkstart=", 9))
            stw.open = stkstart = atoi(l + 9) != 0;
        else if (!strncmp(l, "theme=", 6))
            theme_mode = atoi(l + 6) == TH_LIGHT ? TH_LIGHT : atoi(l + 6) == TH_DARK ? TH_DARK : TH_AUTO;
        else if (!strncmp(l, "bksel=", 6))
            sscanf(l + 6, "%d,%d,%llx", &bksel_store, &bksel_home, &bksel_mask);
        else if (!strncmp(l, "pcsort=", 7)) {
            sscanf(l + 7, "%d,%d", &pcsort, &pcsort_desc);
            pcsort = pcsort >= PCS_NAME && pcsort <= PCS_DATE ? pcsort : PCS_NAME;
            pcsort_desc = pcsort_desc != 0;
        } else if (!strncmp(l, "pcrecent=", 9) && l[9] && npcrecent < PCRECENT)
            snprintf(pcrecent[npcrecent++], sizeof pcrecent[0], "%s", l + 9);
        else if (!strncmp(l, "ubtn=", 5) && nubtn < UBMAX) {
            char *tab = strchr(l + 5, '\t');
            if (tab && tab > l + 5 && tab[1]) {
                *tab = 0;
                snprintf(ubtn[nubtn].lab, sizeof ubtn[0].lab, "%s", l + 5);
                snprintf(ubtn[nubtn].cmd, sizeof ubtn[0].cmd, "%s", tab + 1);
                nubtn++;
            }
        }
    }
    fclose(fp);
}

static void prefs_save(void)
{
    char *f = pref_file();
    FILE *fp = f ? fopen(f, "w") : NULL;
    if (!fp)
        return;
    SDL_LockMutex(W.mu);                /* (the virtual cable's device is new each time) */
    int virt = W.vname[0] && !strcmp(devedit, W.vname);
    SDL_UnlockMutex(W.mu);
    fprintf(fp, "dev=%s\nrate=%d\npcdir=%s\nkport=%d\nbkdir=%s\nbkask=%d\nbkname=%s\nbkkeep=%d\nbksel=%d,%d,%llx\ntheme=%d\n",
            virt ? NL_VPORT : devedit, rate, pcdir, kport_pref, bkdir, bkask, bkname, bkkeep, bksel_store, bksel_home, bksel_mask,
            theme_mode);
    for (int i = 0; i < nbkconn; i++)
        fprintf(fp, "bkcalc=%s\t%s\n", bkconn[i].dev, bkconn[i].name);
    fprintf(fp, "pcsort=%d,%d\nstkstart=%d\nklite=%d\n", pcsort, pcsort_desc, stkstart, kport_lite);
    fprintf(fp, "pchidden=%d\nupstr=%d\ndlnoext=%d\nsrvquit=%d\nmemlines=%d\nentfile=%s\ndbgviews=%s\ndbgviewsr=%s\ndbgviewsa=%s\n",
            pchidden, upstr, dlnoext, srvquit, memlines, entfile, dbgviews[0], dbgviews[1], dbgviews[2]);
    for (int i = 0; i < npcrecent; i++)
        fprintf(fp, "pcrecent=%s\n", pcrecent[i]);
    for (int i = 0; i < nubtn; i++)
        fprintf(fp, "ubtn=%s\t%s\n", ubtn[i].lab, ubtn[i].cmd);
    fclose(fp);
}

static int dirflags(void)
{
    return show_hidden ? HPDIR_HIDDEN : 0;      /* the current directory, flat */
}

static void submit(wreq_t *r)
{
    if (w_submit(r)) {
        free(r->bp);
        free(r->ro);
        snprintf(W.status, sizeof W.status, "request queue full");
        W.status_err = 1;
    }
}

static void req_k(int op, int kermit)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = op;
    r.kermit = kermit;
    r.baud = rate;
    r.flags = dirflags();
    if (devedit[0] == '~' && (devedit[1] == '/' || !devedit[1]) && getenv("HOME"))
        snprintf(r.dev, sizeof r.dev, "%s%s", getenv("HOME"), devedit + 1);   /* no shell here */
    else
        snprintf(r.dev, sizeof r.dev, "%s", devedit);
    submit(&r);
}
static void req(int op)
{
    req_k(op, 0);
}

/* the virtual serial cable chosen (the list, or the saved device at the start): opened (once, kept
   until the program ends), its device in the field; Connect connects */
static void vport_select(void)
{
    char m[NL_MSGLEN];
    SDL_LockMutex(W.mu);
    if (nl_vport_make(m)) {
        snprintf(W.status, sizeof W.status, "%s", m);
        W.status_err = 1;
        snprintf(devedit, sizeof devedit, "%s", NL_VPORT);
    } else {
        snprintf(W.vname, sizeof W.vname, "%s", nl_vport_name());
        snprintf(devedit, sizeof devedit, "%s", W.vname);
        snprintf(W.status, sizeof W.status, "virtual serial cable %s: set it as Emu48's wire and start NLSRV, "
                 "then Connect", W.vname);
        W.status_err = 0;
    }
    SDL_UnlockMutex(W.mu);
}

static char askstr[PATH_MAX + 300];     /* a file without HP header: upload as string? */

static void upload_as(const char *path, int as_string)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_UPLOAD;
    r.flags = as_string;
    snprintf(r.path, sizeof r.path, "%s", path);
    submit(&r);
}

static void upload(const char *path)
{
    char h[8] = { 0 };
    FILE *f = fopen(path, "rb");
    if (f) {
        size_t k = fread(h, 1, sizeof h, f);
        fclose(f);
        if (!upstr && !nl_hphead(h, (size_t)k) && (k < 5 || memcmp(h, "%%HP:", 5))) {   /* no header: ask first */
            snprintf(askstr, sizeof askstr, "%s", path);
            return;
        }
    }
    upload_as(path, 0);
}

/* ---- small RPL programs, run on the HP with p + E (user commands: they check the stack) ---- */
enum { A_DOCOL = 0x02D9D, A_SEMI = 0x0312B, A_TICK = 0x06E97, A_IDNT = 0x02E48,
       A_xDROP = 0x1FBD8, A_xOVER = 0x1FC29, A_xROT = 0x1FC0E, A_xSWAP = 0x1FBBD, A_xCLEAR = 0x1FCEB, A_xEVAL = 0x1A3BE,
       A_xROLL = 0x1FCB5, A_xDUP = 0x1FB87, A_xSTO = 0x20CCD, A_xPICK = 0x1FC9A, A_xCRDIR = 0x1A105,
       A_DUP = 0x03188, A_AT = 0x0797B, A_case2drop = 0x6191F, A_IDCONFERR = 0x11066 };

static void put5(wreq_t *r, unsigned long a)  /* a GX ROM word: the connected model's (nl_rom) */
{
    r->nprog += nl_rom_nibs(&W.hp, (long)a, r->prog + r->nprog);
}

static void run_prog(wreq_t *r, const char *label, int relist)
{
    put5(r, A_SEMI);
    r->op = OP_RUN;
    r->relist = relist;
    r->flags = dirflags();
    snprintf(r->label, sizeof r->label, "%s", label);
    submit(r);
}

static void stack_op(unsigned long cmd, const char *label)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    put5(&r, A_DOCOL);
    put5(&r, cmd);
    r.local = cmd == A_xSWAP ? LOCAL_SWAP : cmd == A_xCLEAR ? LOCAL_CLEAR : 0;
    r.user = 1;
    run_prog(&r, label, cmd == A_xEVAL ? 2 : 0);   /* EVAL may change the directory */
}

/* Hack's TIM on level 1 (OP_TIM): GX on the real HP only (Emu48's timers follow the host) */
static void tim_level1(void)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_TIM;
    r.flags = dirflags();
    submit(&r);
}

/* drop all selected levels in one program: the highest first, so the lower ones keep their
 * numbers (level ROLL DROP each) */
static void drop_marked(long depth)
{
    wreq_t r;
    char l[64];
    int k = 0;
    memset(&r, 0, sizeof r);
    put5(&r, A_DOCOL);
    int any = 0;
    for (long lv = 1; lv <= depth && lv <= WSTK_MAX; lv++)
        any |= stkmark[lv - 1];
    for (long lv = (depth < WSTK_MAX ? depth : WSTK_MAX); lv >= 1; lv--) {
        if (any ? !stkmark[lv - 1] : lv != 1)  /* nothing selected: level 1 */
            continue;
        if (lv > 1) {
            uint8_t re[21];
            nl_real_nibs(lv, re);
            memcpy(r.prog + r.nprog, re, 21);
            r.nprog += 21;
            put5(&r, A_xROLL);
        }
        put5(&r, A_xDROP);
        k++;
        r.mask |= 1u << (lv - 1);
    }
    if (!k)
        return;
    memset(stkmark, 0, sizeof stkmark);
    r.local = LOCAL_DROP;
    snprintf(l, sizeof l, k == 1 ? "dropped %d level" : "dropped %d levels", k);
    run_prog(&r, l, 0);
}

static void download(long level, const char *name);

/* the name dialog: "Save level N as" (a PC file) or "Store level N in" (a variable) */

static void ask_name(int kind, long level)
{
    nameask.nnext = 0;
    nameask.total = 1;
    nameask.open = 1;
    nameask.kind = kind;
    nameask.level = level;
    nameask.focus = 1;
    if (kind == NA_SAVE)
        snprintf(nameask.buf, sizeof nameask.buf, "level%ld%s", level, dlnoext ? "" : ".hp");
    else
        nameask.buf[0] = 0;
}

static int nmarked(const unsigned char *m, int n)
{
    int k = 0;
    for (int i = 0; i < n; i++)
        k += m[i] != 0;
    return k;
}

static void ask_crdir(void)
{
    ask_name(NA_CRDIR, 0);
}

static void ask_rename(const hpent_t *e)
{
    ask_name(NA_RENAME, 0);
    nameask.oidl = e->idlen < 128 ? e->idlen : 127;
    memcpy(nameask.oid, e->id, (size_t)nameask.oidl);
    snprintf(nameask.buf, sizeof nameask.buf, "%s", e->name);
}

/* Store: the selected levels, a name asked for each (level 1 first); nothing selected: level 1 */
static void store_marked(long depth)
{
    long lv[WSTK_MAX];
    int k = 0;
    for (long l = 1; l <= depth && l <= WSTK_MAX; l++)
        if (stkmark[l - 1])
            lv[k++] = l;
    ask_name(NA_STORE, k ? lv[0] : 1);
    for (int i = 1; i < k; i++)
        nameask.next[nameask.nnext++] = lv[i];
    nameask.total = k ? k : 1;
}

/* the next level of a multi-level Store, if any (after OK) */
static void ask_next(void)
{
    if (nameask.kind != NA_STORE || !nameask.nnext)
        return;
    nameask.level = nameask.next[0];
    memmove(nameask.next, nameask.next + 1, sizeof *nameask.next * (size_t)--nameask.nnext);
    nameask.buf[0] = 0;
    nameask.focus = 1;
    nameask.open = 1;
}

/* download the selected levels: one = asks the file name, several = levelN.hp each */
static void download_marked(long depth)
{
    int k = 0;
    long one = 0;
    char nm[32];
    for (long i = 0; i < depth && i < WSTK_MAX; i++)
        if (stkmark[i])
            k++, one = i + 1;
    if (k == 0 && depth >= 1)           /* nothing selected: level 1 (as Drop and Store) */
        k = 1, one = 1;
    if (k == 1) {
        ask_name(NA_SAVE, one);
        return;
    }
    for (long i = 0; i < depth && i < WSTK_MAX; i++) {
        if (!stkmark[i])
            continue;
        snprintf(nm, sizeof nm, "level%ld%s", i + 1, dlnoext ? "" : ".hp");
        download(i + 1, nm);
    }
}

/* a global name: a letter, then letters and digits (the HP's rules are wider; this is safe) */
static int good_name(const char *n)
{
    size_t k = strlen(n);
    if (k == 0 || k > 30 || !((n[0] | 32) >= 'a' && (n[0] | 32) <= 'z'))
        return 0;
    for (size_t i = 0; i < k; i++)
        if (!(((n[i] | 32) >= 'a' && (n[i] | 32) <= 'z') || (n[i] >= '0' && n[i] <= '9')))
            return 0;
    return 1;
}

static void store_level(long level, const char *name)
{
    wreq_t r;
    char l[96];
    size_t k = strlen(name);
    if (!good_name(name)) {
        SDL_LockMutex(W.mu);
        snprintf(W.status, sizeof W.status, "name: a letter, then letters/digits (max 30)");
        W.status_err = 1;
        SDL_UnlockMutex(W.mu);
        return;
    }
    memset(&r, 0, sizeof r);
    put5(&r, A_DOCOL);
    if (level > 1) {                    /* level PICK: a copy of that level on level 1 */
        uint8_t re[21];
        nl_real_nibs(level, re);
        memcpy(r.prog + r.nprog, re, 21);
        r.nprog += 21;
        put5(&r, A_xPICK);
    }
    put5(&r, A_TICK);                   /* ' name xSTO: level 1 into the variable */
    put5(&r, A_IDNT);
    r.prog[r.nprog++] = (uint8_t)(k & 15);
    r.prog[r.nprog++] = (uint8_t)(k >> 4);
    for (size_t i = 0; i < k; i++) {
        r.prog[r.nprog++] = (uint8_t)(name[i] & 15);
        r.prog[r.nprog++] = (uint8_t)((unsigned char)name[i] >> 4);
    }
    put5(&r, A_xSTO);
    snprintf(l, sizeof l, "level %ld stored in %s", level, name);
    run_prog(&r, l, 1);
}

static void store1(const char *name)
{
    store_level(1, name);
}

/* a name for Rename / New directory: HP characters, 1..127, not a number, no delimiter or
   operator (the HP would compile it as something else); *n = its length (malloc'ed, caller frees) */
static unsigned char *good_id(const char *name, long *n)
{
    unsigned char *id = utf8_to_hp(name, n);
    if (!id)
        return NULL;
    int ok = *n > 0 && *n < 128 && !(id[0] >= '0' && id[0] <= '9') && id[0] != '.';
    for (long i = 0; ok && i < *n; i++)
        if (id[i] <= ' ' || strchr("\"'#[]{}(),;:_@+-*/^=<>!&", id[i]) || id[i] == 171 || id[i] == 187)
            ok = 0;
    if (!ok) {
        free(id);
        SDL_LockMutex(W.mu);
        snprintf(W.status, sizeof W.status, "name: not a number, no spaces, delimiters or operators (max 127)");
        W.status_err = 1;
        SDL_UnlockMutex(W.mu);
        return NULL;
    }
    return id;
}

static void put_id(wreq_t *r, const unsigned char *id, long n)
{
    put5(r, A_TICK);
    put5(r, A_IDNT);
    r->prog[r->nprog++] = (uint8_t)(n & 15);
    r->prog[r->nprog++] = (uint8_t)(n >> 4);
    for (long i = 0; i < n; i++) {
        r->prog[r->nprog++] = id[i] & 15;
        r->prog[r->nprog++] = id[i] >> 4;
    }
}

/* New directory: ' name DUP @ case2drop IDCONFERR xCRDIR (CRDIR would replace a variable of
   that name; a hidden one counts too) */
static void make_dir(const char *name)
{
    wreq_t r;
    char l[96];
    long n;
    unsigned char *id = good_id(name, &n);
    if (!id)
        return;
    memset(&r, 0, sizeof r);
    put5(&r, A_DOCOL);
    put_id(&r, id, n);
    put5(&r, A_DUP);
    put5(&r, A_AT);
    put5(&r, A_case2drop);
    put5(&r, A_IDCONFERR);
    put5(&r, A_xCRDIR);
    free(id);
    snprintf(l, sizeof l, "directory %s made", name);
    run_prog(&r, l, 1);
}

/* Rename: nlren on the HP (in place, keeps its position) */
static void rename_var(const char *name)
{
    wreq_t r;
    long n;
    unsigned char *id = good_id(name, &n);
    if (!id)
        return;
    if (n == nameask.oidl && !memcmp(id, nameask.oid, (size_t)n)) {
        free(id);                       /* unchanged */
        return;
    }
    memset(&r, 0, sizeof r);
    r.op = OP_REN;
    r.flags = dirflags();
    r.idlen = nameask.oidl;
    memcpy(r.id, nameask.oid, (size_t)nameask.oidl);
    r.data = id;                        /* the worker frees it */
    r.ndata = n;
    submit(&r);
}

/* a PC file into the current HP directory as a variable named after it (without its extension);
 * a file without HP header goes in as a string */
static void upload_store(const char *path)
{
    char nm[64];
    const char *b = strrchr(path, '/');
    snprintf(nm, sizeof nm, "%s", b ? b + 1 : path);
    char *dot = strrchr(nm, '.');
    if (dot && dot != nm)
        *dot = 0;
    if (!good_name(nm)) {
        SDL_LockMutex(W.mu);
        snprintf(W.status, sizeof W.status, "%s: not a variable name (a letter, then letters/digits)", nm);
        W.status_err = 1;
        SDL_UnlockMutex(W.mu);
        return;
    }
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_VPUT;
    r.flags = dirflags();
    snprintf(r.path, sizeof r.path, "%s", path);
    submit(&r);
}

/* downloads wait here until every PC file that exists already is asked about (dl_window):
   Overwrite / Overwrite all / Skip / Skip all, then they are submitted in order */

static void dl_add(wreq_t *r)
{
    if (dlq.n >= DLQ) {
        submit(r);              /* (the worker refuses an existing file) */
        return;
    }
    dlq.r[dlq.n++] = *r;
}

static void download(long level, const char *name)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_DOWNLOAD;
    r.level = level;
    snprintf(r.path, sizeof r.path, "%s/%s", pcdir, name);
    pc_dirty = 1;
    dl_add(&r);
}

/* a variable request (OP_CD enter, OP_RCL, OP_PURGE, OP_VGET) for row i of W.dir; W.mu held */
/* row i of HOME's listing is HOME's hidden directory (the null-named directory INVISRRP@ finds:
   HOME's oldest entry), shown as -/ and entered as /- ; W.mu held */
static int hiddir(int i)
{
    return W.port < 0 && W.pathn == 0 && W.dir_valid && i == W.dir.n - 1 && !W.dir.e[i].idlen &&
           W.dir.e[i].prolog == 0x02A96;
}

static void var_req(int op, int i);

/* the types an ASCII transfer can carry (the ROM's: user types 0-15) */
static int text_ok(unsigned prolog)
{
    static const unsigned ok[] = { 0x02933, 0x02977, 0x02A2C, 0x029E8, 0x02A74, 0x02E48, 0x02E6D, 0x02D9D,
                                   0x02AB8, 0x02A4E, 0x02B1E, 0x02AFC, 0x02ADA, 0x02E92, 0x02A96 };
    for (size_t i = 0; i < sizeof ok / sizeof *ok; i++)
        if (ok[i] == prolog)
            return 1;
    return 0;
}

/* Download as text: the selected text-type variables, NAME.txt each */
static void vars_text(void)
{
    for (int i = 0; i < W.dir.n && i < DIRMAX; i++)
        if (dirmark[i] && W.dir.e[i].idlen && text_ok(W.dir.e[i].prolog))
            var_req(OP_TGET, i);
}

/* ... and the selected stack levels (none: level 1), levelN.txt */
static void levels_text(long depth)
{
    int any = 0;
    for (long l = 1; l <= depth && l <= WSTK_MAX; l++)
        any |= stkmark[l - 1];
    for (long l = 1; l <= depth && l <= WSTK_MAX; l++)
        if ((any ? stkmark[l - 1] : l == 1) && text_ok(W.stack[l - 1].prolog)) {
            wreq_t r;
            memset(&r, 0, sizeof r);
            r.op = OP_TGET;
            r.level = l;
            snprintf(r.path, sizeof r.path, "%s/level%ld.txt", pcdir, l);
            pc_dirty = 1;
            dl_add(&r);
        }
}

static void var_req(int op, int i)
{
    wreq_t r;
    const hpent_t *e = &W.dir.e[i];
    if (!e->idlen && !(op == OP_CD && hiddir(i)))  /* the null name: no ID can reach it */
        return;
    memset(&r, 0, sizeof r);
    r.op = op;
    r.level = CD_ENTER;
    r.flags = dirflags();
    r.idlen = e->idlen;
    memcpy(r.id, e->id, (size_t)e->idlen);
    if (op == OP_VGET || op == OP_TGET) {   /* the PC file is named after the variable + .hp / .txt */
        char nm[200];
        snprintf(nm, sizeof nm, "%s", e->name);
        for (char *c = nm; *c; c++)
            if (*c == '/' || (*c == '.' && c == nm))
                *c = '_';
        snprintf(r.path, sizeof r.path, "%s/%s%s", pcdir, nm, op == OP_TGET ? ".txt" : dlnoext ? "" : ".hp");
        pc_dirty = 1;
        dl_add(&r);
        return;
    }
    submit(&r);                         /* W.mu stays held (SDL mutexes are recursive) */
}

static void cd_req(int how)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_CD;
    r.level = how;
    r.flags = dirflags();
    submit(&r);
}

static void cd_to(int depth)            /* up to HOME's directory at depth (a breadcrumb) */
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_CD;
    r.level = CD_TO;
    r.to = depth;
    r.flags = dirflags();
    submit(&r);
}

/* every selected variable; W.mu held */
static void vars_marked(int op)
{
    for (int i = 0; i < W.dir.n && i < DIRMAX; i++)
        if (dirmark[i] && (W.dir.e[i].idlen || op == OP_CD))    /* the null name: no ID reaches it */
            var_req(op, i);
}

static void upload_here(void);

/* the selected PC files onto the stack (several: files without HP header are skipped; one: asked) */
static void upload_stack(void)
{
    char p[PATH_MAX + 300];
    int k = 0;
    for (int i = 0; i < npc; i++)
        k += pcmark[i] && !pcl[i].dir;
    for (int i = 0; i < npc; i++) {
        if (!pcmark[i] || pcl[i].dir)
            continue;
        snprintf(p, sizeof p, "%s/%s", pcdir, pcl[i].name);
        if (k > 1) {                    /* several: files without HP header are skipped */
            char h[8] = { 0 };
            FILE *f = fopen(p, "rb");
            size_t got = f ? fread(h, 1, 7, f) : 0;
            if (f)
                fclose(f);
            if (!nl_hphead(h, (size_t)got) && (got < 5 || memcmp(h, "%%HP:", 5)))
                continue;
            upload_as(p, 0);
        } else
            upload(p);
    }
}

static void upload_sel(void)
{
    if (W.port >= 0)                    /* /portN open: into that port (P, as a drop on it) */
        upload_here();
    else
        upload_stack();
}

/* Move the selected PC entries to the Trash (macOS ~/.Trash; elsewhere the freedesktop trash,
   $XDG_DATA_HOME/Trash/files or ~/.local/share/Trash/files; a number when the name is taken) */
static void trash_sel(void)
{
    int n = 0, bad = 0, err = 0;
#ifdef _WIN32
    for (int i = 0; i < npc; i++) {     /* the Recycle Bin (FOF_ALLOWUNDO), one entry at a time */
        char src[PATH_MAX + 302];
        if (!pcmark[i] || !strcmp(pcl[i].name, ".."))
            continue;
        int m = snprintf(src, sizeof src - 1, "%s\\%s", pcdir, pcl[i].name);
        if (m < 0 || m >= (int)sizeof src - 1) {
            bad++, err = ENAMETOOLONG;
            continue;
        }
        src[m + 1] = 0;                 /* the list ends with two 0 bytes */
        for (char *c = src; *c; c++)
            if (*c == '/')
                *c = '\\';
        SHFILEOPSTRUCTA op = { 0 };
        op.wFunc = FO_DELETE;
        op.pFrom = src;
        op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
        if (!SHFileOperationA(&op) && !op.fAnyOperationsAborted)
            n++;
        else
            bad++, err = EACCES;
    }
#else
    const char *home = getenv("HOME");
    char tdir[PATH_MAX];
#ifdef __APPLE__
    snprintf(tdir, sizeof tdir, "%s/.Trash", home ? home : "");
    for (int i = 0; home && i < npc; i++) {
        char src[PATH_MAX + 300], dst[PATH_MAX + 340];
        struct stat st;
        if (!pcmark[i] || !strcmp(pcl[i].name, ".."))
            continue;
        snprintf(src, sizeof src, "%s/%s", pcdir, pcl[i].name);
        snprintf(dst, sizeof dst, "%s/%s", tdir, pcl[i].name);
        for (int k = 2; !stat(dst, &st) && k < 1000; k++)
            snprintf(dst, sizeof dst, "%s/%s %d", tdir, pcl[i].name, k);
        if (!rename(src, dst))
            n++;
        else {
            bad++;
            err = errno;
        }
    }
#else
    /* the freedesktop trash: files/NAME and info/NAME.trashinfo (the original path, URL-encoded,
       and the date), so file managers can show and restore it; the info file first (O_EXCL claims
       the name), removed again when the move fails */
    const char *xd = getenv("XDG_DATA_HOME");
    if (xd && xd[0] == '/')
        snprintf(tdir, sizeof tdir, "%s/Trash", xd);
    else
        snprintf(tdir, sizeof tdir, "%s/.local/share/Trash", home ? home : "");
    char sub[PATH_MAX + 8];
    mkdir(tdir, 0700);                  /* (best effort; parents of a fresh account may be missing) */
    snprintf(sub, sizeof sub, "%s/files", tdir);
    mkdir(sub, 0700);
    snprintf(sub, sizeof sub, "%s/info", tdir);
    mkdir(sub, 0700);
    for (int i = 0; home && i < npc; i++) {
        char src[PATH_MAX + 300], abs[PATH_MAX], name[300], info[PATH_MAX + 340], dst[PATH_MAX + 340];
        char enc[3 * PATH_MAX], date[32];
        struct stat st;
        int fd = -1;
        if (!pcmark[i] || !strcmp(pcl[i].name, ".."))
            continue;
        snprintf(src, sizeof src, "%s/%s", pcdir, pcl[i].name);
        if (!realpath(pcdir, abs)) {
            bad++, err = errno;
            continue;
        }
        char full[PATH_MAX + 302];      /* Path=: the absolute path, URL-encoded (RFC 2396) */
        snprintf(full, sizeof full, "%s/%s", abs, pcl[i].name);
        size_t e = 0;
        for (const unsigned char *c = (const unsigned char *)full; *c && e + 4 < sizeof enc; c++)
            if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || strchr("/-_.~", *c))
                enc[e++] = (char)*c;
            else
                e += (size_t)snprintf(enc + e, sizeof enc - e, "%%%02X", *c);
        enc[e] = 0;
        for (int k = 1; k < 1000 && fd < 0; k++) {
            if (k == 1)
                snprintf(name, sizeof name, "%s", pcl[i].name);
            else
                snprintf(name, sizeof name, "%s %d", pcl[i].name, k);
            snprintf(dst, sizeof dst, "%s/files/%s", tdir, name);
            snprintf(info, sizeof info, "%s/info/%s.trashinfo", tdir, name);
            if (lstat(dst, &st) == 0)
                continue;
            fd = open(info, O_WRONLY | O_CREAT | O_EXCL, 0600);
        }
        if (fd < 0) {
            bad++, err = errno;
            continue;
        }
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%S", &tm);
        char text[3 * PATH_MAX + 100];
        int tl = snprintf(text, sizeof text, "[Trash Info]\nPath=%s\nDeletionDate=%s\n", enc, date);
        int ok = write(fd, text, (size_t)tl) == tl;
        ok = !close(fd) && ok;
        if (ok && !rename(src, dst))
            n++;
        else {
            bad++, err = errno;
            unlink(info);
        }
    }
#endif
#endif
    SDL_LockMutex(W.mu);
    if (bad)
        snprintf(W.status, sizeof W.status, "%d moved to the Trash, %d failed: %s", n, bad, strerror(err));
    else
        snprintf(W.status, sizeof W.status, "%d moved to the Trash", n);
    W.status_err = bad != 0;
    SDL_UnlockMutex(W.mu);
    pc_scan(pcdir);
}

static void toggle_hidden(void)
{
    show_hidden = !show_hidden;
    if (W.connected)
        req(OP_LIST);
}

/* ---- drag between the panes ---- */
enum { DR_NONE, DR_PC, DR_STACK, DR_DIR, DR_PORT };
static struct { int src, idx, active, win; float x, y; char label[128]; } drag;   /* x y: in window win */
static struct nk_rect rect_pc, rect_hp, rect_dir, rect_stk;   /* drop targets (rect_stk: in the stack window) */
static Uint64 click_t;
static int click_src = -1, click_idx = -1;
static int row_hit;                     /* a row took this frame's press (reset per list) */
/* reorder by dragging in the HP's directory: the rows' tops this frame, the drop point (a row
   index: before it; n: at the end; -1: none) */
static float dir_ry[DIRMAX];
static int dir_at = -1;
static void dir_drop(int idx, int at);
static int und_ok(void);
static void und_run(void);
static void dir_resel(int n);

/* pressed on this row (the widget about to be drawn), inside the visible list area gb */
static int row_press(struct nk_rect gb, int src, int idx, const char *label, int *dbl)
{
    struct nk_rect b = nk_widget_bounds(ctx);
    *dbl = 0;
    if (pick.open || nameask.open || bk.open || rs.open || dlq.asking)   /* a dialog is over the lists */
        return 0;
    /* the press (Nuklear's "clicked" is the release): a drag starts at the press, and a release
       over another row must not start a new one there and swallow the drop */
    const struct nk_mouse_button *mb = &ctx->input.mouse.buttons[NK_BUTTON_LEFT];
    if (!nk_input_is_mouse_hovering_rect(&ctx->input, gb) || !mb->clicked || !mb->down ||
        !NK_INBOX(mb->clicked_pos.x, mb->clicked_pos.y, b.x, b.y, b.w, b.h) ||
        on_menu(mb->clicked_pos.x, mb->clicked_pos.y))
        return 0;
    Uint64 t = SDL_GetTicks();
    row_hit = 1;
    *dbl = click_src == src && click_idx == idx && t - click_t < 400;
    click_src = src;
    click_idx = idx;
    click_t = t;
    drag.src = src;
    drag.idx = idx;
    drag.active = 0;
    drag.win = (int)(gcur - gw);
    drag.x = ctx->input.mouse.pos.x;
    drag.y = ctx->input.mouse.pos.y;
    snprintf(drag.label, sizeof drag.label, "%s", label);
    return 1;
}

/* a press on the empty part of list gb (below its title of height top, left of its scrollbar)
   that no row took: the caller clears its selection. Not with Cmd/Ctrl/Shift held. */
static int blank_press(struct nk_rect gb, float top)
{
    const struct nk_mouse_button *mb = &ctx->input.mouse.buttons[NK_BUTTON_LEFT];
    float x = mb->clicked_pos.x, y = mb->clicked_pos.y;
    return !row_hit && mb->clicked && mb->down && !pick.open && !nameask.open && !bk.open && !rs.open &&
           !(SDL_GetModState() & (SDL_KMOD_GUI | SDL_KMOD_CTRL | SDL_KMOD_SHIFT)) &&
           NK_INBOX(x, y, gb.x, gb.y + top, gb.w - 16, gb.h - top) && !on_menu(x, y);
}

static const char *fmtsize(long nib, char *b, size_t n)
{
    snprintf(b, n, nib & 1 ? "%ld.5 B" : "%ld B", nib / 2);
    return b;
}

/* a size cell of width w (row ratio): whole bytes right-aligned up to a fixed decimal point,
   then ".5 B", or "B" under the B: digits and units line up in every row */
static void size_cols(long nib, float w, struct nk_color c)
{
    const struct nk_user_font *f = ctx->style.font;
    struct nk_rect b;
    char a[24];
    nk_layout_row_push(ctx, w);
    if (nk_widget(&b, ctx) == NK_WIDGET_INVALID)
        return;
    int n = snprintf(a, sizeof a, "%ld", nib / 2);
    float sw = f->width(f->userdata, f->height, ".5 B", 4);
    float bw = f->width(f->userdata, f->height, "B", 1);
    float aw = f->width(f->userdata, f->height, a, n);
    float dp = b.x + b.w - sw;          /* the decimal point */
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    struct nk_color bg = nk_rgba(0, 0, 0, 0);
    float y = b.y + (b.h - f->height) / 2;
    nk_draw_text(cv, nk_rect(dp - aw, y, aw, f->height), a, n, f, bg, c);
    if (nib & 1)
        nk_draw_text(cv, nk_rect(dp, y, sw, f->height), ".5 B", 4, f, bg, c);
    else
        nk_draw_text(cv, nk_rect(b.x + b.w - bw, y, bw, f->height), "B", 1, f, bg, c);
}

/* ---- Select all / Invert selection / Properties: on the pane clicked last ---- */
static int pcfocus = 1;                 /* the PC pane was clicked last (else hpfocus's list) */
static int portsel = -1;                /* highlighted row in the port view (no multi-select yet) */

/* the focused pane's list: its marks and rows (NULL: none with a multi-selection) */
static unsigned char *focus_marks(int *n, int *first)
{
    *first = 0;
    if (pcfocus) {
        *n = npc;
        *first = npc && !strcmp(pcl[0].name, "..");     /* ".." is never selected */
        return pcmark;
    }
    if (hpfocus == DR_STACK) {
        *n = W.depth < WSTK_MAX ? (int)W.depth : WSTK_MAX;
        return stkmark;
    }
    if (hpfocus == DR_DIR && W.port < 0 && W.dir_valid) {
        *n = W.dir.n < DIRMAX ? W.dir.n : DIRMAX;
        return dirmark;
    }
    return NULL;
}

/* how = 0 select all, 1 invert, 2 none; W.mu held */
static void sel_all(int how)
{
    int n, first;
    unsigned char *m = focus_marks(&n, &first);
    if (!m || n < 0)
        return;
    for (int i = first; i < n; i++)
        if (!pcfocus || pc_shown(i))    /* filtered-out PC rows stay unselected */
            m[i] = how == 2 ? 0 : how ? !m[i] : 1;
}


/* the line's real rate: measured on the real GX (p and r, Java 69543 nibbles: 9600 799 B/s,
   15360 1275 B/s = 0.83 of 8N1); plus about 0.3 s per object for its commands */
static double xfer_s(long nib, int items, int baud)
{
    return (double)nib / 2 / (baud / 10.0 * 0.83) + 0.3 * items;
}

static const char *fmt_s(double s, char *b, size_t n)
{
    if (s < 60)
        snprintf(b, n, "%.1f s", s);
    else
        snprintf(b, n, "%d:%02d min", (int)(s / 60), (int)s % 60);
    return b;
}

/* nibbles the upload of PC file path (n nibbles) puts on the wire: as nl_upload (F3 from 400
   nibbles on, when 16 smaller); budget: nibbles still to compress (0: raw size) */
static long pc_wire(const char *path, long n, long *budget)
{
    uint8_t *o = NULL, *t;
    long on = 0, nt, w = n;
    char m[NL_MSGLEN];
    if (n < 400 || n > *budget)
        return n;
    if (nl_read_hpfile(path, &o, &on, m)) {     /* no HP file: its bytes, low nibble first */
        FILE *f = fopen(path, "rb");
        long nb = n / 2;
        uint8_t *b = f ? malloc((size_t)nb + 1) : NULL;
        if (b && (long)fread(b, 1, (size_t)nb, f) == nb && (o = malloc((size_t)n + 1)))
            on = (long)nl_bytes_to_nibs(b, (size_t)nb, (size_t)n, o);
        free(b);
        if (f)
            fclose(f);
    }
    if (o && on > 0 && !nl_f3_encode(o, on, &t, &nt, 256)) {
        if (nt + 16 < on)
            w = nt;
        free(t);
        *budget -= on;
    }
    free(o);
    return w;
}

/* the focused selection's fingerprint: Properties follows it */
static unsigned long props_sig(void)
{
    int n, first;
    unsigned long h = 2166136261u ^ (unsigned long)(pcfocus * 7 + hpfocus);
    unsigned char *m = focus_marks(&n, &first);
    h = (h ^ (unsigned long)(uintptr_t)(pcfocus ? (void *)pcl : hpfocus == DR_STACK ? (void *)W.stack : (void *)W.dir.e)) * 16777619u;
    h = (h ^ (unsigned long)(portsel + 2) ^ (unsigned long)W.port << 8 ^ (unsigned long)n << 16) * 16777619u;
    for (int i = 0; m && i < n; i++)
        h = (h ^ m[i] ^ (unsigned long)i << 1) * 16777619u;
    return h | 1;
}

/* the window's numbers, again when the selection changed; W.mu held */
static void props_calc(void)
{
    int n, first, k = 0, dirs = 0;
    unsigned long sig = props_sig();
    if (sig == props.sig)
        return;
    int open = props.open;
    memset(&props, 0, sizeof props);
    props.open = open;
    props.sig = sig;
    props.wire = -1;
    if (pcfocus) {
        long budget = 1L << 22;         /* about a second of compression */
        for (int i = 0; i < npc; i++) {
            if (!pcmark[i] || !pc_shown(i) || !strcmp(pcl[i].name, ".."))
                continue;
            if (pcl[i].dir) {
                dirs++;
                continue;
            }
            char p[PATH_MAX + 300];
            snprintf(p, sizeof p, "%s/%s", pcdir, pcl[i].name);
            k++;
            props.nib += pcl[i].size;
            props.wire = (props.wire < 0 ? 0 : props.wire) + pc_wire(p, pcl[i].size, &budget);
        }
        snprintf(props.what, sizeof props.what, "%d file%s in %s", k, k == 1 ? "" : "s", fbase(pcdir));
        if (dirs)
            snprintf(props.note, sizeof props.note, "%d folder%s not counted (folders are not uploaded)",
                     dirs, dirs == 1 ? "" : "s");
        if (props.wire < 0)
            props.wire = 0;
    } else if (hpfocus == DR_PORT) {
        if (portsel >= 0 && portsel < W.ports.no) {
            const hpent_t *e = &W.ports.o[portsel];
            k = 1;
            props.nib = e->size;
            snprintf(props.what, sizeof props.what, "%s in port %d", e->idlen ? e->name : "(no title)", W.port);
        }
    } else {
        unsigned char *m = focus_marks(&n, &first);
        for (int i = 0; m && i < n; i++)
            if (m[i]) {
                k++;
                props.nib += hpfocus == DR_STACK ? W.stack[i].size : W.dir.e[i].size;
            }
        if (hpfocus == DR_STACK)
            snprintf(props.what, sizeof props.what, "%d stack level%s", k, k == 1 ? "" : "s");
        else
            snprintf(props.what, sizeof props.what, "%d variable%s", k, k == 1 ? "" : "s");
    }
    props.items = k;
}

static void props_open(void)
{
    props.open = 1;
    props.sig = 0;
}

/* the Properties window: follows the selection of the pane clicked last */
static void props_window(int w, int h)
{
    char t[200], a[48], s1[32], s2[32];
    SDL_LockMutex(W.mu);
    props_calc();
    int cur = W.connected ? W.rate : rate;
    SDL_UnlockMutex(W.mu);
    if (!nk_begin(ctx, "Properties", nk_rect(0, 0, (float)w, (float)h), NK_WINDOW_NO_SCROLLBAR)) {
        nk_end(ctx);
        return;
    }
    nk_layout_row_dynamic(ctx, 22, 1);
    nk_label(ctx, props.what, NK_TEXT_LEFT);
    snprintf(t, sizeof t, "Size: %s  (%ld nibbles)", fmtsize(props.nib, a, sizeof a), props.nib);
    nk_label(ctx, t, NK_TEXT_LEFT);
    if (props.wire >= 0) {
        snprintf(t, sizeof t, "Sent compressed: %s  (%.0f%%)", fmtsize(props.wire, a, sizeof a),
                 props.nib ? 100.0 * (double)props.wire / (double)props.nib : 100.0);
        nk_label(ctx, t, NK_TEXT_LEFT);
    } else
        nk_label(ctx, "Download: compressed on the HP, often faster than shown", NK_TEXT_LEFT);
    long nib = props.wire >= 0 ? props.wire : props.nib;
    const char *dir = props.wire >= 0 ? "Upload" : "Download";
    for (int r = 0; r < 2; r++) {
        int bd = r ? 9600 : 15360;
        snprintf(t, sizeof t, "%s at %d baud: about %s%s", dir, bd,
                 fmt_s(xfer_s(nib, props.items, bd), r ? s2 : s1, 32), bd == cur ? "  (current)" : "");
        nk_label(ctx, t, NK_TEXT_LEFT);
    }
    nk_label(ctx, props.note, NK_TEXT_LEFT);
    nk_end(ctx);
}

#ifdef __APPLE__
#define MOD "Cmd"
#else
#define MOD "Ctrl"
#endif
static int mitem(const char *label, int en);

/* the right-click menu's last items (right-click menus show no shortcuts); W.mu held in the HP pane */
static void sel_items(void)
{
    if (mitem("Select all", 1))
        sel_all(0);
    if (mitem("Deselect all", 1))
        sel_all(2);
    if (mitem("Invert selection", 1))
        sel_all(1);
    if (mitem("Properties ...", 1))
        props_open();
}

/* ---- the shortcuts: ONE table for the keys, the menu bar's gray right column, the button
 * tooltips ("... (Cmd+D)") and Help > Keyboard shortcuts. Cmd on macOS, Ctrl elsewhere ---- */
enum { KS = 1, KP = 2, KT = 4, KX = 8 };    /* Shift, Cmd/Ctrl, also in a text field, shown only (keys elsewhere) */
enum {
    AC_UPLOAD, AC_UPSTACK, AC_UP, AC_BACK, AC_GOTO, AC_REFRESH, AC_SETTINGS, AC_QUIT,
    AC_UNDO, AC_COPY, AC_PASTE, AC_SELALL, AC_DESEL, AC_RENAME, AC_PROPS,
    AC_PREVIEW, AC_FILTER, AC_HIDDEN, AC_STKWIN,
    AC_CONNECT, AC_DOWNLOAD, AC_NEWDIR, AC_HOME,
    AC_BACKUP, AC_BACKUPC,
    AC_HELP, AC_N
};
static const struct { SDL_Keycode key; int mods; const char *what; } akey[AC_N] = {
    [AC_UPLOAD]   = { SDLK_U, KP, "Upload the selected PC files (onto the HP's stack, or into the open port)" },
    [AC_UPSTACK]  = { SDLK_U, KP | KS, "Upload the selected PC files to the stack" },
    [AC_UP]       = { SDLK_UP, KP, "Up one level: the parent folder (PC) or UPDIR (HP), the pane clicked last" },
    [AC_BACK]     = { SDLK_LEFT, KP, "Back: the PC folder before" },
    [AC_GOTO]     = { SDLK_G, KP | KS, "Go to a PC folder: type its path" },
    [AC_REFRESH]  = { SDLK_R, KP, "Refresh: the PC folder, the HP's stack and directory" },
    [AC_SETTINGS] = { SDLK_COMMA, KP | KT, "Settings" },
    [AC_QUIT]     = { SDLK_Q, KP | KT, "Quit NibLink" },
    [AC_UNDO]     = { SDLK_Z, KP, "Undo the last reorder of the HP's directory" },
    [AC_COPY]     = { SDLK_C, KP, "Copy the selected stack level (none: level 1) as text" },
    [AC_PASTE]    = { SDLK_V, KP, "Paste the clipboard's text onto the stack" },
    [AC_SELALL]   = { SDLK_A, KP, "Select all (the pane clicked last)" },
    [AC_DESEL]    = { SDLK_ESCAPE, KX, "Deselect all; closes a window, stops the running command" },
    [AC_RENAME]   = { SDLK_F2, 0, "Rename the selected variable" },
    [AC_PROPS]    = { SDLK_I, KP, "Properties of the selection" },
    [AC_PREVIEW]  = { SDLK_SPACE, KX, "Preview the selected object (Up/Down: the next one)" },
    [AC_FILTER]   = { SDLK_F, KP | KT, "Filter the PC folder" },
    [AC_STKWIN]   = { SDLK_T, KP | KT, "Show or hide the stack window" },
#ifdef __APPLE__                            /* Cmd+H is the system's Hide */
    [AC_HIDDEN]   = { SDLK_PERIOD, KP | KS | KT, "Show or hide the HP's hidden entries" },
#else
    [AC_HIDDEN]   = { SDLK_H, KP | KT, "Show or hide the HP's hidden entries" },
#endif
    [AC_CONNECT]  = { SDLK_K, KP, "Connect / Disconnect" },
    [AC_DOWNLOAD] = { SDLK_D, KP, "Download the selection to the PC (nothing selected: stack level 1)" },
    [AC_NEWDIR]   = { SDLK_N, KP | KS, "New directory on the HP" },
    [AC_HOME]     = { SDLK_H, KP | KS, "HOME on the HP" },
    [AC_BACKUP]   = { SDLK_B, KP, "Back up again (same name and choice)" },
    [AC_BACKUPC]  = { SDLK_B, KP | KS, "Back up (asks the name and what to include)" },
    [AC_HELP]     = { SDLK_F1, KT, "NibLink Help" },
};

/* "Shift+Cmd+D" */
static const char *ac_keys(int a)
{
    static char b[AC_N][32];
    if (a < 0 || a >= AC_N)
        return "";
    if (!b[a][0]) {
        SDL_Keycode k = akey[a].key;
        const char *n = k == SDLK_ESCAPE ? "Esc" : k == SDLK_SPACE ? "Space" : SDL_GetKeyName(k);
        snprintf(b[a], sizeof b[a], "%s%s%s", akey[a].mods & KS ? "Shift+" : "",
                 akey[a].mods & KP ? MOD "+" : "", n);
    }
    return b[a];
}

/* a tooltip with the shortcut at its end: "t (Cmd+D)" */
static const char *tipk(const char *t, int a)
{
    static char b[4][320];
    static int k;
    char *s = b[k++ & 3];
    snprintf(s, sizeof b[0], "%s (%s)", t, ac_keys(a));
    return s;
}

/* a menu bar item: the shortcut of action a (-1: none) in a gray right column */
static int mkey(const char *label, int en, int a)
{
    struct nk_rect r = nk_widget_bounds(ctx);
    int c = mitem(label, en);
    if (a >= 0) {
        const char *k = ac_keys(a);
        const struct nk_user_font *f = ctx->style.font;
        float tw = f->width(f->userdata, f->height, k, (int)strlen(k));
        nk_draw_text(nk_window_get_canvas(ctx), nk_rect(r.x + r.w - tw - 8, r.y + (r.h - f->height) / 2, tw, f->height),
                     k, (int)strlen(k), f, nk_rgba(0, 0, 0, 0), en ? pal[C_DIM] : pal[C_FAINT]);
    }
    return c;
}

static void pick_pc(void);
static int btn(const char *lab, int en);
static void tip(struct nk_rect r, const char *t);
static int btnt(const char *lab, int en, const char *t);
static const char *sel_zip(void);
static void restore_open(const char *path);

static float textw(const char *t);
static void row_tip(struct nk_rect rb, struct nk_rect nc, const char *name, struct nk_rect tc, const char *ty, long nib);
static void msep(void);

/* ---- the PC pane's location: favorites switch + breadcrumbs (own window "pccrumbs", as the HP's),
   a click right of them (or on the current folder) opens the path for typing ---- */
static struct nk_rect pccrumb_rect;
static int pcpath_edit;                 /* the path field: 1 open, 2 open + focus it, 3 cursor to the end */
static struct { const char *lab; char path[PATH_MAX]; } pcfav[6];
static int npcfav;
static char pcchosen[PATH_MAX];         /* Choose folder ...: the dialog's answer (any thread) */
static SDL_AtomicInt pcchose;

static void pc_favs(void)
{
    static const char *const sub[] = { "", "/Desktop", "/Documents", "/Downloads" };
    static const char *const lab[] = { "Home", "Desktop", "Documents", "Downloads" };
    const char *h = getenv("HOME");
#ifdef _WIN32
    if (!h)
        h = getenv("USERPROFILE");
#endif
    char p[PATH_MAX + 16];
    struct stat st;
    npcfav = 0;
    for (int i = 0; i < 5; i++) {
        if (i < 4 && !h)
            continue;
        if (i < 4)
            snprintf(p, sizeof p, "%s%s", h, sub[i]);
        else
            snprintf(p, sizeof p, "%s", bkdir);
        if (!realpath(p, pcfav[npcfav].path) || stat(pcfav[npcfav].path, &st) || !S_ISDIR(st.st_mode))
            continue;
        pcfav[npcfav++].lab = i < 4 ? lab[i] : "Backup folder";
    }
    pcfav[npcfav].lab = "Computer";
    snprintf(pcfav[npcfav++].path, sizeof pcfav[0].path, "/");
}

/* the favorite dir lies in (the longest match): its label; *bl = its path's length (0 for /) */
static const char *pc_place(const char *dir, size_t *bl)
{
    const char *lab = "Computer";
    *bl = 0;
    for (int i = 0; i < npcfav; i++) {
        size_t n = strlen(pcfav[i].path);
        if (n > 1 && n > *bl && !strncmp(dir, pcfav[i].path, n) && (!dir[n] || dir[n] == '/'))
            lab = pcfav[i].lab, *bl = n;
    }
    return lab;
}

static void SDLCALL pc_chose(void *u, const char *const *fl, int filter)
{
    (void)u, (void)filter;
    if (fl && fl[0]) {
        snprintf(pcchosen, sizeof pcchosen, "%s", fl[0]);
        SDL_SetAtomicInt(&pcchose, 1);
    } else if (!fl) {                   /* the dialog failed: its error to the status bar */
        snprintf(pcchosen, sizeof pcchosen, "Choose folder: %s", SDL_GetError());
        SDL_SetAtomicInt(&pcchose, 2);
    }
}

static void pc_choose(void)
{
    SDL_ShowOpenFolderDialog(pc_chose, NULL, win, pcdir, false);
}

static float textwn(const char *t, int n)
{
    const struct nk_user_font *f = ctx->style.font;
    return f->width(f->userdata, f->height, t, n);
}

/* a recent folder as a drop-down label: ~ for the home folder, the start cut to fit w */
static void pc_short(const char *p, float w, char *o, size_t on)
{
    const char *h = getenv("HOME");
    size_t hl = h ? strlen(h) : 0;
    if (hl > 1 && !strncmp(p, h, hl) && (!p[hl] || p[hl] == '/'))
        snprintf(o, on, "~%s", p + hl);
    else
        snprintf(o, on, "%s", p);
    size_t n = strlen(o);
    if (textw(o) <= w)
        return;
    const char *t = o;                  /* "…/rest": from a / on */
    while (*t && textw(t) + textw("\xE2\x80\xA6") > w)
        t = strchr(t + 1, '/') ? strchr(t + 1, '/') : t + strlen(t);
    if (!*t)
        t = strrchr(o, '/') ? strrchr(o, '/') : o;
    memmove(o + 3, t, n - (size_t)(t - o) + 1);
    memcpy(o, "\xE2\x80\xA6", 3);
}

#define SEP "\xE2\x80\xBA"            /* › */
#define ELL "\xE2\x80\xA6"            /* … */
static void pc_crumbs(void)
{
    float h = pccrumb_rect.h, W0 = pccrumb_rect.w;
    if (pcpath_edit) {
        nk_layout_row_dynamic(ctx, h, 1);
        if (pcpath_edit == 2) {
            nk_edit_focus(ctx, NK_EDIT_FIELD);
            pcpath_edit = 3;
        } else if (pcpath_edit == 3) {  /* (focused) the cursor to the end */
            ctx->current->edit.cursor = ctx->current->edit.sel_start = ctx->current->edit.sel_end =
                (int)nk_utf_len(pcedit, (int)strlen(pcedit));
            float sx = textw(pcedit) + 8 - (W0 - 2 * (ctx->style.edit.padding.x + ctx->style.edit.border));
            ctx->current->edit.scrollbar.x = sx > 0 ? (nk_uint)sx : 0;   /* (Nuklear follows the cursor only on keys) */
            if (!ctx->input.mouse.buttons[NK_BUTTON_LEFT].down)
                pcpath_edit = 1;        /* (the opening click's release would place it again) */
        }
        nk_flags r = edit_field(NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, pcedit, sizeof pcedit, nk_filter_default);
        if (r & NK_EDIT_COMMITED) {
            pcpath_edit = 0;
            pc_go(pcedit);
            snprintf(pcedit, sizeof pcedit, "%s", pcdir);
        } else if (r & NK_EDIT_DEACTIVATED) {
            pcpath_edit = 0;
            snprintf(pcedit, sizeof pcedit, "%s", pcdir);
        }
        return;
    }
    static char seen[PATH_MAX];
    if (strcmp(seen, pcdir) || !npcfav) {
        pc_favs();
        snprintf(seen, sizeof seen, "%s", pcdir);
    }
    size_t bl;
    const char *place = pc_place(pcdir, &bl);
    float pad = 2 * ctx->style.selectable.padding.x + 4, sw = textw(SEP) + 8, ew = textw(ELL) + 8;
    float cw = h, dw = 360;             /* the switch: a square button, its drop-down wide */
    /* the crumbs: the place (Documents, Computer ...), then the folders below it */
    const char *cl[65];
    int ln[65], tl[65], n = 1;          /* label, its length, the path's length to go to */
    cl[0] = place, ln[0] = (int)strlen(place), tl[0] = bl ? (int)bl : 1;
    for (const char *c = pcdir + bl; *c && n < 65;) {
        while (*c == '/')
            c++;
        if (!*c)
            break;
        cl[n] = c;
        c += strcspn(c, "/");
        ln[n] = (int)(c - cl[n]);
        tl[n++] = (int)(c - pcdir);
    }
    float room = W0 - cw - 24, used = 0;    /* (24: room left to click for typing) */
    int first;                          /* the last crumbs that fit */
    for (first = n; first > 0; first--) {
        float wc = (first > 1 ? sw : 4) + textwn(cl[first - 1], ln[first - 1]) + pad;
        if (first < n && used + wc > room - (first > 1 ? ew : 0))
            break;
        used += wc;
    }
    nk_layout_row_begin(ctx, NK_STATIC, h, 2 * 66 + 8);
    nk_layout_row_push(ctx, cw);
    char go[PATH_MAX];
    go[0] = 0;
    int rows = npcfav + npcrecent + 1;
    if (combo_arrow(nk_vec2(dw, 26.0f * (float)rows + 14 * (npcrecent ? 2 : 1) + 10))) {
        mfill();
        nk_layout_row_dynamic(ctx, 22, 1);
        for (int i = 0; i < npcfav; i++) {
            char l[PATH_MAX];
            nk_bool sel = !strcmp(pcdir, pcfav[i].path);
            snprintf(l, sizeof l, "%s", pcfav[i].lab);
            if (nk_selectable_label(ctx, l, NK_TEXT_LEFT, &sel))
                snprintf(go, sizeof go, "%s", pcfav[i].path);
        }
        if (npcrecent)
            msep();
        for (int i = 0; i < npcrecent; i++) {
            char l[PATH_MAX];
            pc_short(pcrecent[i], dw - 40, l, sizeof l);
            nk_bool sel = !strcmp(pcdir, pcrecent[i]);
            if (nk_selectable_label(ctx, l, NK_TEXT_LEFT, &sel))
                snprintf(go, sizeof go, "%s", pcrecent[i]);
        }
        msep();
        if (nk_combo_item_label(ctx, "Choose folder ...", NK_TEXT_LEFT))
            pc_choose();
        if (go[0])
            nk_combo_close(ctx);
        nk_combo_end(ctx);
    }
    used = cw;
    nk_layout_row_push(ctx, 4);
    nk_spacing(ctx, 1);
    used += 4;
    if (first > 0) {                    /* left out: the whole path as a tooltip */
        nk_layout_row_push(ctx, ew);
        struct nk_rect r = nk_widget_bounds(ctx);
        nk_label(ctx, ELL, NK_TEXT_LEFT);
        tip(r, pcdir);
        used += ew;
    }
    for (int i = first; i < n; i++) {
        float wc = textwn(cl[i], ln[i]) + pad;
        if (i > first || first > 0) {
            nk_layout_row_push(ctx, sw);
            nk_label_colored(ctx, SEP, NK_TEXT_CENTERED, pal[C_DIM]);
            used += sw;
        }
        if (used + wc > W0)
            wc = W0 - used;             /* one long name: cut */
        if (wc < 8)
            break;
        nk_layout_row_push(ctx, wc);
        nk_bool sel = 0;
        struct nk_rect r = nk_widget_bounds(ctx);
        if (nk_selectable_text(ctx, cl[i], ln[i], NK_TEXT_LEFT, &sel)) {
            if (i == n - 1)
                pcpath_edit = 2;        /* the current folder: type a path */
            else
                snprintf(go, sizeof go, "%.*s", tl[i], pcdir);
        }
        tip(r, i == n - 1 ? "click: type a folder's path" : "go up to this folder");
        used += wc;
    }
    if (W0 - used > 4) {                /* the rest of the row: type a path */
        nk_layout_row_push(ctx, W0 - used);
        struct nk_rect r = nk_widget_bounds(ctx);
        nk_spacing(ctx, 1);
        if (nk_window_is_hovered(ctx) && nk_input_is_mouse_click_in_rect(&ctx->input, NK_BUTTON_LEFT, r))
            pcpath_edit = 2;
        tip(r, "click: type a folder's path");
    }
    nk_layout_row_end(ctx);
    if (go[0])
        pc_go(go);
}
#undef SEP
#undef ELL

static void pc_crumb_window(void)
{
    if (pccrumb_rect.w <= 0)
        return;
    nk_window_set_bounds(ctx, "pccrumbs", pccrumb_rect);
    nk_style_push_vec2(ctx, &ctx->style.window.padding, nk_vec2(0, 0));
    nk_style_push_vec2(ctx, &ctx->style.window.spacing, nk_vec2(0, 0));
    if (nk_begin(ctx, "pccrumbs", pccrumb_rect, NK_WINDOW_NO_SCROLLBAR))
        pc_crumbs();
    nk_end(ctx);
    nk_style_pop_vec2(ctx);
    nk_style_pop_vec2(ctx);
}

static void pc_up(void)
{
    char up[PATH_MAX + 4];
    snprintf(up, sizeof up, "%s/..", pcdir);
    pc_go(up);
    pcsel = -1;
}

/* the list's columns (pixels, from the last frame's list): name, HP type, HP size, Modified (0: left out) */
static float pccol[4], pc_ix;

static void pc_cols(float iw)
{
    float sx = ctx->style.window.spacing.x;
    pccol[1] = textw("Library data") + 14;
    pccol[2] = textw("000000.5 B") + 18;
    pccol[3] = textw("2026-11-28 00:00") + 14;
    pccol[0] = iw - pccol[1] - pccol[2] - pccol[3] - 3 * sx;
    if (pccol[0] < 120)                 /* narrow: no date, then no type */
        pccol[0] += pccol[3] + sx, pccol[3] = 0;
    if (pccol[0] < 120)
        pccol[0] += pccol[1] + sx, pccol[1] = 0;
}

static void pc_header(void)
{
    static const char *const lab[] = { "Name", "HP type", "HP size", "Modified" };
    static const char *const what[] = { "name", "HP type", "HP size", "date" };
    float sx = ctx->style.window.spacing.x;
    nk_layout_space_begin(ctx, NK_STATIC, 18, 4);
    struct nk_rect sb = nk_layout_space_bounds(ctx);
    float x = pc_ix > 0 ? pc_ix - sb.x : 0;
    for (int c = 0; c < 4; c++) {
        char l[40], t[80];
        if (pccol[c] <= 0)
            continue;
        snprintf(l, sizeof l, "%s%s", lab[c], pcsort != c ? "" : pcsort_desc ? " \xE2\x86\x93" : " \xE2\x86\x91");
        nk_layout_space_push(ctx, nk_rect(x, 0, pccol[c], 18));
        struct nk_rect r = nk_widget_bounds(ctx);
        nk_bool sel = 0;
        struct nk_color g = pcsort == c ? pal[C_TEXT] : pal[C_DIM];
        nk_style_push_color(ctx, &ctx->style.selectable.text_normal, g);
        nk_style_push_color(ctx, &ctx->style.selectable.text_hover, g);
        if (nk_selectable_label(ctx, l, c == 2 ? NK_TEXT_RIGHT : NK_TEXT_LEFT, &sel)) {
            if (pcsort == c)
                pcsort_desc = !pcsort_desc;
            else
                pcsort = c, pcsort_desc = c == PCS_SIZE || c == PCS_DATE;    /* biggest, newest first */
            pc_sort();
        }
        nk_style_pop_color(ctx);
        nk_style_pop_color(ctx);
        snprintf(t, sizeof t, "sort by %s (again: the other way)", what[c]);
        tip(r, t);
        x += pccol[c] + sx;
    }
    nk_layout_space_end(ctx);
}

static void pc_pane(float h)
{
    int ch = SDL_GetAtomicInt(&pcchose);
    if (ch) {                           /* Choose folder ...: the dialog answered */
        SDL_SetAtomicInt(&pcchose, 0);
        if (ch == 1)
            pc_go(pcchosen);
        else {
            SDL_LockMutex(W.mu);
            snprintf(W.status, sizeof W.status, "%s", pcchosen);
            W.status_err = 1;
            SDL_UnlockMutex(W.mu);
        }
    }
    if (!nk_group_begin(ctx, "PC", NK_WINDOW_BORDER | NK_WINDOW_NO_SCROLLBAR))
        return;
    nk_layout_row_begin(ctx, NK_DYNAMIC, 24, 5);
    nk_layout_row_push(ctx, 0.12f);
    if (btnt("Back", npcback > 0, tipk("the folder before", AC_BACK)))
        pc_back();
    nk_layout_row_push(ctx, 0.10f);
    if (btnt("Up", strcmp(pcdir, "/") != 0, tipk("the parent folder", AC_UP)))
        pc_up();
    nk_layout_row_push(ctx, 0.46f);    /* the filter: this folder only */
    struct nk_rect fr = nk_widget_bounds(ctx);
    if (pcfind_focus) {
        nk_edit_focus(ctx, NK_EDIT_FIELD);
        pcfind_focus = 0;
    }
    edit_field(NK_EDIT_FIELD, pcfind, sizeof pcfind, nk_filter_default);
    if (!pcfind[0]) {                   /* empty: a gray "Filter" in it */
        const struct nk_user_font *f = ctx->style.font;
        float px = ctx->style.edit.padding.x + ctx->style.edit.border + 2;
        nk_draw_text(nk_window_get_canvas(ctx), nk_rect(fr.x + px, fr.y + (fr.h - f->height) / 2, fr.w - 2 * px, f->height),
                     "Filter", 6, f, nk_rgba(0, 0, 0, 0), pal[C_FAINT]);
    }
    tip(fr, tipk("show only the names containing this", AC_FILTER));
    nk_layout_row_push(ctx, 0.06f);
    if (btnt("\xC3\x97", pcfind[0] != 0, "clear the filter: all files again"))
        pcfind[0] = 0;
    nk_layout_row_push(ctx, 0.24f);
    if (btnt("Upload >>", 1, tipk("the selected PC files to the HP: onto its stack, or into the open port", AC_UPLOAD)))
        upload_sel();
    nk_layout_row_end(ctx);
    nk_layout_row_dynamic(ctx, 24, 1); /* the location: its own window on top (pc_crumb_window) */
    pccrumb_rect = nk_widget_bounds(ctx);
    nk_label(ctx, "", NK_TEXT_LEFT);
    pc_header();
    for (int i = 0; i < npc; i++)       /* hidden rows are never selected: actions see only shown ones */
        if (pcmark[i] && !pc_shown(i))
            pcmark[i] = 0;
    nk_layout_row_dynamic(ctx, h - 114, 1);
    struct nk_rect gb = nk_widget_bounds(ctx);
    if (nk_group_begin(ctx, "pclist", NK_WINDOW_BORDER)) {
        struct nk_rect cr = nk_window_get_content_region(ctx);
        struct nk_color dim = pal[C_DIM];
        row_hit = 0;
        pc_ix = cr.x;
        pc_cols(cr.w);
        for (int i = 0; i < npc; i++) {
            char lab[300], dt[32] = "";
            int dbl;
            if (!pc_shown(i))
                continue;
            nk_bool sel = pcmark[i];
            const pcent_t *e = &pcl[i];
            const char *ty = e->prolog ? hp_typename(e->prolog) : "";
            snprintf(lab, sizeof lab, "%s%s", e->name, e->dir ? "/" : "");
            if (strcmp(e->name, "..")) {
                struct tm tm;
                if (localtime_r(&e->mtime, &tm))
                    strftime(dt, sizeof dt, "%Y-%m-%d %H:%M", &tm);
            }
            nk_layout_row_begin(ctx, NK_STATIC, 20, 4);
            nk_layout_row_push(ctx, pccol[0]);
            struct nk_rect rb = nk_widget_bounds(ctx), nc = rb, tc = nk_rect(0, 0, 0, 0);
            rb.w = gb.w;
            if (row_rclick(gb, pcmark, npc, i, &pcsel))
                pcfocus = 1, pvfocus = DR_PC;
            if (row_press(gb, DR_PC, i, lab, &dbl)) {
                sel_click(pcmark, npc, i, &pcsel);
                pcfocus = 1, pvfocus = DR_PC;
                trash_arm = 0;
                if (dbl && e->dir) {
                    char p[PATH_MAX + 300];
                    snprintf(p, sizeof p, "%s/%s", pcdir, e->name);
                    nk_layout_row_end(ctx);
                    pc_go(p);
                    pcsel = -1;
                    drag.src = DR_NONE;
                    break;
                }
                if (dbl && W.connected && !w_busy())
                    upload_here();          /* into the open HP directory or port */
            }
            nk_selectable_label(ctx, lab, NK_TEXT_LEFT, &sel);
            if (pccol[1] > 0) {
                nk_layout_row_push(ctx, pccol[1]);
                tc = nk_widget_bounds(ctx);
                nk_label_colored(ctx, ty, NK_TEXT_LEFT, dim);
            }
            if (e->dir) {
                nk_layout_row_push(ctx, pccol[2]);
                nk_label(ctx, "", NK_TEXT_RIGHT);
            } else
                size_cols(e->size, pccol[2], ctx->style.text.color);
            if (pccol[3] > 0) {
                nk_layout_row_push(ctx, pccol[3]);
                nk_label_colored(ctx, dt, NK_TEXT_LEFT, dim);
            }
            nk_layout_row_end(ctx);
            if (e->dir) {
                if (textw(lab) + 2 * ctx->style.selectable.padding.x + 2 > nc.w)
                    tip(rb, lab);
            } else
                row_tip(rb, nc, lab, tc, ty, e->size);
            if (ctx_menu(nk_vec2(230, 294), rb)) {
                int can = W.connected && !w_busy();
                char t[64];
                nk_layout_row_dynamic(ctx, 22, 1);
                if (e->dir && nk_contextual_item_label(ctx, "Open", NK_TEXT_LEFT)) {
                    char p[PATH_MAX + 300];
                    snprintf(p, sizeof p, "%s/%s", pcdir, e->name);
                    nk_contextual_end(ctx);
                    pc_go(p);
                    break;
                }
                if (!e->dir && mitem("Preview", 1))
                    pv_open();
                if (mitem("Upload to the stack", can))
                    upload_stack();
                if (W.port >= 0)
                    snprintf(t, sizeof t, "Upload into port %d", W.port);
                else
                    snprintf(t, sizeof t, "Upload into this directory");
                if (mitem(t, can))
                    upload_here();
                if (mitem("Upload to ...", can))
                    pick_pc();
                const char *zp = sel_zip();
                if (zp && mitem("Restore to the HP ...", can))
                    restore_open(zp);
                snprintf(t, sizeof t, trash_arm ? "Move to Trash: sure?" : "Move to Trash");
                if (arm_item(t, &trash_arm, 1)) {
                    nk_contextual_end(ctx);
                    trash_sel();
                    break;
                }
                sel_items();
                nk_contextual_end(ctx);
            }
        }
        if (blank_press(gb, 0))
            memset(pcmark, 0, (size_t)npc), pcsel = -1;
        nk_group_end(ctx);
    }
    nk_group_end(ctx);
}

/* a selectable that is gray when the entry is hidden */
static void gray_selectable(const char *lab, nk_bool *sel, int gray)
{
    struct nk_color g = pal[C_HIDDEN];
    if (gray) {
        nk_style_push_color(ctx, &ctx->style.selectable.text_normal, g);
        nk_style_push_color(ctx, &ctx->style.selectable.text_hover, g);
        nk_style_push_color(ctx, &ctx->style.selectable.text_normal_active, g);
        nk_style_push_color(ctx, &ctx->style.selectable.text_hover_active, g);
    }
    nk_selectable_label(ctx, lab, NK_TEXT_LEFT, sel);
    if (gray)
        for (int i = 0; i < 4; i++)
            nk_style_pop_color(ctx);
}

/* a button drawn grayed out when it can't be used; a click counts only when enabled */
static int btn(const char *lab, int en)
{
    if (!en)
        theme_disable(ctx, 1);
    int c = nk_button_label(ctx, lab) && en;
    if (!en)
        theme_disable(ctx, 0);
    return c;
}

/* a tooltip for the widget at r once the mouse rests on it for 0.4 s (grayed out ones too) */
static void tip(struct nk_rect r, const char *t)
{
    static struct nk_rect hr;
    static Uint32 ht, hl;               /* hover start, last frame hovered */
    /* (a tooltip is the window's one popup: shown during a press, it keeps a combo or a menu from
       opening; never on combos) */
    /* (none inside a popup, e.g. the pill's drop-down: Nuklear asserts "popups are not allowed to
       have popups" -> the app aborted on a resting mouse over Sleep) */
    int inpop = ctx->current && ctx->current->layout && ((int)ctx->current->layout->type & (int)NK_PANEL_SET_POPUP);
    if (!t || inpop || mouse_win != win || !nk_window_is_hovered(ctx) || !nk_input_is_mouse_hovering_rect(&ctx->input, r) ||
        ctx->input.mouse.buttons[NK_BUTTON_LEFT].down || ctx->input.mouse.buttons[NK_BUTTON_RIGHT].down) {
        if (r.x == hr.x && r.y == hr.y && r.w == hr.w && r.h == hr.h)
            hl = 0;                     /* only the widget being timed (every tip() runs each frame) */
        return;
    }
    Uint32 now = SDL_GetTicks();        /* (a resting mouse: a frame every 200 ms + drawing) */
    if (now - hl > 700 || r.x != hr.x || r.y != hr.y || r.w != hr.w || r.h != hr.h)
        hr = r, ht = now;               /* a new hover: the delay starts again */
    hl = now;
    if (now - ht < 400)
        return;
    const struct nk_user_font *f = ctx->style.font;    /* (drawn at the mouse: kept inside the window) */
    float tw = f->width(f->userdata, f->height, t, (int)strlen(t)) + 4 * ctx->style.window.padding.x + 8;
    int ww = 0, wh = 0;
    SDL_GetWindowSize(win, &ww, &wh);
    struct nk_vec2 m = ctx->input.mouse.pos, o = ctx->style.window.tooltip_offset;
    float th = f->height + 4 * ctx->style.window.padding.y + 8;
    tw += o.x + 1;                      /* Nuklear draws it at the mouse + 1 + this offset */
    th += o.y + 1;
    if (m.x + tw > (float)ww)
        ctx->input.mouse.pos.x = (float)ww - tw > 0 ? (float)ww - tw : 0;
    if (m.y + th > (float)wh)           /* no room below: above the widget (not over it) */
        ctx->input.mouse.pos.y = r.y - th - 2 > 0 ? r.y - th - 2 : (float)wh - th > 0 ? (float)wh - th : 0;
    nk_tooltip(ctx, t);
    ctx->input.mouse.pos = m;
}

/* btn with a tooltip */
static int btnt(const char *lab, int en, const char *t)
{
    struct nk_rect r = nk_widget_bounds(ctx);
    int c = btn(lab, en);
    tip(r, t);
    return c;
}

static void port_req(int num)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_PORT;
    r.level = num;
    r.flags = dirflags();
    submit(&r);
}

#define portcol pal[C_PORT]

/* a port object (W.ports.o[k]) to the PC (pcdir/<name>, libraries <number>.lib) or the stack */
static void pget_req(int k, int to_pc)
{
    const hpent_t *e = &W.ports.o[k];
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_PGET;
    r.level = W.port;
    r.libnum = e->libnum;
    r.idlen = e->idlen;
    memcpy(r.id, e->id, (size_t)e->idlen);
    if (to_pc) {
        char nm[200];
        hpent_filename(e, nm, sizeof nm);
        snprintf(r.path, sizeof r.path, "%s/%s", pcdir, nm);
        pc_dirty = 1;
        dl_add(&r);
        return;
    }
    submit(&r);
}

/* PC files (the selected ones) into port num */
static void pinst_req(int num)
{
    for (int i = 0; i < npc; i++) {
        wreq_t r;
        if (!pcmark[i] || pcl[i].dir)
            continue;
        memset(&r, 0, sizeof r);
        r.op = OP_PINST;
        r.level = num;
        snprintf(r.path, sizeof r.path, "%s/%s", pcdir, pcl[i].name);
        submit(&r);
    }
}

/* port object W.ports.o[k] (in the open port) into port to: move = purge the source after */
static void pmove_req(const hpent_t *e, int src, int to, int move)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_PMOVE;
    r.level = src;
    r.libnum = e->libnum;
    r.idlen = e->idlen;
    memcpy(r.id, e->id, (size_t)e->idlen);
    r.to = to;
    r.move = move;
    submit(&r);
}

/* ---- Move/Copy/Upload to ...: a picker over HOME's tree and the RAM ports ----
   Sources: selected PC files (upload), selected variables of the current directory, one port
   object. Targets: HOME and its directories (W.tree, OP_TREE), RAM ports 1.. . A name already in
   the target is asked once per item: Overwrite / Overwrite all / Skip / Skip all. */

static void pick_start(int src, int move)
{
    wreq_t r;
    pick.open = pick.n ? 1 : 0;
    pick.move = move;
    pick.src = src;
    pick.sel = -1;
    pick.ask = -1;
    pick.all = 0;
    if (!pick.open)
        return;
    memset(&r, 0, sizeof r);
    r.op = OP_TREE;
    r.flags = dirflags();
    submit(&r);
}

/* the selected PC files */
static void pick_pc(void)
{
    pick.n = 0;
    for (int i = 0; i < npc && pick.n < PICKMAX; i++)
        if (pcmark[i] && !pcl[i].dir) {
            pitem_t *t = &pick.it[pick.n++];
            memset(t, 0, sizeof *t);
            snprintf(t->path, sizeof t->path, "%s/%s", pcdir, pcl[i].name);
            snprintf(t->name, sizeof t->name, "%s", pcl[i].name);
            char *dot = strrchr(t->name, '.');
            long l;
            if (dot && dot != t->name)
                *dot = 0;
            unsigned char *id = utf8_to_hp(t->name, &l);
            t->idlen = id && l < 128 ? (int)l : 0;
            if (t->idlen)
                memcpy(t->id, id, (size_t)l);
            free(id);
            t->libnum = -1;
            t->size = (long)pcl[i].size;
        }
    pick_start(XS_PC, 0);
}

/* the selected variables (not the null name); W.mu held */
static void pick_vars(int move)
{
    pick.n = 0;
    for (int i = 0; i < W.dir.n && i < DIRMAX && pick.n < PICKMAX; i++)
        if (dirmark[i] && W.dir.e[i].idlen) {
            const hpent_t *e = &W.dir.e[i];
            pitem_t *t = &pick.it[pick.n++];
            memset(t, 0, sizeof *t);
            memcpy(t->id, e->id, (size_t)e->idlen);
            t->idlen = e->idlen;
            t->isdir = e->prolog == 0x02A96;
            t->libnum = -1;
            t->size = e->size;
            snprintf(t->name, sizeof t->name, "%s", e->name);
        }
    pick_start(XS_DIR, move);
}

static void pick_port(const hpent_t *e, int port, int move)
{
    pitem_t *t = &pick.it[0];
    memset(t, 0, sizeof *t);
    memcpy(t->id, e->id, (size_t)e->idlen);
    t->idlen = e->idlen;
    t->libnum = e->libnum;
    t->size = e->size;
    snprintf(t->name, sizeof t->name, "%s", e->libnum >= 0 ? e->name : e->name);
    pick.n = 1;
    pick.srcport = port;
    pick_start(XS_PORT, move);
}

/* the path of tree entry i (names, HOME first excluded): count, or -1 if too deep; W.mu held */
static int tree_path(int i, int *v, int max)
{
    int n = 0;
    for (int k = i; k >= 0; k = W.tree.e[k].parent)
        if (n++ >= max)
            return -1;
    for (int k = i, j = n - 1; k >= 0; k = W.tree.e[k].parent)
        v[j--] = k;
    return n;
}

/* tree entry k as a target in the picker: a named directory outside the hidden part, HOME's
   hidden directory (-/: the oldest top-level entry, null-named) or a directory inside it; W.mu held */
static int tree_dir(int k)
{
    const hpent_t *e = &W.tree.e[k];
    int top = k, last = -1;
    if (e->prolog != 0x02A96)
        return 0;
    while (W.tree.e[top].parent >= 0)
        top = W.tree.e[top].parent;
    for (int j = 0; j < W.tree.n; j++)
        if (W.tree.e[j].parent < 0)
            last = j;
    int in_hd = top == last && !W.tree.e[top].idlen && W.tree.e[top].prolog == 0x02A96;
    if (!e->idlen)
        return in_hd && k == top;
    return !e->hidden || in_hd;
}

/* may the items go to target sel? NULL = yes, else why not; W.mu held */
static const char *pick_why(int sel)
{
    if (sel <= -100) {
        int k = -100 - sel;
        const hpport_t *p = hpport_find(&W.ports, k);
        long need = 0;
        for (int i = 0; i < pick.n; i++)
            need += pick.it[i].size + 40;
        if (pick.src == XS_PORT && k == pick.srcport)
            return "the object is in that port";
        if (pick.src == XS_PORT && pick.it[0].libnum == 0x6BB)
            return "NIBLINK runs: it is not moved";
        if (!p || !p->ram || k < 1)
            return "not a RAM port";
        if (p->freen < need)
            return "no room in that port";
        return NULL;
    }
    if (pick.src == XS_PORT && pick.it[0].libnum == 0x6BB)
        return "NIBLINK runs: it is not moved";
    if (pick.src == XS_PORT && pick.it[0].libnum >= 0)
        return "libraries go into ports only";
    if (pick.src == XS_DIR) {           /* not the current directory, not inside a moved one */
        int v[WPATH_MAX + 1], n = sel == -2 ? 0 : tree_path(sel, v, WPATH_MAX);
        if (n < 0)
            return "too deep";
        int same = n == W.pathn;
        for (int j = 0; j < n && j < W.pathn && same; j++)
            same = !strcmp(W.tree.e[v[j]].name, W.pathv[j]);
        if (same)
            return "the variables are in this directory";
        if (n > W.pathn) {
            int pre = 1;
            for (int j = 0; j < W.pathn && pre; j++)
                pre = !strcmp(W.tree.e[v[j]].name, W.pathv[j]);
            const hpent_t *d = &W.tree.e[v[W.pathn]];
            for (int i = 0; pre && i < pick.n; i++)
                if (pick.it[i].isdir && pick.it[i].idlen == d->idlen &&
                    !memcmp(pick.it[i].id, d->id, (size_t)d->idlen))
                    return "a directory can't go into itself";
        }
    }
    return NULL;
}

/* item i clashes with a name in the target: 0 no, 1 a variable/backup, 2 a directory (PGDIR),
   3 a library number (can't be overwritten); W.mu held */
static int pick_clash(int i, int sel)
{
    const pitem_t *t = &pick.it[i];
    if (sel <= -100) {
        const hpport_t *p = hpport_find(&W.ports, -100 - sel);
        for (int j = 0; p && j < p->n; j++) {
            const hpent_t *o = &W.ports.o[p->first + j];
            if (t->libnum >= 0 ? o->libnum == t->libnum
                               : o->libnum < 0 && o->idlen == t->idlen && !memcmp(o->id, t->id, (size_t)t->idlen))
                return t->libnum >= 0 ? 3 : 1;
        }
        return 0;
    }
    for (int j = 0; j < W.tree.n; j++) {
        const hpent_t *o = &W.tree.e[j];
        if (o->parent == (sel == -2 ? -1 : sel) && (sel != -2 || o->depth == 0) &&
            o->idlen == t->idlen && !memcmp(o->id, t->id, (size_t)t->idlen))
            return o->prolog == 0x02A96 ? 2 : 1;
    }
    return 0;
}

/* everything decided: the requests; W.mu held */
static void pick_go(void)
{
    int sel = pick.sel, v[WPATH_MAX + 1], n = 0;
    if (sel >= 0 && (n = tree_path(sel, v, WPATH_MAX)) < 0)
        return;
    for (int i = 0; i < pick.n; i++) {
        const pitem_t *t = &pick.it[i];
        wreq_t r;
        if (pick.over[i] == 3) {
            snprintf(W.status, sizeof W.status, "%s: skipped (already in the target)", t->name);
            continue;
        }
        memset(&r, 0, sizeof r);
        if (pick.src == XS_PORT && sel <= -100 && !pick.over[i]) {     /* port to port: on the HP */
            hpent_t e;
            memset(&e, 0, sizeof e);
            memcpy(e.id, t->id, (size_t)t->idlen);
            e.idlen = t->idlen;
            e.libnum = t->libnum;
            pmove_req(&e, pick.srcport, -100 - sel, pick.move);
            continue;
        }
        r.op = OP_XFER;
        r.src = pick.src;
        r.move = pick.move;
        r.isdir = t->isdir;
        r.level = pick.srcport;
        r.flags = dirflags();
        r.over = pick.over[i];
        snprintf(r.path, sizeof r.path, "%s", t->path);
        memcpy(r.id, t->id, (size_t)t->idlen);
        r.idlen = t->idlen;
        r.tport = sel <= -100 ? -100 - sel : -1;
        r.tn = n;
        for (int j = 0; j < n; j++) {
            memcpy(r.tid[j], W.tree.e[v[j]].id, (size_t)W.tree.e[v[j]].idlen);
            r.tidl[j] = (unsigned char)W.tree.e[v[j]].idlen;
        }
        submit(&r);
    }
    pick.open = 0;
}

/* decide the clashes from item k on: stops at the next one to ask (pick.ask); W.mu held */
static void pick_resolve(int k)
{
    for (int i = k; i < pick.n; i++) {
        int c = pick_clash(i, pick.sel);
        pick.over[i] = 0;
        if (!c)
            continue;
        if (c == 3 || pick.all == 2)
            pick.over[i] = 3;
        else if (pick.all == 1)
            pick.over[i] = (unsigned char)c;
        else {
            pick.ask = i;
            return;
        }
    }
    pick.ask = -1;
    pick_go();
}

/* the target picker (Copy / Move / Upload to): its own window, open while pick.open */
static void pick_window(int w, int h, int ok)
{
    char t[300], it[300], f[32];
    if (!pick.open)
        return;
    float pw = (float)w, ph = (float)h;
    const char *verb = pick.src == XS_PC ? "Upload" : pick.move ? "Move" : "Copy";
    if (pick.n == 1)
        snprintf(t, sizeof t, "%s %s to:", verb, pick.it[0].name);
    else
        snprintf(t, sizeof t, "%s %d objects to:", verb, pick.n);
    if (!nk_begin(ctx, "pick", nk_rect(0, 0, pw, ph), NK_WINDOW_NO_SCROLLBAR)) {
        nk_end(ctx);
        return;
    }
    SDL_LockMutex(W.mu);
    if (pick.ask >= 0) {                /* a name in the target: ask */
        int c = pick_clash(pick.ask, pick.sel);
        nk_layout_row_dynamic(ctx, 22, 1);
        snprintf(it, sizeof it, "%s %s already exists in the target.", c == 2 ? "A directory" : "An object",
                 pick.it[pick.ask].name);
        nk_label(ctx, it, NK_TEXT_LEFT);
        nk_label(ctx, c == 2 ? "Overwrite purges that directory with all it holds." : "Overwrite replaces it.",
                 NK_TEXT_LEFT);
        nk_layout_row_dynamic(ctx, 28, 4);
        int a = -1;
        if (btn("Overwrite", ok)) a = 0;
        if (btn("Overwrite all", ok)) a = 1;
        if (btn("Skip", ok)) a = 2;
        if (btn("Skip all", ok)) a = 3;
        nk_layout_row_dynamic(ctx, 28, 1);
        if (nk_button_label(ctx, "Cancel"))
            pick.open = 0;
        if (a >= 0) {
            pick.over[pick.ask] = (unsigned char)(a < 2 ? c : 3);
            pick.all = a == 1 ? 1 : a == 3 ? 2 : 0;
            pick_resolve(pick.ask + 1);
        }
        SDL_UnlockMutex(W.mu);
        nk_end(ctx);
        return;
    }
    nk_layout_row_dynamic(ctx, 20, 1);
    nk_label(ctx, t, NK_TEXT_LEFT);
    nk_layout_row_dynamic(ctx, ph - 88, 1);
    int go = 0;
    if (nk_group_begin(ctx, "targets", NK_WINDOW_BORDER)) {
        if (!W.tree_valid) {
            nk_layout_row_dynamic(ctx, 20, 1);
            nk_label(ctx, W.busy ? "reading HOME's tree ..." : "no listing (connect)", NK_TEXT_LEFT);
        } else {
            int nt = W.tree.n;
            static unsigned char *fan;          /* per tree entry: 1 = fanned out (children shown) */
            static const hpent_t *fanof;
            if (fanof != W.tree.e) {            /* a new tree: open the way to the current dir */
                free(fan);
                fan = calloc((size_t)nt + 1, 1);
                fanof = W.tree.e;
                for (int i = 0; fan && i < nt; i++) {
                    int v[WPATH_MAX + 1], n = tree_path(i, v, WPATH_MAX), on = n > 0 && n <= W.pathn;
                    for (int j = 0; on && j < n; j++)
                        on = !strcmp(W.tree.e[v[j]].name, W.pathv[j]);
                    fan[i] = (unsigned char)on;
                }
            }
            for (int i = -2; i < nt; i++) {         /* -2: HOME, then the directories */
                const hpent_t *e = i >= 0 ? &W.tree.e[i] : NULL;
                if (i == -1 || (e && !tree_dir(i)))
                    continue;
                int shown = 1, kids = 0;
                for (int k = e ? e->parent : -1; k >= 0 && shown; k = W.tree.e[k].parent)
                    shown = fan && fan[k];
                if (!shown)
                    continue;
                for (int k = i + 1; e && k < nt && !kids; k++)
                    kids = W.tree.e[k].parent == i && tree_dir(k);
                snprintf(it, sizeof it, "%s%s", e ? e->idlen ? e->name : "-" : "/ (HOME)", e ? "/" : "");
                const char *why = pick_why(i);
                nk_bool sel = pick.sel == i;
                float ind = e ? 18.0f * (float)e->depth : 0;
                nk_layout_row_begin(ctx, NK_STATIC, 20, 3);
                nk_layout_row_push(ctx, ind + 1);
                nk_spacing(ctx, 1);
                nk_layout_row_push(ctx, 18);
                if (kids && fan) {                  /* the fan-out toggle */
                    nk_style_push_style_item(ctx, &ctx->style.button.normal, nk_style_item_color(nk_rgba(0, 0, 0, 0)));
                    nk_style_push_float(ctx, &ctx->style.button.border, 0);
                    if (nk_button_symbol(ctx, fan[i] ? NK_SYMBOL_TRIANGLE_DOWN : NK_SYMBOL_TRIANGLE_RIGHT))
                        fan[i] ^= 1;
                    nk_style_pop_float(ctx);
                    nk_style_pop_style_item(ctx);
                } else
                    nk_spacing(ctx, 1);
                nk_layout_row_push(ctx, pw - 60 - ind);
                struct nk_rect b = nk_widget_bounds(ctx);
                if (why) {                          /* grayed: why, as a tooltip */
                    nk_label_colored(ctx, it, NK_TEXT_LEFT, pal[C_FAINT]);
                    tip(b, why);
                } else {
                    if (nk_input_is_mouse_hovering_rect(&ctx->input, b) &&
                        ctx->input.mouse.buttons[NK_BUTTON_LEFT].clicked &&
                        ctx->input.mouse.buttons[NK_BUTTON_DOUBLE].down)
                        go = 1, pick.sel = i;
                    if (nk_selectable_label(ctx, it, NK_TEXT_LEFT, &sel))
                        pick.sel = sel ? i : -1;
                }
                nk_layout_row_end(ctx);
            }
            for (int i = 0; W.ports_valid && i < W.ports.np; i++) {
                const hpport_t *p = &W.ports.p[i];
                if (p->num < 1 || !p->ram)
                    continue;
                int id = -100 - p->num;
                const char *why = pick_why(id);
                snprintf(it, sizeof it, "port%d/      %s free%s%s", p->num, fmtsize(p->freen, f, sizeof f),
                         why ? ": " : "", why ? why : "");
                nk_bool sel = pick.sel == id;
                nk_layout_row_dynamic(ctx, 20, 1);
                struct nk_rect b = nk_widget_bounds(ctx);
                if (why) {                          /* grayed: why, as a tooltip */
                    nk_label_colored(ctx, it, NK_TEXT_LEFT, pal[C_FAINT]);
                    tip(b, why);
                } else {
                    if (nk_input_is_mouse_hovering_rect(&ctx->input, b) &&
                        ctx->input.mouse.buttons[NK_BUTTON_LEFT].clicked &&
                        ctx->input.mouse.buttons[NK_BUTTON_DOUBLE].down)
                        go = 1, pick.sel = id;
                    nk_style_push_color(ctx, &ctx->style.selectable.text_normal, portcol);
                    if (nk_selectable_label(ctx, it, NK_TEXT_LEFT, &sel))
                        pick.sel = sel ? id : -1;
                    nk_style_pop_color(ctx);
                }
            }
        }
        nk_group_end(ctx);
    }
    nk_layout_row_dynamic(ctx, 20, 1);
    if (pick.src == XS_PORT && pick.it[0].libnum >= 0)
        nk_label_colored(ctx, "A library goes into a port only (into use there, no warm start).",
                         NK_TEXT_LEFT, pal[C_DIM]);
    else
        nk_label_colored(ctx, "Double-click a target, or select it and press the button.", NK_TEXT_LEFT,
                         pal[C_DIM]);
    nk_layout_row_dynamic(ctx, 28, 2);
    int valid = pick.sel != -1 && W.tree_valid && !pick_why(pick.sel);
    if (btn(verb, valid && ok))
        go = 1;
    if (nk_button_label(ctx, "Cancel"))
        pick.open = 0;
    if (go && valid && ok) {
        pick.all = 0;
        pick_resolve(0);
    }
    SDL_UnlockMutex(W.mu);
    nk_end(ctx);
}

/* a key of the HP48GX keyboard, drawn: 0 = right-shift (green, the bent arrow), 1 = right arrow */
static void hp_key(int which)
{
    struct nk_rect b;
    if (!nk_widget(&b, ctx))
        return;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    float w = 44, h = 30, x = b.x + (b.w - w) / 2, y = b.y + (b.h - h) / 2;
    struct nk_color face = which ? nk_rgb(70, 70, 74) : nk_rgb(40, 150, 120), ink = nk_rgb(245, 245, 245);
    nk_fill_rect(cv, nk_rect(x, y, w, h), 5, face);
    nk_stroke_rect(cv, nk_rect(x, y, w, h), 5, 1.5f, nk_rgb(20, 20, 20));
    float cx = x + w / 2, cy = y + h / 2;
    if (which) {                        /* a right-pointing triangle */
        nk_fill_triangle(cv, cx - 5, cy - 6, cx - 5, cy + 6, cx + 6, cy, ink);
    } else {                            /* the right-shift arrow: up, then right, arrow head */
        nk_stroke_line(cv, cx - 7, cy + 7, cx - 7, cy - 3, 2, ink);
        nk_stroke_line(cv, cx - 8, cy - 3, cx + 4, cy - 3, 2, ink);
        nk_fill_triangle(cv, cx + 3, cy - 8, cx + 3, cy + 2, cx + 9, cy - 3, ink);
    }
}

/* connect waits for the Kermit or XModem server (W.kprompt): which keys to press; its own window (gw_sync
   opens and closes it as W.kprompt says; closing it = Cancel) */
static void kprompt_window(int w, int h)
{
    if (!nk_begin(ctx, "kprompt", nk_rect(0, 0, (float)w, (float)h), NK_WINDOW_NO_SCROLLBAR)) {
        nk_end(ctx);
        return;
    }
    nk_layout_row_dynamic(ctx, 22, 1);
    nk_label(ctx, "NIBLINK does not answer. On the HP, press", NK_TEXT_LEFT);
    nk_layout_row_begin(ctx, NK_STATIC, 40, 5);   /* one after the other: [RS] then [->] */
    nk_layout_row_push(ctx, 8);
    nk_spacing(ctx, 1);
    nk_layout_row_push(ctx, 50);
    hp_key(0);
    nk_layout_row_push(ctx, 36);
    nk_label(ctx, "then", NK_TEXT_CENTERED);
    nk_layout_row_push(ctx, 50);
    hp_key(1);
    nk_layout_row_end(ctx);
    nk_layout_row_dynamic(ctx, 20, 1);
    nk_label_colored(ctx, "right-shift, then the right arrow: the Kermit server (HP48) or the", NK_TEXT_LEFT, pal[C_DIM]);
    nk_label_colored(ctx, "XModem server (HP49G; in ALG mode then ENTER).", NK_TEXT_LEFT, pal[C_DIM]);
    nk_label_colored(ctx, "NibLink then starts NIBLINK, or offers to install it.", NK_TEXT_LEFT, pal[C_DIM]);
    nk_layout_row_dynamic(ctx, 26, 3);
    nk_spacing(ctx, 2);
    if (nk_button_label(ctx, "Cancel"))
        w_cancel();
    nk_end(ctx);
}

/* NIBLINK is missing (W.kask): the port to install it into; only ports with room */
static int kport_sel = -1;
static int kport_auto = -1;             /* test op kport:N: the dialog answers itself */
static void kport_window(int w, int h)
{
    size_t libn, fulln, liten;
    SDL_LockMutex(W.mu);
    int gx = W.hp.wmodel == 'G';
    nl_niblink_file(W.hp.wmodel, 0, &fulln);
    nl_niblink_file(W.hp.wmodel, 1, &liten);
    libn = gx && kport_lite ? liten : fulln;
    long need = (long)libn + 64;        /* the library (+ nlinst's copy goes to TEMPOB) */
    int ask = W.kask, n = W.nkports;
    nl_kport_t p[NL_KPORTS];
    memcpy(p, W.kports, sizeof p);
    int baud = W.kbaud, flags = W.kflags;
    SDL_UnlockMutex(W.mu);
    if (!ask) {
        kport_sel = -1;
        return;
    }
    if (kport_sel < 0 || kport_sel >= n || p[kport_sel].freeb < need) {   /* the default */
        kport_sel = -1;
        if (kport_pref >= 0 && kport_pref < n && p[kport_pref].freeb >= need)
            kport_sel = kport_pref;
        for (int i = n - 1; kport_sel < 0 && i >= 1; i--)
            if (p[i].freeb >= need)
                kport_sel = i;
        if (kport_sel < 0 && n && p[0].freeb >= need)
            kport_sel = 0;
    }
    if (!nk_begin(ctx, "kport", nk_rect(0, 0, (float)w, (float)h), NK_WINDOW_NO_SCROLLBAR)) {
        nk_end(ctx);
        return;
    }
    char t[120];
    nk_layout_row_dynamic(ctx, 22, 1);
    snprintf(t, sizeof t, "NIBLINK (%zu bytes) is not on the HP. Install it into:", libn - 8);
    nk_label(ctx, t, NK_TEXT_LEFT);
    nk_layout_row_dynamic(ctx, (float)h - (gx ? 106 : 80), 1);
    if (nk_group_begin(ctx, "kports", NK_WINDOW_BORDER)) {
        nk_layout_row_dynamic(ctx, 20, 1);
        for (int i = 0; i < n; i++) {
            int ok = p[i].freeb >= need;
            if (p[i].freeb < 0)
                snprintf(t, sizeof t, "port %d: ROM", p[i].num);
            else
                snprintf(t, sizeof t, "port %d: %ld bytes free%s%s", p[i].num, p[i].freeb,
                         i == 0 ? " (main memory)" : "", ok ? "" : ", too small");
            if (!ok)
                theme_disable(ctx, 1);
            if (nk_option_label(ctx, t, kport_sel == i) && ok)
                kport_sel = i;
            if (!ok)
                theme_disable(ctx, 0);
        }
        nk_group_end(ctx);
    }
    if (gx) {                           /* HP48GX: full or light */
        nk_layout_row_dynamic(ctx, 22, 1);
        snprintf(t, sizeof t, "Light: without compression (%zu bytes instead of %zu)", liten - 8, fulln - 8);
        nk_bool b = kport_lite;
        if (nk_checkbox_label(ctx, t, &b))
            kport_lite = b != 0;
    }
    nk_layout_row_dynamic(ctx, 26, 2);
    if (kport_auto >= 0 && kport_auto < n)
        fprintf(stderr, "kports: %d ports, default %d, test picks %d\n", n, kport_sel, kport_auto),
        kport_sel = kport_auto, kport_auto = -2;
    if (btn("Install", kport_sel >= 0) || kport_auto == -2) {
        kport_auto = -1;
        wreq_t r;
        memset(&r, 0, sizeof r);
        r.op = OP_KINSTALL;
        r.level = kport_sel;
        r.to = gx && kport_lite;
        r.baud = baud;
        r.flags = flags;
        kport_pref = kport_sel;
        SDL_LockMutex(W.mu);
        W.kask = 0;
        SDL_UnlockMutex(W.mu);
        submit(&r);
    }
    if (nk_button_label(ctx, "Cancel")) {
        SDL_LockMutex(W.mu);
        W.kask = 0;
        SDL_UnlockMutex(W.mu);
        req(OP_DISCONNECT);             /* the server ends (FINISH) */
    }
    nk_end(ctx);
}

/* its window closed (close button, Esc) = Cancel */
static void kport_cancel(void)
{
    SDL_LockMutex(W.mu);
    int ask = W.kask;
    W.kask = 0;
    SDL_UnlockMutex(W.mu);
    if (ask)
        req(OP_DISCONNECT);
}

/* the name dialog (ask_name), its own window: Enter or OK runs it, Esc or Cancel closes */
static void name_window(int w, int h, int ok)
{
    char t[64];
    if (!nameask.open)
        return;
    char t2[64] = "";
    if (nameask.total > 1)
        snprintf(t2, sizeof t2, "  (%d of %d)", nameask.total - nameask.nnext, nameask.total);
    if (nameask.kind == NA_RENAME)
        snprintf(t, sizeof t, "Rename the variable to:");
    else if (nameask.kind == NA_CRDIR)
        snprintf(t, sizeof t, "New directory here, named:");
    else
        snprintf(t, sizeof t, nameask.kind == NA_SAVE ? "Save level %ld on the PC as:%s" : "Store level %ld in the variable:%s",
                 nameask.level, t2);
    if (!nk_begin(ctx, "name", nk_rect(0, 0, (float)w, (float)h), NK_WINDOW_NO_SCROLLBAR)) {
        nk_end(ctx);
        return;
    }
    nk_layout_row_dynamic(ctx, 22, 1);
    nk_label(ctx, t, NK_TEXT_LEFT);
    nk_layout_row_dynamic(ctx, 26, 1);
    if (nameask.focus) {
        nk_edit_focus(ctx, NK_EDIT_FIELD);
        nameask.focus = 0;
    }
    nk_flags ev = nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, nameask.buf,
                                                 sizeof nameask.buf, nk_filter_default);
    nk_layout_row_dynamic(ctx, 26, 2);
    int go = btn("OK", ok && nameask.buf[0]) || ((ev & NK_EDIT_COMMITED) && ok && nameask.buf[0]);
    if (nk_button_label(ctx, "Cancel"))
        nameask.open = 0;
    if (go) {
        nameask.open = 0;
        if (nameask.kind == NA_SAVE)
            download(nameask.level, nameask.buf);
        else if (nameask.kind == NA_RENAME)
            rename_var(nameask.buf);
        else if (nameask.kind == NA_CRDIR)
            make_dir(nameask.buf);
        else {
            store_level(nameask.level, nameask.buf);
            ask_next();                 /* several levels: the next name */
        }
    }
    nk_end(ctx);
}

/* Backup (HP menu): tick HOME and ports -> one .zip in the PC pane's folder (OP_BACKUP) */

/* the calculators in the backup folder (bk.names) */
/* the connection's key: the device, Emu48's virtual cable as one name (its pty is new each time) */
static void conn_key(char *k, size_t n)
{
    SDL_LockMutex(W.mu);
    int virt = W.vname[0] && !strcmp(devedit, W.vname);
    SDL_UnlockMutex(W.mu);
    snprintf(k, n, "%s", virt ? NL_VPORT : devedit);
}

/* the calculator backed up last over this connection ("" none yet) */
static const char *calc_name(void)
{
    char k[512];
    conn_key(k, sizeof k);
    for (int i = 0; i < nbkconn; i++)
        if (!strcmp(bkconn[i].dev, k))
            return bkconn[i].name;
    return !nbkconn ? bkname : "";      /* (old prefs: one name for all) */
}

static void prefs_save(void);
static int prefs_frozen;                /* test runs: the user's prefs stay as they are */
static void calc_set(const char *name)  /* this connection's calculator: name (first in the list) */
{
    char k[512];
    int i = 0;
    conn_key(k, sizeof k);
    while (i < nbkconn && strcmp(bkconn[i].dev, k))
        i++;
    if (i == nbkconn) {                 /* a new connection: full, the oldest goes */
        if (nbkconn < BKCONN_MAX)
            nbkconn++;
        i = nbkconn - 1;
    }
    memmove(&bkconn[1], &bkconn[0], (size_t)i * sizeof bkconn[0]);
    snprintf(bkconn[0].dev, sizeof bkconn[0].dev, "%s", k);
    snprintf(bkconn[0].name, sizeof bkconn[0].name, "%s", name);
    if (!prefs_frozen)
        prefs_save();
}

static void bk_names(void)
{
    bslist_t l;
    char msg[NL_MSGLEN];
    bk.nnames = 0;
    if (bs_list(bkdir, &l, msg))
        return;
    for (int i = 0; i < l.n && bk.nnames < 16; i++)
        if (!bk.nnames || strcmp(bk.names[bk.nnames - 1], l.b[i].name)) {   /* newest first within a name */
            snprintf(bk.names[bk.nnames], sizeof bk.names[0], "%s", l.b[i].name);
            snprintf(bk.dates[bk.nnames++], sizeof bk.dates[0], "%s", l.b[i].date);
        }
    bs_list_free(&l);
}

/* the theme for theme_mode on every open window (Auto: again when the system's changes) */
static void theme_apply(void)
{
    theme_set(theme_mode);
    for (int k = 0; k < GW_N; k++)
        if (gw[k].ctx)
            theme_style(gw[k].ctx);
}

/* store 1: Back up ... (into the backup folder, only changes read); 0: Save to a file
   (.zip / .bak in the PC folder). port < 0: the choice of last time; else only that port */
static void backup_open(int port, int store)
{
    time_t now = time(NULL);
    struct tm tm;
    char f[64];
    wreq_t r;
    localtime_r(&now, &tm);
    if (port < 0)
        snprintf(f, sizeof f, "HP48_backup_%%Y-%%m-%%d_%%H%%M.zip");
    else
        snprintf(f, sizeof f, "HP48_port%d_%%Y-%%m-%%d_%%H%%M.zip", port);
    strftime(bk.buf, sizeof bk.buf, f, &tm);     /* no spaces (user) */
    bk_names();
    bk.store = store;
    bk.full = 0;
    snprintf(bk.name, sizeof bk.name, "%s", calc_name());  /* then the guess, unless typed meanwhile */
    bk.edited = 0;
    bk.guess[0] = 0;
    bk.guessing = 0;
    bk.home = port < 0 && bksel_home;   /* as last time (user); a port's own backup: that port alone */
    bk.mask = port >= 0 && port < 64 ? (uint64_t)1 << port : port < 0 ? (uint64_t)bksel_mask : 0;
    bk.open = bk.focus = 1;
    memset(&r, 0, sizeof r);    /* the ports listed fresh: one tick per port in the dialog */
    r.op = OP_PLIST;
    submit(&r);
    SDL_LockMutex(W.mu);
    W.tree_valid = 0;           /* HOME's size for the time estimate: its tree, hidden part too */
    SDL_UnlockMutex(W.mu);
    memset(&r, 0, sizeof r);
    r.op = OP_TREE;
    r.flags = HPDIR_HIDDEN;
    submit(&r);
    if (store && bkdir[0] && W.connected) { /* which calculator is this? from its contents */
        memset(&r, 0, sizeof r);
        r.op = OP_IBACKUP;
        r.sub = IBK_IDENTIFY;
        r.move = 1;
        r.mask = ~0ULL;
        snprintf(r.path, sizeof r.path, "%s", bkdir);
        snprintf(r.label, sizeof r.label, "%s", bk.name);
        SDL_LockMutex(W.mu);
        bk.gseq = W.bkg_seq;
        SDL_UnlockMutex(W.mu);
        bk.guessing = 1;
        submit(&r);
    }
}

static void backup_go(int again);
static void backup_save(void);
static wreq_t bk_lastq;                 /* the last incremental backup request */

/* the backup stopped: the HP doesn't look like the calculator named (W.bkwarn) */
static void bkwarn_window(int w, int h)
{
    char t[300];
    if (!nk_begin(ctx, "bkwarn", nk_rect(0, 0, (float)w, (float)h), NK_WINDOW_NO_SCROLLBAR)) {
        nk_end(ctx);
        return;
    }
    SDL_LockMutex(W.mu);
    char name[64], other[64];
    int pct = W.bkw_pct, opct = W.bkw_opct;
    snprintf(name, sizeof name, "%s", W.bkw_name);
    snprintf(other, sizeof other, "%s", W.bkw_other);
    SDL_UnlockMutex(W.mu);
    nk_layout_row_dynamic(ctx, 22, 1);
    if (pct == -2) {                    /* a new name, but the HP is one backed up before */
        snprintf(t, sizeof t, "This HP looks like %s: %d%% of it is in", other, opct);
        nk_label(ctx, t, NK_TEXT_LEFT);
        snprintf(t, sizeof t, "%s's latest backup. Back it up as %s?", other, other);
        nk_label(ctx, t, NK_TEXT_LEFT);
        snprintf(t, sizeof t, "(As %s: a new, separate calculator.)", name);
        nk_label(ctx, t, NK_TEXT_LEFT);
    } else {
        snprintf(t, sizeof t, "This HP doesn't look like %s:", name);
        nk_label(ctx, t, NK_TEXT_LEFT);
        snprintf(t, sizeof t, "only %d%% of it is in %s's latest backup.", pct, name);
        nk_label(ctx, t, NK_TEXT_LEFT);
        if (other[0]) {
            snprintf(t, sizeof t, "It looks like %s (%d%%).", other, opct);
            nk_label(ctx, t, NK_TEXT_LEFT);
        } else
            nk_spacing(ctx, 1);
    }
    nk_layout_row_dynamic(ctx, 28, other[0] ? 3 : 2);
    int a = 0;
    snprintf(t, sizeof t, pct == -2 ? "As %.40s (new)" : "As %.40s anyway", name);
    if (nk_button_label(ctx, t))
        a = 1;
    if (other[0]) {
        snprintf(t, sizeof t, "As %.40s", other);
        if (nk_button_label(ctx, t))
            a = 2;
    }
    if (nk_button_label(ctx, "Cancel"))
        a = 3;
    static int bkw_seen;                /* frames the dialog is up: the auto answer (tests) after a few, so
                                           the status line ("stopped, ...") is logged before the next job */
    if (bkw_auto && ++bkw_seen > 3)
        a = bkw_auto == 2 && !other[0] ? 3 : bkw_auto, bkw_auto = 0, bkw_seen = 0;
    if (a) {
        SDL_LockMutex(W.mu);
        W.bkwarn = 0;
        SDL_UnlockMutex(W.mu);
        if (a < 3) {
            wreq_t r = bk_lastq;
            r.over = a == 1;            /* anyway: no check; the other one: checked again */
            if (a == 2) {
                snprintf(r.label, sizeof r.label, "%s", other);
                calc_set(other);
            }
            bk_lastq = r;
            submit(&r);
        }
    }
    nk_end(ctx);
}

/* Backup > Back up again as "NAME": this connection's calculator and last time's choice, nothing asked
   (the first time: the dialog); the worker checks the HP's contents and may take another name */
static void backup_quick(void)
{
    if (!calc_name()[0] || !bkdir[0] || (!bksel_home && !bksel_mask)) {
        backup_open(-1, 1);
        return;
    }
    bk.store = 1;
    bk.full = 0;
    bk.home = bksel_home;
    bk.mask = (uint64_t)bksel_mask;
    snprintf(bk.name, sizeof bk.name, "%s", calc_name());
    backup_go(1);
}

static void backup_go(int again)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    if (!bk.store) {
        backup_save();
        return;
    }
    bksel_home = bk.home, bksel_mask = bk.mask;     /* next time the same */
    SDL_LockMutex(W.mu);                /* every listed port ticked: "all" (a card put in later too) */
    int all = W.ports_valid && W.ports.np > 0;
    for (int k = 0; all && k < W.ports.np; k++)
        if (W.ports.p[k].num < 64 && !(bk.mask >> W.ports.p[k].num & 1))
            all = 0;
    SDL_UnlockMutex(W.mu);
    if (all)
        bksel_mask = ~0ULL;
    r.op = OP_IBACKUP;                  /* into the backup folder, only changes read */
    r.sub = again ? IBK_AGAIN : 0;
    r.move = bk.home;
    r.mask = bk.mask;
    r.to = bk.full;
    snprintf(r.path, sizeof r.path, "%s", bkdir);
    snprintf(r.label, sizeof r.label, "%s", bk.name);
    r.tn = bkkeep;                      /* then all but the newest bkkeep of it deleted */
    bk_lastq = r;                       /* (the "doesn't look like" dialog sends it again) */
    calc_set(bk.name);                  /* (saves the prefs) */
    submit(&r);
}

/* Save to a file: one .zip (or HOME alone: .bak) in the PC folder, everything read */
static void backup_save(void)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_BACKUP;
    r.move = bk.home;
    r.mask = bk.mask;
    const char *e = strrchr(bk.buf, '.');
    const char *want = bk.home && !bk.mask ? ".bak" : ".zip";  /* HOME alone: one backup object */
    int l = e && (!strcasecmp(e, ".zip") || !strcasecmp(e, ".bak")) ? (int)(e - bk.buf) : (int)strlen(bk.buf);
    snprintf(r.path, sizeof r.path, "%s/%.*s%s", pcdir, l, bk.buf, want);
    pc_dirty = 1;
    submit(&r);
}

/* the Backup dialog's height for np listed ports (more: they scroll) */
#define BK_FIX 306
#define BK_FIX_SAVE 208
static int bk_height(int np)
{
    int f = bk.store ? BK_FIX : BK_FIX_SAVE;
    return np ? f + 27 * np : f;        /* none listed: one tick "all ports" */
}

/* Back up ...: which one it is (typed, picked, or guessed from its contents) */
static nk_flags bk_calc(void)
{
    char t[200], was[64];
    SDL_LockMutex(W.mu);
    if (bk.guessing && W.bkg_seq != bk.gseq) {  /* the guess is in */
        bk.guessing = 0;
        snprintf(bk.guess, sizeof bk.guess, "%s", W.bkg_name);
        bk.gpct = W.bkg_pct;
        if (!bk.edited) {
            int known = 0;
            for (int i = 0; i < bk.nnames; i++)
                known |= !strcmp(bk.names[i], bk.name);
            if (bk.guess[0])
                snprintf(bk.name, sizeof bk.name, "%s", bk.guess);
            else if (known)             /* not like the one of this connection: a name is asked */
                bk.name[0] = 0;
        }
    }
    SDL_UnlockMutex(W.mu);
    nk_layout_row_dynamic(ctx, 22, 1);
    nk_label(ctx, "Which calculator is this? Its backups are kept under its name.", NK_TEXT_LEFT);
    nk_layout_row_begin(ctx, NK_DYNAMIC, 26, 2);
    nk_layout_row_push(ctx, 0.62f);
    if (bk.focus) {
        nk_edit_focus(ctx, NK_EDIT_FIELD);
        bk.focus = 0;
    }
    snprintf(was, sizeof was, "%s", bk.name);
    nk_flags ev = nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, bk.name, sizeof bk.name,
                                                 nk_filter_default);
    nk_layout_row_push(ctx, 0.38f);
    if (nk_combo_begin_label(ctx, bk.nnames ? "Known ..." : "(none yet)", nk_vec2(200, 26.0f * (bk.nnames + 1)))) {
        nk_layout_row_dynamic(ctx, 22, 1);
        for (int i = 0; i < bk.nnames; i++)
            if (nk_combo_item_label(ctx, bk.names[i], NK_TEXT_LEFT))
                snprintf(bk.name, sizeof bk.name, "%s", bk.names[i]);
        nk_combo_end(ctx);
    }
    nk_layout_row_end(ctx);
    if (strcmp(was, bk.name))
        bk.edited = 1;
    int k = -1;
    for (int i = 0; i < bk.nnames; i++)
        if (!strcmp(bk.names[i], bk.name))
            k = i;
    if (bk.guessing)
        snprintf(t, sizeof t, "Checking which calculator this is ...");
    else if (bk.guess[0] && !strcmp(bk.guess, bk.name))
        snprintf(t, sizeof t, "It looks like %s: %d%% of it is in its latest backup.", bk.guess, bk.gpct);
    else if (bk.guess[0])
        snprintf(t, sizeof t, "Note: it looks like %s (%d%%).", bk.guess, bk.gpct);
    else if (bk.nnames)
        snprintf(t, sizeof t, "Not like any calculator backed up before: give it a name.");
    else
        snprintf(t, sizeof t, "The first backup: give it a name (e.g. HP48GX, Emu48).");
    nk_layout_row_dynamic(ctx, 22, 1);
    nk_label(ctx, t, NK_TEXT_LEFT);
    if (k >= 0)
        snprintf(t, sizeof t, "Latest backup of %s: %s. Only changes are read.", bk.names[k], bk.dates[k]);
    else if (bk.name[0])
        snprintf(t, sizeof t, "%s is new here: everything is read.", bk.name);
    else
        t[0] = 0;
    nk_label(ctx, t, NK_TEXT_LEFT);
    return ev;
}

/* its own window, open while bk.open (gw_sync fits its height to the ports listed):
   Back up ... (bk.store) or Save to a file */
static void backup_window(int w, int h, int ok)
{
    if (!bk.open)
        return;
    nk_flags ev = 0;
    int can;
    float bph = (float)h, bfix = (float)(bk.store ? BK_FIX : BK_FIX_SAVE);
    if (!nk_begin(ctx, "backup", nk_rect(0, 0, (float)w, bph), NK_WINDOW_NO_SCROLLBAR)) {
        nk_end(ctx);
        return;
    }
    if (bk.store)
        ev = bk_calc();
    else {
        {                               /* the name follows the ticks: HP48_HOME_....bak / HP48_backup_....zip */
            char *e = strrchr(bk.buf, '.');
            int alone = bk.home && !bk.mask;
            const char *want = alone ? ".bak" : ".zip";
            if (e && (!strcasecmp(e, ".zip") || !strcasecmp(e, ".bak")) && strcasecmp(e, want))
                memcpy(e, want, 5);
            const char *from = alone ? "HP48_backup_" : "HP48_HOME_", *to = alone ? "HP48_HOME_" : "HP48_backup_";
            size_t fl = strlen(from), tl = strlen(to), bl = strlen(bk.buf);
            if (!strncmp(bk.buf, from, fl) && bl - fl + tl < sizeof bk.buf) {
                memmove(bk.buf + tl, bk.buf + fl, bl - fl + 1);
                memcpy(bk.buf, to, tl);
            }
        }
        nk_layout_row_dynamic(ctx, 22, 1);
        nk_label(ctx, "File in the PC folder (everything is read):", NK_TEXT_LEFT);
        nk_layout_row_dynamic(ctx, 26, 1);
        if (bk.focus) {
            nk_edit_focus(ctx, NK_EDIT_FIELD);
            bk.focus = 0;
        }
        ev = nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, bk.buf, sizeof bk.buf,
                                            nk_filter_default);
    }
    SDL_LockMutex(W.mu);
    int np = W.ports_valid ? W.ports.np : 0;
    if (np) {                           /* only ports that are listed: no stale bits */
        uint64_t have = 0;
        for (int k = 0; k < np; k++)
            if (W.ports.p[k].num < 64)
                have |= (uint64_t)1 << W.ports.p[k].num;
        bk.mask &= have;
    }
    nk_layout_row_dynamic(ctx, 22, 1);
    nk_label(ctx, "What to include:", NK_TEXT_LEFT);
    nk_bool v = bk.home != 0;
    nk_checkbox_label(ctx, bk.store ? "HOME + flags (all variables, user keys, alarms, modes)"
                                    : bk.mask ? "HOME (all variables, as ARCHIVE) + flags"
                                              : "HOME (all variables, as ARCHIVE; a .bak has no flags)", &v);
    bk.home = v;
    if (np) {
        nk_layout_row_dynamic(ctx, bph - bfix > 27 ? bph - bfix : 27, 1);
        if (nk_group_begin(ctx, "bkports", NK_WINDOW_BORDER)) {
            for (int k = 0; k < np; k++) {
                const hpport_t *p = &W.ports.p[k];
                char t[120], sz[40];
                if (p->num > 63)
                    continue;
                snprintf(t, sizeof t, "port %d: %d object%s, %s%s", p->num, p->n, p->n == 1 ? "" : "s",
                         fmtsize(p->used, sz, sizeof sz), p->ram ? "" : " (ROM card)");
                v = (bk.mask >> p->num & 1) != 0;
                nk_layout_row_dynamic(ctx, 20, 1);
                nk_checkbox_label(ctx, t, &v);
                bk.mask = v ? bk.mask | (uint64_t)1 << p->num : bk.mask & ~((uint64_t)1 << p->num);
            }
            nk_group_end(ctx);
        }
        nk_layout_row_dynamic(ctx, 24, 3);
        nk_label(ctx, "Ports:", NK_TEXT_LEFT);
        if (nk_button_label(ctx, "All"))
            for (int k = 0; k < np; k++)
                if (W.ports.p[k].num < 64)
                    bk.mask |= (uint64_t)1 << W.ports.p[k].num;
        if (nk_button_label(ctx, "None"))
            bk.mask = 0;
    } else {
        v = bk.mask != 0;
        nk_checkbox_label(ctx, "all ports (listed when the backup starts)", &v);
        bk.mask = v ? ~(uint64_t)0 : 0;
    }
    {                                   /* the size and time: HOME's top entries + the ticked ports */
        long nib = 0;
        int items = 0, known = 1;
        char t[160], a[40], s1[32], s2[32];
        if (bk.home) {
            known = W.tree_valid;
            for (int i = 0; known && i < W.tree.n; i++)
                if (W.tree.e[i].depth == 0)
                    nib += W.tree.e[i].size;
            items++;
        }
        for (int k = 0; k < np; k++)
            if (W.ports.p[k].num < 64 && (bk.mask >> W.ports.p[k].num & 1))
                nib += W.ports.p[k].used, items += W.ports.p[k].n;
        if (!bk.home && !bk.mask)
            snprintf(t, sizeof t, "Nothing ticked");
        else if (!known || (!np && bk.mask))
            snprintf(t, sizeof t, "Size: reading ...");
        else
            snprintf(t, sizeof t, "%s: up to %s at 15360, %s at 9600 baud", fmtsize(nib, a, sizeof a),
                     fmt_s(xfer_s(nib, items, 15360), s1, sizeof s1), fmt_s(xfer_s(nib, items, 9600), s2, sizeof s2));
        nk_layout_row_dynamic(ctx, 22, 1);
        nk_label(ctx, t, NK_TEXT_LEFT);
    }
    SDL_UnlockMutex(W.mu);
    if (bk.store) {
        char t[PATH_MAX + 40];
        v = bk.full != 0;
        nk_layout_row_dynamic(ctx, 22, 1);
        nk_checkbox_label(ctx, "Read everything again (a check: the result is the same backup)", &v);
        bk.full = v;
        const struct nk_user_font *f = ctx->style.font;
        float fw = nk_widget_width(ctx) - 2 * ctx->style.text.padding.x -
                   f->width(f->userdata, f->height, "Folder:  (Settings > Backup)", 28);
        snprintf(t, sizeof t, "Folder: %s (Settings > Backup)", !bkdir[0] ? "none set" : path_fit(bkdir, fw, f));
        nk_label(ctx, t, NK_TEXT_LEFT);
        can = ok && bk.name[0] && bkdir[0] && (bk.home || bk.mask);
    } else
        can = ok && bk.buf[0] && !strchr(bk.buf, '/') && (bk.home || bk.mask);
    nk_layout_row_dynamic(ctx, 26, 2);
    int go = btn(bk.store ? "Back up" : "Save", can) || ((ev & NK_EDIT_COMMITED) && can);
    if (nk_button_label(ctx, "Cancel"))
        bk.open = 0;
    if (go) {
        bk.open = 0;
        backup_go(0);
    }
    nk_end(ctx);
}

/* the queued downloads: submit them, those over existing PC files once asked (dl_window); every frame */
static void dl_pump(void)
{
    struct stat st;
    if (dl_auto && !dlq.all)
        dlq.all = dl_auto;
    while (!dlq.asking && dlq.pos < dlq.n) {
        wreq_t *r = &dlq.r[dlq.pos];
        if (stat(r->path, &st) || dlq.all == 1) {
            r->over = 1;        /* (not there: harmless) */
            dlq.pos++;
        } else if (dlq.all == 2) {
            r->op = -1;         /* skipped */
            dlq.pos++;
        } else
            dlq.asking = 1;
    }
    if (!dlq.asking && dlq.n) {         /* all decided: in order */
        int skip = 0;
        for (int i = 0; i < dlq.n; i++)
            if (dlq.r[i].op >= 0)
                submit(&dlq.r[i]);
            else
                skip++;
        if (skip) {
            snprintf(W.status, sizeof W.status, "%d download%s skipped (the PC file exists)", skip, skip == 1 ? "" : "s");
            W.status_err = 0;
        }
        memset(&dlq, 0, sizeof dlq);
    }
}

/* a PC file exists: overwrite or skip; its own window, open while dlq.asking (closing it = Cancel) */
static void dl_window(int w, int h)
{
    if (!dlq.asking)
        return;
    if (!nk_begin(ctx, "download", nk_rect(0, 0, (float)w, (float)h), NK_WINDOW_NO_SCROLLBAR)) {
        nk_end(ctx);
        return;
    }
    char t[400];
    int a = -1;
    snprintf(t, sizeof t, "%s already exists in the PC folder.", fbase(dlq.r[dlq.pos].path));
    nk_layout_row_dynamic(ctx, 22, 1);
    nk_label(ctx, t, NK_TEXT_LEFT);
    nk_label(ctx, "Overwrite replaces it.", NK_TEXT_LEFT);
    nk_layout_row_dynamic(ctx, 28, 4);
    if (nk_button_label(ctx, "Overwrite")) a = 0;
    if (nk_button_label(ctx, "Overwrite all")) a = 1;
    if (nk_button_label(ctx, "Skip")) a = 2;
    if (nk_button_label(ctx, "Skip all")) a = 3;
    nk_layout_row_dynamic(ctx, 28, 1);
    if (nk_button_label(ctx, "Cancel")) {       /* nothing downloaded */
        memset(&dlq, 0, sizeof dlq);
        nk_end(ctx);
        return;
    }
    if (a >= 0) {
        if (a < 2)
            dlq.r[dlq.pos].over = 1;
        else
            dlq.r[dlq.pos].op = -1;
        dlq.all = a == 1 ? 1 : a == 3 ? 2 : 0;
        dlq.pos++;
        dlq.asking = 0;
        dl_pump();                      /* the next existing file: the window stays */
    }
    nk_end(ctx);
}

/* Restore (HP menu, or right click on a .zip): a backup .zip back onto the HP. HOME variable by
   variable (directories on both sides merged) or by ROM RESTORE; port objects into their ports.
   Whatever is on the HP already is asked once per restore, before anything is sent:
   Overwrite / Overwrite all / Skip / Skip all. */

static void restore_close(void)
{
    rs_free(&rs.s);
    free(rs.act);
    free(rs.clash);
    free(rs.ptick);
    free(rs.vtick);
    rs.act = rs.clash = rs.ptick = rs.vtick = NULL;
    rs.open = rs.quiet = 0;
}


static void restore_open(const char *path)
{
    char msg[NL_MSGLEN] = "";
    wreq_t r;
    restore_close();
    if (rs_load(path, &rs.s, msg)) {
        snprintf(W.status, sizeof W.status, "%s: %s", fbase(path), msg);
        W.status_err = 1;
        return;
    }
    int n = rs.s.nv + rs.s.np;
    rs.act = calloc((size_t)n + 1, 1);
    rs.clash = calloc((size_t)n + 1, 1);
    rs.ptick = malloc((size_t)rs.s.np + 1);
    rs.vtick = malloc((size_t)rs.s.nv + 1);
    if (!rs.act || !rs.clash || !rs.ptick || !rs.vtick) {
        restore_close();
        return;
    }
    memset(rs.ptick, 1, (size_t)rs.s.np + 1);
    memset(rs.vtick, 1, (size_t)rs.s.nv + 1);
    rs.flags = rs.s.flags != NULL;
    snprintf(rs.path, sizeof rs.path, "%s", path);
    snprintf(rs.name, sizeof rs.name, "%s", fbase(path));
    rs.home = rs.s.home ? 1 : 0;
    rs.hidden = 1;
    rs.ask = -1;
    rs.all = 0;
    rs.open = 1;
    SDL_LockMutex(W.mu);
    W.tree_valid = 0;                   /* HOME's tree with the hidden part, the ports fresh */
    SDL_UnlockMutex(W.mu);
    memset(&r, 0, sizeof r);
    r.op = OP_TREE;
    r.flags = HPDIR_HIDDEN | HPDIR_CRC;    /* CRCs: what is the same on the HP is left out */
    r.to = 1;
    submit(&r);
}

/* the one .zip selected in the PC pane, or NULL */
static const char *sel_zip(void)
{
    static char p[PATH_MAX + 300];
    int k = -1;
    for (int i = 0; i < npc; i++)
        if (pcmark[i] && !pcl[i].dir) {
            if (k >= 0)
                return NULL;
            k = i;
        }
    const char *e = k >= 0 ? strrchr(pcl[k].name, '.') : NULL;
    if (!e || (strcasecmp(e, ".zip") && strcasecmp(e, ".bak")))
        return NULL;
    snprintf(p, sizeof p, "%s/%s", pcdir, pcl[k].name);
    return p;
}

/* port object j: why it can't go back (NULL = it can); clash: 1 the name / number is there; W.mu held */
static const char *rs_pwhy(int j, int *clash, int *where)
{
    const rsport_t *x = &rs.s.p[j];
    *clash = 0;
    if (x->libnum == 0x6BB)
        return "NIBLINK runs: left as it is";
    const hpport_t *p = W.ports_valid ? hpport_find(&W.ports, x->port) : NULL;
    if (!p || !p->ram)
        return "that port is not here";
    for (int i = 0; i < W.ports.no; i++) {
        const hpent_t *o = &W.ports.o[i];
        int inport = i >= p->first && i < p->first + p->n;
        if (x->libnum >= 0 ? o->libnum == x->libnum
                           : inport && o->libnum < 0 && o->idlen == x->idlen && !memcmp(o->id, x->id, (size_t)x->idlen)) {
            if (o->size == x->n && x->n >= 14 && o->crc >= 0 &&   /* its own CRC (last 4 nibbles) the same */
                o->crc == (x->obj[x->n - 4] | x->obj[x->n - 3] << 4 | x->obj[x->n - 2] << 8 | x->obj[x->n - 1] << 12)) {
                *clash = 0;
                return "the same on the HP: left as it is";
            }
            *clash = 1;
            for (int k = 0; where && k < W.ports.np; k++)
                if (i >= W.ports.p[k].first && i < W.ports.p[k].first + W.ports.p[k].n)
                    *where = W.ports.p[k].num;
        }
    }
    return NULL;
}

static void rs_vpath(int i, char *b, size_t max)
{
    int v[64], n = 0;
    size_t k = 0;
    for (int j = i; j >= 0 && n < 64; j = rs.s.v[j].parent)
        v[n++] = j;
    b[0] = 0;
    while (n-- > 0 && k + 2 < max)
        k += (size_t)snprintf(b + k, max - k, "/%s", rs.s.v[v[n]].name);
}

static void restore_go(void)
{
    wreq_t r;
    int n = rs.s.nv + rs.s.np;
    rs_settle(&rs.s, rs.vtick, rs.act);
    memset(&r, 0, sizeof r);
    r.op = OP_RESTORE;
    r.rsflags = rs.flags && rs.s.flags;
    r.move = rs.s.home ? rs.home : 0;
    r.flags = dirflags();
    snprintf(r.path, sizeof r.path, "%s", rs.path);
    if (!(r.data = malloc((size_t)n + 1)))
        return;
    memcpy(r.data, rs.act, (size_t)n);
    r.ndata = n;
    submit(&r);
    restore_close();
}

/* decide the clashes from item k on: stops at the next one to ask (rs.ask) */
static void restore_resolve(int k)
{
    int n = rs.s.nv + rs.s.np;
    for (int i = k; i < n; i++) {
        if (!rs.clash[i] || (i < rs.s.nv && i != k && rs.s.v[i].parent >= 0 &&
                             (rs.act[rs.s.v[i].parent] & 15) != RA_MERGE))
            continue;                   /* inside a directory decided already */
        if (i < rs.s.nv)
            rs_settle(&rs.s, rs.vtick, rs.act);
        if (i < rs.s.nv && (rs.act[i] & 15) != RA_OVER)
            continue;
        if (rs.all) {
            if (rs.all == 2)
                rs.act[i] = RA_SKIP;
            continue;
        }
        rs.ask = i;
        return;
    }
    rs.ask = -1;
    restore_go();
}

/* Restore pressed: every item's action, then the asks */
static void restore_plan(void)
{
    int nv = rs.s.nv;
    if (rs.home == 1)
        rs_plan(&rs.s, &W.tree, rs.hidden, rs.vtick, rs.act, rs.clash);
    else
        for (int i = 0; i < nv; i++)
            rs.act[i] = RA_SKIP, rs.clash[i] = 0;
    for (int j = 0; j < rs.s.np; j++) {
        int c;
        const char *why = rs_pwhy(j, &c, NULL);
        rs.act[nv + j] = why || !rs.ptick[j] ? RA_SKIP : c ? RA_OVER : RA_NEW;
        rs.clash[nv + j] = (unsigned char)(!why && rs.ptick[j] && c);
    }
    rs.all = rs.auto_go;
    rs.auto_go = 0;
    restore_resolve(0);
}

/* HOME entry i is NAME in HOME's hidden directory (user keys, alarms: shown as one item each) */
static int rs_hidname(int i, const char *name)
{
    const rsvar_t *v = &rs.s.v[i];
    return v->parent >= 0 && !rs.s.v[v->parent].idlen && v->idlen == (int)strlen(name) &&
           !memcmp(v->id, name, strlen(name));
}

/* tick / untick entry i: its directory's contents with it, ticking it ticks its directories too;
   the user keys' CRC follows the user keys */
static void rs_tick(int i, int on)
{
    int nv = rs.s.nv, d = rs.s.v[i].depth;
    rs.vtick[i] = (unsigned char)on;
    for (int j = i + 1; j < nv && rs.s.v[j].depth > d; j++)
        rs.vtick[j] = (unsigned char)on;
    for (int p = rs.s.v[i].parent; on && p >= 0; p = rs.s.v[p].parent)
        rs.vtick[p] = 1;
    if (rs_hidname(i, "UserKeys"))
        for (int j = 0; j < nv; j++)
            if (rs.s.v[j].parent == rs.s.v[i].parent && rs_hidname(j, "UserKeys.CRC"))
                rs.vtick[j] = (unsigned char)on;
    int hd = -1;                        /* the hidden directory ticked = rs.hidden */
    for (int j = 0; j < nv; j++)
        if (!rs.s.v[j].idlen && rs.s.v[j].isdir && rs.s.v[j].parent < 0)
            hd = j;
    rs.hidden = hd >= 0 && rs.vtick[hd];
}

/* HOME's entries with a tick each (rs.home 1) */
static void rs_vars(float gh)
{
    char t[400], sz[40];
    nk_layout_row_dynamic(ctx, gh, 1);
    if (!nk_group_begin(ctx, "rsvars", NK_WINDOW_BORDER))
        return;
    for (int i = 0; i < rs.s.nv; i++) {
        const rsvar_t *v = &rs.s.v[i];
        const char *lab = v->name;
        if (rs_hidname(i, "UserKeys.CRC"))
            continue;                   /* (with the user keys) */
        if (!v->idlen && v->isdir)
            lab = "(hidden directory)";
        else if (rs_hidname(i, "UserKeys"))
            lab = "User keys";
        else if (rs_hidname(i, "Alarms"))
            lab = "Alarms (merged)";
        snprintf(t, sizeof t, "%*s%s%s  %s", 3 * v->depth, "", lab, v->isdir && v->idlen ? "/" : "",
                 fmtsize(v->size, sz, sizeof sz));
        nk_layout_row_dynamic(ctx, 20, 1);
        if (rs_hidname(i, "Alarms"))
            tip(nk_widget_bounds(ctx), "The HP's alarms stay, the backup's missing ones are added; "
                                       "one-time alarms already past due are left out");
        nk_bool on = rs.vtick[i] != 0;
        if (nk_checkbox_label(ctx, t, &on) && (on != 0) != (rs.vtick[i] != 0))
            rs_tick(i, on);
    }
    nk_group_end(ctx);
}

/* its own window, open while rs.open (closing it = Cancel) */
static void restore_window(int w, int h, int ok)
{
    char t[400], sz[40];
    if (!rs.open)
        return;
    float ph = (float)h;
    if (!nk_begin(ctx, "restore", nk_rect(0, 0, (float)w, ph), NK_WINDOW_NO_SCROLLBAR)) {
        nk_end(ctx);
        return;
    }
    SDL_LockMutex(W.mu);
    int ready = W.tree_valid && W.ports_valid;
    if (rs.ask >= 0) {                  /* already on the HP: ask */
        int i = rs.ask, a = -1;
        nk_layout_row_dynamic(ctx, 22, 1);
        if (i < rs.s.nv) {
            const rsvar_t *v = &rs.s.v[i];
            rs_vpath(i, t, sizeof t);
            char line[500];
            snprintf(line, sizeof line, "%s is on the HP already.", t);
            nk_label(ctx, line, NK_TEXT_LEFT);
            nk_label(ctx, rs.act[i] & RA_HPDIR ? "Overwrite purges the directory there with all it holds."
                          : v->isdir ? "Overwrite purges the variable there, then stores the directory."
                                     : "Overwrite replaces it.", NK_TEXT_LEFT);
        } else {
            const rsport_t *x = &rs.s.p[i - rs.s.nv];
            int c, where = x->port;
            rs_pwhy(i - rs.s.nv, &c, &where);
            char line[500];
            if (x->libnum >= 0)
                snprintf(line, sizeof line, "Library %d (%s) is in port %d already.", x->libnum, x->name, where);
            else
                snprintf(line, sizeof line, "Port %d holds a backup %s already.", x->port, x->name);
            nk_label(ctx, line, NK_TEXT_LEFT);
            nk_label(ctx, x->libnum >= 0 ? "Overwrite purges that library first (no warm start)."
                                         : "Overwrite replaces it.", NK_TEXT_LEFT);
        }
        nk_layout_row_dynamic(ctx, 28, 4);
        if (btn("Overwrite", ok)) a = 0;
        if (btn("Overwrite all", ok)) a = 1;
        if (btn("Skip", ok)) a = 2;
        if (btn("Skip all", ok)) a = 3;
        nk_layout_row_dynamic(ctx, 28, 1);
        int cancel = nk_button_label(ctx, "Cancel");
        if (a >= 0) {
            if (a >= 2)
                rs.act[i] = RA_SKIP;
            rs.all = a == 1 ? 1 : a == 3 ? 2 : 0;
            restore_resolve(i + 1);
        }
        SDL_UnlockMutex(W.mu);
        if (cancel)
            restore_close();
        nk_end(ctx);
        return;
    }
    nk_layout_row_dynamic(ctx, 20, 1);
    snprintf(t, sizeof t, "Restore from %s:", rs.name);
    nk_label(ctx, t, NK_TEXT_LEFT);
    if (rs.s.home) {
        int top = 0, dirs = 0;
        for (int i = 0; i < rs.s.nv; i++)
            top += rs.s.v[i].depth == 0 && !rs.s.v[i].hidden, dirs += rs.s.v[i].isdir;
        snprintf(t, sizeof t, "HOME: %d variables, %d in all (%d directories), %s", top, rs.s.nv, dirs,
                 fmtsize(rs.s.homen, sz, sizeof sz));
        nk_label(ctx, t, NK_TEXT_LEFT);
        if (nk_option_label(ctx, "leave HOME as it is", rs.home == 0)) rs.home = 0;
        if (nk_option_label(ctx, "variable by variable into HOME (no warm start)", rs.home == 1)) rs.home = 1;
        if (nk_option_label(ctx, "replace HOME by ROM RESTORE (warm start: NLSRV ends)", rs.home == 2)) rs.home = 2;
        if (rs.home == 1) {
            nk_layout_row_dynamic(ctx, 22, 3);
            nk_label(ctx, "Variables:", NK_TEXT_LEFT);
            if (nk_button_label(ctx, "All"))
                for (int i = 0; i < rs.s.nv; i++)
                    rs_tick(i, 1);
            if (nk_button_label(ctx, "None"))
                for (int i = 0; i < rs.s.nv; i++)
                    rs_tick(i, 0);
            float vh = (ph - 20.0f * 9 - 88 - 22) * (rs.s.np ? 0.6f : 0.85f);
            rs_vars(vh > 80 ? vh : 80);
            nk_layout_row_dynamic(ctx, 20, 1);
        } else if (rs.home == 2)
            nk_label_colored(ctx, "RESTORE replaces all of HOME: variables made since the backup are lost.",
                             NK_TEXT_LEFT, pal[C_NOTE]);
        else
            nk_spacing(ctx, 1);
        if (rs.s.odd) {
            snprintf(t, sizeof t, "%d entries older than the hidden directory are left out.", rs.s.odd);
            nk_label_colored(ctx, t, NK_TEXT_LEFT, pal[C_DIM]);
        }
    }
    if (rs.s.flags) {
        nk_bool fv = rs.flags != 0;
        nk_checkbox_label(ctx, "Flags (modes and settings, STOF)", &fv);
        rs.flags = fv;
    }
    nk_label(ctx, rs.s.np ? "Port objects (each into its port):" : "No port objects.", NK_TEXT_LEFT);
    float used = 20.0f * 9 + 88 + (rs.s.flags ? 20 : 0);
    if (rs.s.home && rs.home == 1) {
        float vh = (ph - 20.0f * 9 - 88 - 22) * (rs.s.np ? 0.6f : 0.85f);
        used += 22 + (vh > 80 ? vh : 80) + 4;
    }
    nk_layout_row_dynamic(ctx, ph - used > 60 ? ph - used : 60, 1);
    if (nk_group_begin(ctx, "rsports", NK_WINDOW_BORDER)) {
        for (int j = 0; j < rs.s.np; j++) {
            const rsport_t *x = &rs.s.p[j];
            int c = 0;
            const char *why = ready ? rs_pwhy(j, &c, NULL) : NULL;
            if (x->libnum >= 0)
                snprintf(t, sizeof t, "%s  library %d, %s%s%s", x->file, x->libnum, fmtsize(x->n, sz, sizeof sz),
                         why ? ": " : c ? ": on the HP already" : "", why ? why : "");
            else
                snprintf(t, sizeof t, "%s  backup, %s%s%s", x->file, fmtsize(x->n, sz, sizeof sz),
                         why ? ": " : c ? ": on the HP already" : "", why ? why : "");
            nk_layout_row_dynamic(ctx, 20, 1);
            if (why)
                nk_label_colored(ctx, t, NK_TEXT_LEFT, pal[C_FAINT]);
            else {
                nk_bool v = rs.ptick[j] != 0;
                nk_checkbox_label(ctx, t, &v);
                rs.ptick[j] = (unsigned char)v;
            }
        }
        nk_group_end(ctx);
    }
    nk_layout_row_dynamic(ctx, 20, 1);
    nk_label_colored(ctx, ready ? "What is on the HP already is asked before anything is sent."
                                : W.busy ? "reading HOME's tree and the ports ..." : "no listing (connect)",
                     NK_TEXT_LEFT, pal[C_DIM]);
    int any = rs.home != 0 || (rs.flags && rs.s.flags);
    for (int j = 0; j < rs.s.np && !any; j++)
        any = rs.ptick[j];
    nk_layout_row_dynamic(ctx, 28, 2);
    int go = btn("Restore", ok && ready && any) || (rs.auto_go && ok && ready && !W.busy);
    int cancel = nk_button_label(ctx, "Cancel");
    if (go)
        restore_plan();
    SDL_UnlockMutex(W.mu);
    if (cancel)
        restore_close();
    nk_end(ctx);
}

/* the selected PC files into where the HP pane is open: /portN or the current directory */
static void upload_here(void)
{
    if (W.port >= 0) {
        pinst_req(W.port);
        return;
    }
    for (int i = 0; i < npc; i++)
        if (pcmark[i] && !pcl[i].dir) {
            char p[PATH_MAX + 300];
            snprintf(p, sizeof p, "%s/%s", pcdir, pcl[i].name);
            upload_store(p);
        }
}

static float textw(const char *t)
{
    const struct nk_user_font *f = ctx->style.font;
    return f->width(f->userdata, f->height, t, (int)strlen(t));
}

/* a row's tooltip with its whole name, type and size once the name cell nc or the type cell tc
   (w 0: none) cuts them; rb = the row */
static void row_tip(struct nk_rect rb, struct nk_rect nc, const char *name, struct nk_rect tc,
                    const char *ty, long nib)
{
    float pad = 2 * ctx->style.selectable.padding.x + 2;
    char t[400], f[32];
    if (textw(name) + pad <= nc.w && (tc.w <= 0 || textw(ty) + pad <= tc.w))
        return;
    if (tc.w > 0)
        snprintf(t, sizeof t, "%s   %s   %s", name, ty, fmtsize(nib, f, sizeof f));
    else
        snprintf(t, sizeof t, "%s   %s", name, fmtsize(nib, f, sizeof f));
    tip(rb, t);
}

/* /portN: .. back to /, then its libraries and backup objects in port order; W.mu held */
static void port_rows(struct nk_rect gb, int ok)
{
    char lab[256], ty[64];
    int dbl;
    nk_bool sel = 0;
    const hpport_t *p = hpport_find(&W.ports, W.port);
    static const hpent_t *seen;
    if (W.ports.o != seen) {            /* a new listing: no highlighted row */
        portsel = -1;
        seen = W.ports.o;
    }
    nk_layout_row_dynamic(ctx, 20, 1);
    if (row_press(gb, DR_NONE, -1, "..", &dbl) && dbl && ok)
        port_req(-1);
    nk_selectable_label(ctx, "..", NK_TEXT_LEFT, &sel);
    if (!p) {
        nk_label(ctx, W.ports_valid ? "port gone" : "...", NK_TEXT_LEFT);
        return;
    }
    for (int i = 0; i < p->n; i++) {
        const hpent_t *e = &W.ports.o[p->first + i];
        struct nk_color g = pal[C_TEXT];
        if (e->libnum >= 0) {
            snprintf(lab, sizeof lab, "%d: %s", e->libnum, e->idlen ? e->name : "(no title)");
            snprintf(ty, sizeof ty, e->attached ? "Library, attached" : "Library");
        } else {
            snprintf(lab, sizeof lab, "%s", e->name);
            snprintf(ty, sizeof ty, "Backup: %s", hp_typename(0x02000 | (e->inner & 0xFFF)));
        }
        sel = portsel == p->first + i;
        nk_layout_row_begin(ctx, NK_DYNAMIC, 20, 3);
        nk_layout_row_push(ctx, 0.5f);
        struct nk_rect rb = nk_widget_bounds(ctx), nc = rb;
        rb.w = gb.w;
        if (nk_input_is_mouse_hovering_rect(&ctx->input, gb) &&
            nk_input_mouse_clicked(&ctx->input, NK_BUTTON_RIGHT, rb) &&
            !on_menu(ctx->input.mouse.buttons[NK_BUTTON_RIGHT].clicked_pos.x,
                     ctx->input.mouse.buttons[NK_BUTTON_RIGHT].clicked_pos.y))
            portsel = p->first + i, pcfocus = 0, hpfocus = pvfocus = DR_PORT;
        if (row_press(gb, DR_PORT, p->first + i, lab, &dbl)) {
            portsel = p->first + i;
            pcfocus = 0, hpfocus = pvfocus = DR_PORT;
            if (dbl && ok)              /* download, as from a directory */
                pget_req(p->first + i, 1);
        }
        nk_selectable_label(ctx, lab, NK_TEXT_LEFT, &sel);
        nk_layout_row_push(ctx, 0.25f);
        struct nk_rect tc = nk_widget_bounds(ctx);
        nk_label_colored(ctx, ty, NK_TEXT_LEFT, g);
        size_cols(e->size, 0.25f, g);
        nk_layout_row_end(ctx);
        row_tip(rb, nc, lab, tc, ty, e->size);
        /* Move to... (libraries: copy + purge + into use there), Copy to... for backups only (a
           second library copy would only count after a warm start): the picker chooses the port */
        if (ctx_menu(nk_vec2(220, 188), rb)) {
            nk_layout_row_dynamic(ctx, 22, 1);
            if (mitem("Preview", 1))
                pv_open();
            if (e->libnum >= 0 && mitem("Debug a command ...", ok))
                lc_open(W.port, e->libnum);
            if (mitem("Download to the PC", ok))
                pget_req(p->first + i, 1);
            if (mitem("Recall to the stack", ok))
                pget_req(p->first + i, 0);
            if (mitem("Move to ...", ok))
                pick_port(e, W.port, 1);
            if (e->libnum < 0 && mitem("Copy to ...", ok))
                pick_port(e, W.port, 0);
            if (mitem("Up (/)", ok))
                port_req(-1);
            if (mitem("Properties ...", 1))
                props_open();
            nk_contextual_end(ctx);
        }
    }
}

/* Download (button, HP menu, Cmd+D): something to download: the selection, else stack level 1; W.mu held */
static int dl_can(void)
{
    int dl = 0;
    if (W.port >= 0)
        dl = portsel >= 0 && portsel < W.ports.no;
    else if (hpfocus == DR_DIR)
        for (int i = 0; i < W.dir.n && i < DIRMAX && !dl; i++)
            dl = dirmark[i] && W.dir.e[i].idlen;
    else
        dl = W.depth >= 1;
    return dl;
}

static void download_sel(void)
{
    SDL_LockMutex(W.mu);
    long depth = W.depth;
    int stk = W.port < 0 && hpfocus != DR_DIR;
    if (W.port >= 0)
        pget_req(portsel, 1);
    else if (!stk)
        vars_marked(OP_VGET);
    SDL_UnlockMutex(W.mu);
    if (stk)
        download_marked(depth);
}

/* Copy / Paste: the selected stack level as text to the clipboard, the clipboard's text onto the stack */
static void stk_copy(void)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_COPY;
    r.level = stksel >= 0 && stksel < WSTK_MAX && stkmark[stksel] ? stksel + 1 : 1;
    submit(&r);
}

static void stk_paste(void)
{
    char *t = SDL_GetClipboardText();
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_PASTE;
    r.data = t && *t ? utf8_to_hp(t, &r.ndata) : NULL;
    SDL_free(t);
    if (r.data)
        submit(&r);
}

static struct nk_rect conn_rect, crumb_rect;
static void hp_path(char *t, size_t n);
static void hp_pane(float h)
{
    char lab[256], t[64];
    int connected;
    if (!nk_group_begin(ctx, "HP", NK_WINDOW_BORDER | NK_WINDOW_NO_SCROLLBAR))
        return;
    SDL_LockMutex(W.mu);
    connected = W.connected;
    SDL_UnlockMutex(W.mu);
    nk_layout_row_begin(ctx, NK_DYNAMIC, 24, 3);
    nk_layout_row_push(ctx, 0.66f);
    conn_rect = nk_widget_bounds(ctx);  /* the pill + button: their own window on top (conn_window) */
    nk_spacing(ctx, 1);
    SDL_LockMutex(W.mu);
    connected = W.connected;
    nk_layout_row_push(ctx, 0.14f);
    if (btnt("Refresh", connected && !W.busy, tipk("read the HP's stack and directory again", AC_REFRESH))) {
        SDL_UnlockMutex(W.mu);
        req(OP_VIEWS);
        SDL_LockMutex(W.mu);
    }
    nk_layout_row_push(ctx, 0.20f);
    if (btnt("<< Download", connected && !W.busy && dl_can(),
             tipk("the selected variables or port objects to the PC folder; nothing selected: stack level 1", AC_DOWNLOAD))) {
        SDL_UnlockMutex(W.mu); download_sel(); SDL_LockMutex(W.mu);
    }
    nk_layout_row_end(ctx);
    /* the breadcrumbs: their own window on top (crumb_window), as the pill */
    nk_layout_row_dynamic(ctx, 24, 1);
    crumb_rect = nk_widget_bounds(ctx);
    nk_label(ctx, "", NK_TEXT_LEFT);
    /* directory */
    nk_layout_row_dynamic(ctx, h - 88, 1);  /* the rest: the stack has its own window */
    struct nk_rect gb = nk_widget_bounds(ctx);
    rect_dir = gb;
    hp_path(t, sizeof t);               /* for Reorder's title */
    if (nk_group_begin(ctx, "dir", NK_WINDOW_BORDER)) {
        row_hit = 0;
        if (dir_scroll_to >= 0) {       /* arrow keys: the selected row into view */
            nk_uint sx, sy;
            float rh = 20 + ctx->style.window.spacing.y, y = rh * (float)(dir_scroll_to + (W.port >= 0 || W.pathn != 0));
            float vh = nk_window_get_content_region(ctx).h - 2 * ctx->style.window.group_padding.y;
            nk_group_get_scroll(ctx, "dir", &sx, &sy);
            if (y < (float)sy)
                nk_group_set_scroll(ctx, "dir", sx, (nk_uint)y);
            else if (y + rh > (float)sy + vh)
                nk_group_set_scroll(ctx, "dir", sx, (nk_uint)(y + rh - vh));
            dir_scroll_to = -1;
        }
        int n = W.dir_valid ? (W.dir.n < DIRMAX ? W.dir.n : DIRMAX) : 0, ok = connected && !W.busy;
        static const hpent_t *seen;
        if (W.dir.e != seen) {          /* a new listing: no selection (after a drag: the moved ones) */
            memset(dirmark, 0, sizeof dirmark);
            dirsel = -1;
            seen = W.dir.e;
            dir_resel(n);
        }
        if (W.port >= 0) {              /* /portN: no variables */
            n = 0;
            memset(dirmark, 0, sizeof dirmark);
            port_rows(gb, ok);
        } else if (!W.dir_valid) {
            nk_layout_row_dynamic(ctx, 20, 1);
            nk_label(ctx, connected ? "..." : "connect to list", NK_TEXT_LEFT);
        } else if (W.pathn != 0) {      /* ..: UPDIR (double click) */
            int dbl;
            nk_bool sel = 0;
            nk_layout_row_dynamic(ctx, 20, 1);
            if (row_press(gb, DR_NONE, -1, "..", &dbl) && dbl && ok)
                cd_req(CD_UP);
            nk_selectable_label(ctx, "..", NK_TEXT_LEFT, &sel);
        }
        for (int i = 0; i < n; i++) {
            const hpent_t *e = &W.dir.e[i];
            int dbl, isdir = e->prolog == 0x02A96;
            nk_bool sel = dirmark[i];
            struct nk_color g = e->hidden ? pal[C_HIDDEN] : pal[C_TEXT];
            int hd = hiddir(i), named = ok && e->idlen;
            snprintf(lab, sizeof lab, "%s%s", e->idlen ? e->name : hd ? "-" : "(null name)", isdir ? "/" : "");
            nk_layout_row_begin(ctx, NK_DYNAMIC, 20, 3);
            nk_layout_row_push(ctx, 0.5f);
            struct nk_rect rb = nk_widget_bounds(ctx), nc = rb;
            rb.w = gb.w;
            dir_ry[i] = rb.y;
            if (row_rclick(gb, dirmark, n, i, &dirsel))
                pcfocus = 0, hpfocus = pvfocus = DR_DIR;
            if (row_press(gb, DR_DIR, i, lab, &dbl)) {
                sel_click(dirmark, n, i, &dirsel);
                pcfocus = 0, hpfocus = pvfocus = DR_DIR;
                purge_arm = 0;
                if (dbl && ok)                  /* directory: open; else download (never evaluate) */
                    var_req(isdir ? OP_CD : OP_VGET, i);
            }
            gray_selectable(lab, &sel, e->hidden);
            nk_layout_row_push(ctx, 0.25f);
            struct nk_rect tc = nk_widget_bounds(ctx);
            nk_label_colored(ctx, hp_typename(e->prolog), NK_TEXT_LEFT, g);
            size_cols(e->size, 0.25f, g);
            nk_layout_row_end(ctx);
            row_tip(rb, nc, lab, tc, hp_typename(e->prolog), e->size);
            if (ctx_menu(nk_vec2(240, 508), rb)) {
                char m[64];
                nk_layout_row_dynamic(ctx, 22, 1);
                if (isdir && (e->idlen || hd) && mitem("Open", ok))
                    var_req(OP_CD, i);
                if (mitem("Preview", named))
                    pv_open();
                if (!isdir && mitem("Debug", ok && e->idlen)) {
                    unsigned char id[128];
                    int l = e->idlen < 128 ? e->idlen : 127;
                    memcpy(id, e->id, (size_t)l);
                    SDL_UnlockMutex(W.mu); dbg_start(id, l, -1, 0, 0); SDL_LockMutex(W.mu);
                }
                if (mitem("Download to the PC", named))
                    vars_marked(OP_VGET);
                if (mitem("Download as text", named && text_ok(e->prolog)))
                    vars_text();
                if (mitem("Recall to the stack", named))
                    vars_marked(OP_RCL);
                if (mitem("Move to ...", named))
                    pick_vars(1);
                if (mitem("Copy to ...", named))
                    pick_vars(0);
                if (mitem("Rename ...", ok && e->idlen && W.port < 0 && nmarked(dirmark, n) <= 1))
                    ask_rename(e);
                if (mitem("New directory ...", ok && W.port < 0))
                    ask_crdir();
                snprintf(m, sizeof m, purge_arm ? "Purge: sure?" : "Purge");
                if (arm_item(m, &purge_arm, named))
                    vars_marked(OP_PURGE);
                if (mitem("Reorder ...", ok && W.port < 0))
                    ro_open(t);
                if (mitem("Undo reorder", und_ok())) {
                    SDL_UnlockMutex(W.mu); und_run(); SDL_LockMutex(W.mu);
                }
                if (W.pathn != 0 && mitem("Up (UPDIR)", ok))
                    cd_req(CD_UP);
                if (W.pathn != 0 && mitem("HOME", ok))
                    cd_req(CD_HOME);
                sel_items();
                nk_contextual_end(ctx);
            }
        }
        dir_at = -1;                    /* a drag inside the list: where the rows would go */
        struct nk_vec2 mp = ctx->input.mouse.pos;
        if (drag.active && drag.src == DR_DIR && drag.win == GW_MAIN && n > 0 && ok &&
            NK_INBOX(mp.x, mp.y, gb.x, gb.y, gb.w, gb.h)) {
            float sp = ctx->style.window.spacing.y, ly;
            dir_at = n;
            for (int i = 0; i < n; i++)
                if (mp.y < dir_ry[i] + 10) {
                    dir_at = i;
                    break;
                }
            ly = dir_at < n ? dir_ry[dir_at] - sp / 2 : dir_ry[n - 1] + 20 + sp / 2;
            struct nk_rect cl = nk_window_get_content_region(ctx);
            nk_stroke_line(nk_window_get_canvas(ctx), cl.x, ly, cl.x + cl.w, ly, 2, pal[C_LINK]);
            nk_uint sx, sy;             /* near the top or bottom edge: scroll a row */
            nk_group_get_scroll(ctx, "dir", &sx, &sy);
            if (mp.y < gb.y + 20 && sy > 0)
                nk_group_set_scroll(ctx, "dir", sx, sy > 22 ? sy - 22 : 0);
            else if (mp.y > gb.y + gb.h - 20) {
                float all = (20 + sp) * (float)(n + (W.pathn != 0)), vh = cl.h - 2 * ctx->style.window.group_padding.y;
                if ((float)sy + vh < all)
                    nk_group_set_scroll(ctx, "dir", sx, sy + 22);
            }
        }
        if (blank_press(gb, 28))
            memset(dirmark, 0, sizeof dirmark), dirsel = -1, portsel = -1;
        nk_group_end(ctx);
    }
    SDL_UnlockMutex(W.mu);
    nk_group_end(ctx);
}

/* ---- the stack window: as on the HP, level 1 at the bottom, the command line under it. Typing
 * goes to the command line; an empty line: Enter DUP (PICK of a selected level), Backspace DROP,
 * Right SWAP, Up/Down select a level. << >> -> become « » → as they are typed ---- */
static void stw_show(int on)
{
    SDL_LockMutex(W.mu);
    int read = on && !W.stk_text && W.connected;
    W.stk_text = stw.open = on;
    SDL_UnlockMutex(W.mu);
    if (read)                           /* closed, the levels' text wasn't read: read it now */
        req(OP_STACK);
}

/* the command line's cursor and selection (runes): Nuklear keeps them in the window */
static struct nk_window *stw_nw(void)
{
    return gw[GW_STK].ctx ? nk_window_find(gw[GW_STK].ctx, "stkwin") : NULL;
}

static int utf8_runes(const char *s, int n)
{
    int k = 0;
    for (int i = 0; i < n; i++)
        k += ((unsigned char)s[i] & 0xC0) != 0x80;
    return k;
}

static int utf8_off(const char *s, int n, int rune)    /* the byte offset of rune number rune */
{
    int i = 0;
    for (; i < n && rune > 0; rune--)
        for (i++; i < n && ((unsigned char)s[i] & 0xC0) == 0x80; i++)
            ;
    return i;
}

static void stw_set(const char *t)      /* the whole line, the cursor at its end */
{
    struct nk_window *nw = stw_nw();
    snprintf(stw.line, sizeof stw.line, "%s", t);
    stw.len = (int)strlen(stw.line);
    if (nw)
        nw->edit.cursor = nw->edit.sel_start = nw->edit.sel_end = utf8_runes(stw.line, stw.len);
}

/* typed or picked text at the cursor (over the selection) */
static void stw_insert(const char *s)
{
    static const char *const sp[][2] = { { "<<", "\xC2\xAB" }, { ">>", "\xC2\xBB" }, { "->", "\xE2\x86\x92" },
                                         { "<=", "\xE2\x89\xA4" }, { ">=", "\xE2\x89\xA5" }, { "<>", "\xE2\x89\xA0" } };
    struct nk_window *nw = stw_nw();
    int nr = utf8_runes(stw.line, stw.len), cur = nw ? nw->edit.cursor : nr;
    int n = (int)strlen(s);
    if (cur > nr || cur < 0)
        cur = nr;
    if (nw && nw->edit.sel_start != nw->edit.sel_end) {
        int a = nw->edit.sel_start < nw->edit.sel_end ? nw->edit.sel_start : nw->edit.sel_end;
        int b = nw->edit.sel_start ^ nw->edit.sel_end ^ a;
        int ba = utf8_off(stw.line, stw.len, a), bb = utf8_off(stw.line, stw.len, b);
        memmove(stw.line + ba, stw.line + bb, (size_t)(stw.len - bb));
        stw.len -= bb - ba;
        cur = a;
    }
    int b = utf8_off(stw.line, stw.len, cur);
    if (stw.len + n >= (int)sizeof stw.line)
        return;
    memmove(stw.line + b + n, stw.line + b, (size_t)(stw.len - b));
    memcpy(stw.line + b, s, (size_t)n);
    stw.len += n;
    cur += utf8_runes(s, n);
    int done = 0;
    if (cur >= 3) {                     /* the ROM's names: \pi \GS \<= ... (as in transfer files) */
        int x = utf8_off(stw.line, stw.len, cur - 3), y = utf8_off(stw.line, stw.len, cur), c;
        if (y - x == 3 && stw.line[x] == '\\' && (c = hp_from_code(stw.line + x + 1)) >= 0) {
            unsigned char hc = (unsigned char)c;
            char *u = hp_to_utf8(&hc, 1);
            int m = u ? (int)strlen(u) : 0;
            if (m && stw.len - 3 + m < (int)sizeof stw.line) {
                memmove(stw.line + x + m, stw.line + y, (size_t)(stw.len - y));
                memcpy(stw.line + x, u, (size_t)m);
                stw.len += m - 3;
                cur -= 2;
                done = 1;
            }
            free(u);
        }
    }
    if (cur >= 2 && !done) {            /* the ASCII spellings of the HP's characters */
        int x = utf8_off(stw.line, stw.len, cur - 2), y = utf8_off(stw.line, stw.len, cur);
        for (int i = 0; y - x == 2 && i < (int)(sizeof sp / sizeof *sp); i++)
            if (!memcmp(stw.line + x, sp[i][0], 2)) {
                int m = (int)strlen(sp[i][1]);
                memmove(stw.line + x + m, stw.line + y, (size_t)(stw.len - y));
                memcpy(stw.line + x, sp[i][1], (size_t)m);
                stw.len += m - 2;
                cur--;
                break;
            }
    }
    stw.line[stw.len] = 0;
    if (nw)
        nw->edit.cursor = nw->edit.sel_start = nw->edit.sel_end = cur;
}

/* Enter: the line to the HP, parsed and run as its command line does (STR->) */
static void stw_send(void)
{
    SDL_LockMutex(W.mu);
    int can = W.connected && !W.busy;
    SDL_UnlockMutex(W.mu);
    if (!can || !stw.len)
        return;
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_PASTE;
    r.to = 1;                           /* the command line: Invalid Syntax gives the text back */
    stw.line[stw.len] = 0;
    r.data = utf8_to_hp(stw.line, &r.ndata);
    if (!r.data)
        return;
    snprintf(stw.sent, sizeof stw.sent, "%s", stw.line);
    stw_set("");
    submit(&r);
}

/* level PICK (1: DUP) */
static void stw_pick(long level)
{
    wreq_t r;
    char l[32];
    memset(&r, 0, sizeof r);
    put5(&r, A_DOCOL);
    if (level > 1) {
        uint8_t re[21];
        nl_real_nibs(level, re);
        memcpy(r.prog + r.nprog, re, 21);
        r.nprog += 21;
        put5(&r, A_xPICK);
        snprintf(l, sizeof l, "pick %ld", level);
    } else {
        put5(&r, A_xDUP);
        snprintf(l, sizeof l, "dup");
    }
    run_prog(&r, l, 0);
}

static int stw_scroll_to = -1;          /* Up/Down: this level into view */

static void stw_select(int i)           /* only level i + 1 selected (-1: none) */
{
    memset(stkmark, 0, sizeof stkmark);
    if (i >= 0)
        stkmark[i] = 1;
    stksel = i;
    stw_scroll_to = i;
    pcfocus = 0, hpfocus = pvfocus = DR_STACK;
}

static void gw_closed(int k);

/* the stack window's keys (1 = taken); text comes as SDL_EVENT_TEXT_INPUT */
static int stw_key(SDL_Event *e)
{
    if (ube.idx >= 0) {                 /* an own button is edited: its fields take the keys */
        if (e->type == SDL_EVENT_KEY_DOWN && e->key.key == SDLK_ESCAPE) {
            ube.idx = -1;
            return 1;
        }
        return 0;
    }
    if (e->type == SDL_EVENT_TEXT_INPUT) {
        stw_insert(e->text.text);
        return 1;
    }
    if (e->type != SDL_EVENT_KEY_DOWN)
        return 0;
    SDL_Keycode key = e->key.key;
    SDL_Keymod m = e->key.mod;
#ifdef __APPLE__
    int pri = (m & SDL_KMOD_GUI) != 0;
#else
    int pri = (m & SDL_KMOD_CTRL) != 0;
#endif
    int mods = (m & (SDL_KMOD_CTRL | SDL_KMOD_GUI | SDL_KMOD_ALT | SDL_KMOD_SHIFT)) != 0;
    SDL_LockMutex(W.mu);
    int can = W.connected && !W.busy;
    long depth = W.depth, n = depth < WSTK_MAX ? depth : WSTK_MAX;
    SDL_UnlockMutex(W.mu);
    int any = 0;
    for (long i = 0; i < n; i++)
        any |= stkmark[i];
    if (key == SDLK_ESCAPE) {           /* the picker, the line, the selection, then the window goes */
        if (stw.chars)
            stw.chars = 0;
        else if (stw.len)
            stw_set("");
        else if (any)
            stw_select(-1);
        else
            gw_closed(GW_STK);
        return 1;
    }
    if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
        if (stw.len)
            stw_send();
        else if (can && depth > 0)
            stw_pick(stksel >= 0 && stksel < n && any ? stksel + 1 : 1);
        return 1;
    }
    if (stw.len)
        return 0;                       /* the line's own keys (cursor, Backspace, Cmd+C/V) */
    if (pri && key == SDLK_C && !(m & SDL_KMOD_SHIFT)) {   /* an empty line: Copy = the level */
        if (can && depth > 0)
            stk_copy();
        return 1;
    }
    if (mods)
        return 0;
    if (key == SDLK_BACKSPACE || key == SDLK_DELETE) {
        if (can && depth > 0) {
            drop_marked(depth);
            stw_select(-1);
        }
        return 1;
    }
    if (key == SDLK_RIGHT) {
        if (can && depth >= 2)
            stack_op(A_xSWAP, "swap");
        return 1;
    }
    if (key == SDLK_UP || key == SDLK_DOWN) {
        int i = any ? stksel : -1;
        i += key == SDLK_UP ? 1 : -1;
        if (i >= n)
            i = (int)n - 1;
        stw_select(i < 0 ? -1 : i);
        return 1;
    }
    return 0;
}

/* the HP characters a PC keyboard lacks (x̄ only comes from the HP; ∡: no glyph in the font) */
static const char *const stw_chars[] = {
    "«", "»", "→", "←", "↑", "↓", "≤", "≥", "≠", "√", "∫", "∂", "Σ", "Π", "Δ", "∇",
    "π", "α", "γ", "δ", "ε", "η", "θ", "λ", "μ", "ρ", "σ", "τ", "ω", "Ω", "∞",
    "°", "×", "÷",
};

/* the HP's stack words, at once (as the keys): DUP (a selected level: PICK it), DROP (the
   selected levels, else level 1), SWAP OVER ROT EVAL TIM CLEAR (Copy, Paste: the menus); W.mu held */
static void stw_hpkeys(int can, long depth)
{
    long sel = stksel >= 0 && stksel < depth && stksel < WSTK_MAX ? stksel + 1 : 1;
    nk_layout_row_dynamic(ctx, 24, 8);
    int emu = W.emu;
    SDL_UnlockMutex(W.mu);
    if (btnt("DUP", can && depth > 0, "level 1 again (a selected level: PICK it); an empty command line: Enter"))
        stw_pick(sel);
    if (btnt("DROP", can && depth > 0, "drop the selected levels, else level 1 (an empty command line: Backspace)")) {
        drop_marked(depth);
        stw_select(-1);
    }
    if (btnt("SWAP", can && depth >= 2, "swap levels 1 and 2 (an empty command line: Right)"))
        stack_op(A_xSWAP, "swap");
    if (btnt("OVER", can && depth >= 2, "level 2 again"))
        stack_op(A_xOVER, "over");
    if (btnt("ROT", can && depth >= 3, "level 3 to level 1"))
        stack_op(A_xROT, "rot");
    if (btnt("EVAL", can && depth > 0, "evaluate level 1"))
        stack_op(A_xEVAL, "eval level 1");
    if (btnt("TIM", can && depth > 0 && !emu, emu ? "time level 1: on the real HP only (Emu48's timers follow the PC's clock)"
                                                  : "evaluate level 1 and show how long it took (as Hack's TIM)"))
        tim_level1();
    if (btnt("CLEAR", can && depth > 0, "clear the whole stack (at once)")) {
        stack_op(A_xCLEAR, "clear");
        stw_select(-1);
    }
    SDL_LockMutex(W.mu);
}

/* run an own button's command as if typed on the command line */
static void ub_run(int i)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_PASTE;
    r.data = utf8_to_hp(ubtn[i].cmd, &r.ndata);
    if (r.data)
        submit(&r);
}

static void ub_edit(int i)              /* i = nubtn: a new one */
{
    ube.idx = i;
    snprintf(ube.lab, sizeof ube.lab, "%s", i < nubtn ? ubtn[i].lab : "");
    snprintf(ube.cmd, sizeof ube.cmd, "%s", i < nubtn ? ubtn[i].cmd : "");
    ube.llen = (int)strlen(ube.lab), ube.clen = (int)strlen(ube.cmd);
    ube.first = 1;
}

/* the own buttons + "+" (a new one), 7 to a row as the fixed one; right click: Edit, Move left/right, Delete;
   W.mu held */
static void stw_own(int can)
{
    int del = -1, swp = -1;
    nk_layout_row_dynamic(ctx, 24, 7);
    SDL_UnlockMutex(W.mu);
    for (int i = 0; i < nubtn; i++) {
        struct nk_rect b = nk_widget_bounds(ctx);
        char tip[260];
        snprintf(tip, sizeof tip, "runs: %s (right click: Edit, Move, Delete)", ubtn[i].cmd);
        if (btnt(ubtn[i].lab, can, tip))
            ub_run(i);
        SDL_LockMutex(W.mu);
        if (ctx_menu(nk_vec2(170, 130), b)) {
            nk_layout_row_dynamic(ctx, 22, 1);
            if (mitem("Edit ...", 1))
                ub_edit(i);
            if (mitem("Move left", i > 0))
                swp = i - 1;
            if (mitem("Move right", i + 1 < nubtn))
                swp = i;
            if (mitem("Delete", 1))
                del = i;
            nk_contextual_end(ctx);
        }
        SDL_UnlockMutex(W.mu);
    }
    if (btnt("+", nubtn < UBMAX && ube.idx < 0, "a button of your own: a label and a command line to run"))
        ub_edit(nubtn);
    SDL_LockMutex(W.mu);
    if (swp >= 0) {
        char t[sizeof ubtn[0]];
        memcpy(t, &ubtn[swp], sizeof t), memcpy(&ubtn[swp], &ubtn[swp + 1], sizeof t), memcpy(&ubtn[swp + 1], t, sizeof t);
        prefs_save();
    }
    if (del >= 0) {
        memmove(&ubtn[del], &ubtn[del + 1], sizeof ubtn[0] * (size_t)(nubtn - del - 1));
        nubtn--;
        prefs_save();
    }
}

/* a gray hint in the empty edit field at b */
static void edit_hint(struct nk_rect b, int empty, const char *hint)
{
    if (!empty)
        return;
    const struct nk_user_font *f = ctx->style.font;
    nk_draw_text(nk_window_get_canvas(ctx), nk_rect(b.x + 10, b.y + (b.h - f->height) / 2, b.w - 12, f->height), hint,
                 (int)strlen(hint), f, nk_rgba(0, 0, 0, 0), pal[C_FAINT]);
}

/* editing an own button: Label, Command, OK, Cancel (Enter = OK, Esc = Cancel) */
static void stw_ubedit(float w)
{
    float pw = w - 2 * ctx->style.window.padding.x - 3 * ctx->style.window.spacing.x;
    nk_layout_row_begin(ctx, NK_STATIC, 24, 4);
    nk_layout_row_push(ctx, pw * 0.22f);
    if (ube.first)
        nk_edit_focus(ctx, 0);
    ube.first = 0;
    struct nk_rect b1 = nk_widget_bounds(ctx);
    nk_flags f1 = nk_edit_string(ctx, NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, ube.lab, &ube.llen, (int)sizeof ube.lab - 1,
                                 NULL);
    edit_hint(b1, !ube.llen, "label");
    nk_layout_row_push(ctx, pw * 0.50f);
    struct nk_rect b2 = nk_widget_bounds(ctx);
    nk_flags f2 = nk_edit_string(ctx, NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, ube.cmd, &ube.clen, (int)sizeof ube.cmd - 1,
                                 NULL);
    edit_hint(b2, !ube.clen, "command line to run");
    ube.lab[ube.llen] = 0, ube.cmd[ube.clen] = 0;
    for (char *c = ube.lab; *c; c++)    /* (the prefs line: no tab) */
        if (*c == '\t')
            *c = ' ';
    for (char *c = ube.cmd; *c; c++)
        if (*c == '\t')
            *c = ' ';
    int ok = ube.llen > 0 && ube.clen > 0;
    nk_layout_row_push(ctx, pw * 0.14f);
    int go = btnt("OK", ok, "keep the button (Enter)") || (ok && ((f1 | f2) & NK_EDIT_COMMITED));
    nk_layout_row_push(ctx, pw * 0.14f);
    if (btnt("Cancel", 1, "Esc"))
        ube.idx = -1;
    nk_layout_row_end(ctx);
    if (go && ube.idx >= 0) {
        int i = ube.idx < nubtn ? ube.idx : nubtn++;
        snprintf(ubtn[i].lab, sizeof ubtn[0].lab, "%s", ube.lab);
        snprintf(ubtn[i].cmd, sizeof ubtn[0].cmd, "%s", ube.cmd);
        ube.idx = -1;
        prefs_save();
    }
}

/* the levels, from the bottom up; W.mu held */
static void stw_levels(struct nk_rect gb, int connected, long depth)
{
    char lab[256], t[64];
    if (depth >= 0)
        snprintf(t, sizeof t, W.stk_stale ? "Depth %ld; not current: Refresh" : "Depth %ld", depth);
    else
        snprintf(t, sizeof t, connected ? "..." : "Not connected");
    long n = depth < WSTK_MAX ? depth : WSTK_MAX;
    float rh = 20 + ctx->style.window.spacing.y;
    int fits = rh * (float)((n > 0 ? n : 0) + (depth > WSTK_MAX)) < gb.h - 64;   /* no scrollbar then */
    if (!nk_group_begin_titled(ctx, "stk", t, NK_WINDOW_BORDER | NK_WINDOW_TITLE | (fits ? NK_WINDOW_NO_SCROLLBAR : 0)))
        return;
    if (fits)                           /* (an offset from before stays without a scrollbar) */
        nk_group_set_scroll(ctx, "stk", 0, 0);
    row_hit = 0;
    static long seen = -2;
    if (depth != seen) {                /* the stack changed: no selection, scroll to level 1 */
        memset(stkmark, 0, sizeof stkmark);
        stksel = -1;
        seen = depth;
        if (!fits)
            nk_group_set_scroll(ctx, "stk", 0, 100000);
    } else if (stw_scroll_to >= 0) {    /* Up/Down: the selected level into view */
        nk_uint sx, sy;
        float vh = nk_window_get_content_region(ctx).h - 2 * ctx->style.window.group_padding.y;
        float all = rh * (float)(n + (depth > WSTK_MAX)), y = all - rh * (float)(stw_scroll_to + 1);
        nk_group_get_scroll(ctx, "stk", &sx, &sy);
        if (all > vh && y < (float)sy)
            nk_group_set_scroll(ctx, "stk", sx, (nk_uint)y);
        else if (all > vh && y + rh > (float)sy + vh)
            nk_group_set_scroll(ctx, "stk", sx, (nk_uint)(y + rh - vh));
    }
    stw_scroll_to = -1;
    struct nk_panel *lp = ctx->current->layout;   /* the room left in the group, below its title */
    float fill = lp->clip.y + lp->clip.h - (lp->at_y + lp->row.height) - rh * (float)((n > 0 ? n : 0) + (depth > WSTK_MAX))
                 - ctx->style.window.spacing.y - 2;
    if (fill > 1 && depth >= 0) {       /* as on the HP: the stack fills from the bottom up */
        nk_layout_row_dynamic(ctx, fill, 1);
        nk_label(ctx, "", NK_TEXT_LEFT);    /* (nk_spacing on a 1-column row adds a row) */
    }
    if (depth > WSTK_MAX) {             /* the highest level on top, 1 at the bottom */
        nk_layout_row_dynamic(ctx, 20, 1);
        nk_label(ctx, "...", NK_TEXT_LEFT);
    }
    for (long i = n - 1; i >= 0; i--) {
        int dbl;
        nk_bool sel = stkmark[i];
        if (W.stack[i].text[0])
            snprintf(lab, sizeof lab, "%ld: %s", i + 1, W.stack[i].text);
        else
            snprintf(lab, sizeof lab, "%ld: %s", i + 1, hp_typename(W.stack[i].prolog));
        nk_layout_row_begin(ctx, NK_DYNAMIC, 20, 2);
        nk_layout_row_push(ctx, 0.78f);
        struct nk_rect rb = nk_widget_bounds(ctx), nc = rb;
        rb.w = gb.w;
        if (row_rclick(gb, stkmark, (int)n, (int)i, &stksel))
            pvfocus = DR_STACK;
        if (row_press(gb, DR_STACK, (int)i, lab, &dbl)) {
            sel_click(stkmark, (int)n, (int)i, &stksel);
            pcfocus = 0, hpfocus = pvfocus = DR_STACK;
            if (dbl && connected && !W.busy)        /* download, as from the directory */
                ask_name(NA_SAVE, i + 1);
        }
        nk_selectable_label(ctx, lab, NK_TEXT_LEFT, &sel);
        size_cols(W.stack[i].size, 0.22f, ctx->style.text.color);
        nk_layout_row_end(ctx);
        row_tip(rb, nc, lab, nk_rect(0, 0, 0, 0), "", W.stack[i].size);
        if (ctx_menu(nk_vec2(220, 342), rb)) {
            int ok = connected && !W.busy;
            nk_layout_row_dynamic(ctx, 22, 1);
            snprintf(t, sizeof t, "Copy level %ld", i + 1);
            if (mitem(t, ok)) {
                wreq_t r;
                memset(&r, 0, sizeof r);
                r.op = OP_COPY;
                r.level = i + 1;
                SDL_UnlockMutex(W.mu); submit(&r); SDL_LockMutex(W.mu);
            }
            if (mitem("Preview", 1))
                pv_open();
            if (mitem("Download to the PC", ok)) {
                SDL_UnlockMutex(W.mu); download_marked(depth); SDL_LockMutex(W.mu);
            }
            if (mitem("Download as text", ok && text_ok(W.stack[i].prolog)))
                levels_text(depth);
            if (mitem("Drop", ok)) {
                SDL_UnlockMutex(W.mu); drop_marked(depth); SDL_LockMutex(W.mu);
            }
            if (mitem("Swap", ok && depth >= 2)) {
                SDL_UnlockMutex(W.mu); stack_op(A_xSWAP, "swap"); SDL_LockMutex(W.mu);
            }
            if (i == 0 && mitem("Eval", ok)) {
                SDL_UnlockMutex(W.mu); stack_op(A_xEVAL, "eval level 1"); SDL_LockMutex(W.mu);
            }
            if (i == 0 && mitem("Time (TIM)", ok && !W.emu)) {
                SDL_UnlockMutex(W.mu); tim_level1(); SDL_LockMutex(W.mu);
            }
            if (i == 0 && mitem("Debug (EVAL)", ok)) {
                SDL_UnlockMutex(W.mu); dbg_start(NULL, 0, -1, 0, 0); SDL_LockMutex(W.mu);
            }
            snprintf(t, sizeof t, "Store level %ld in ...", i + 1);
            if (mitem(t, ok))
                ask_name(NA_STORE, i + 1);
            sel_items();
            nk_contextual_end(ctx);
        }
    }
    if (blank_press(gb, 28))
        memset(stkmark, 0, sizeof stkmark), stksel = -1;
    nk_group_end(ctx);
}

static void drag_update(void);
static void gw_closed(int k);

static void stack_window(int w, int h)
{
    static struct nk_rect mlast;        /* its right-click menu (on_menu), not the main window's */
    struct nk_rect save_now = menu_now, save_last = menu_last;
    menu_now = nk_rect(0, 0, 0, 0), menu_last = mlast;
    SDL_LockMutex(W.mu);
    int connected = W.connected, can = connected && !W.busy;
    long depth = W.depth;
    if (W.cmd_back) {                   /* Invalid Syntax: the line back for editing */
        W.cmd_back = 0;
        if (!stw.len)
            stw_set(stw.sent);
    }
    if (nk_begin(ctx, "stkwin", nk_rect(0, 0, (float)w, (float)h), NK_WINDOW_NO_SCROLLBAR)) {
        float sp = ctx->style.window.spacing.y, pad = ctx->style.window.padding.y;
        int nch = (int)(sizeof stw_chars / sizeof stw_chars[0]);
        int cols = (w - 16) / 32 < 8 ? 8 : (w - 16) / 32, rows = (nch + cols - 1) / cols;
        float pick = stw.chars ? (float)rows * (22 + sp) : 0;   /* the picker: the list makes room */
        int orows = (nubtn + 1 + 6) / 7, nrows = 1 + orows + (ube.idx >= 0) + 1;   /* + the command line */
        nk_layout_row_dynamic(ctx, (float)h - (float)nrows * (24 + sp) - 2 * pad - 4 - pick, 1);
        struct nk_rect gb = nk_widget_bounds(ctx);
        rect_stk = gb;
        stw_levels(gb, connected, depth);
        if (stw.chars) {                /* the character picker, above the command line (no popup:
                                           the keyboard and the rest keep working) */
            static char tips[sizeof stw_chars / sizeof stw_chars[0]][48];
            if (!tips[0][0])            /* each one's name as typed: \pi, \GS ... */
                for (int i = 0; i < nch; i++) {
                    long k = 0;
                    unsigned char *hc = utf8_to_hp(stw_chars[i], &k);
                    char m[3];
                    if (hc && k == 1 && hp_code(hc[0], m))
                        snprintf(tips[i], sizeof tips[i], "%s  also typed as \\%s", stw_chars[i], m);
                    else
                        snprintf(tips[i], sizeof tips[i], "%s", stw_chars[i]);
                    free(hc);
                }
            nk_layout_row_dynamic(ctx, 22, cols);
            for (int i = 0; i < nch; i++)
                if (btnt(stw_chars[i], 1, tips[i]))
                    stw_insert(stw_chars[i]);
        }
        stw_hpkeys(can, depth);
        stw_own(can);
        if (ube.idx >= 0)
            stw_ubedit((float)w);
        /* the command line and the characters button */
        float cw = 34;
        nk_layout_row_begin(ctx, NK_STATIC, 24, 2);
        nk_layout_row_push(ctx, (float)w - cw - 2 * ctx->style.window.padding.x - ctx->style.window.spacing.x);
        struct nk_rect eb = nk_widget_bounds(ctx);
        if (ube.idx < 0)
            nk_edit_focus(ctx, 0);      /* typing anywhere goes here (not while a button is edited) */
        nk_edit_string(ctx, NK_EDIT_FIELD, stw.line, &stw.len, (int)sizeof stw.line, NULL);
        stw.line[stw.len] = 0;
        if (!stw.len) {                 /* a gray hint while empty */
            const struct nk_user_font *f = ctx->style.font;
            const char *hint = connected ? "command line: Enter runs it on the HP" : "command line (not connected)";
            nk_draw_text(nk_window_get_canvas(ctx), nk_rect(eb.x + 10, eb.y + (eb.h - f->height) / 2, eb.w - 12, f->height),
                         hint, (int)strlen(hint), f, nk_rgba(0, 0, 0, 0), pal[C_FAINT]);
        }
        nk_layout_row_push(ctx, cw);
        if (btnt("\xCE\xB1", 1, "HP characters: click one to insert it (\xC2\xAB\xC2\xBB \xE2\x86\x92 also as << >> ->)"))
            stw.chars = !stw.chars;
        nk_layout_row_end(ctx);
    }
    nk_end(ctx);
    SDL_UnlockMutex(W.mu);
    drag_update();
    mlast = menu_now, menu_now = save_now, menu_last = save_last;
}

static void cp_show(void);
static int set_open;
static void hist_open(void);

enum { PS_NODEV, PS_OFF, PS_LOST, PS_CONNECTING, PS_KPROMPT, PS_KASK, PS_INSTALL, PS_AWAKE, PS_ASLEEP };
static int pill_state(int busy, int *pct);

/* the HP path as the directory title shows it: / = HOME, /portN; W.mu held */
static void hp_path(char *t, size_t n)
{
    size_t k = 0;
    if (W.port >= 0)
        snprintf(t, n, "/port%d", W.port);
    else if (W.pathn <= 0)
        snprintf(t, n, W.pathn < 0 ? "/?" : "/");
    else
        for (int i = 0; i < W.pathn && k < n - 8; i++)
            k += (size_t)snprintf(t + k, n - k, "/%s", i || W.pathv[i][0] ? W.pathv[i] : "-");
}

static int pc_any(void)                 /* a selected PC file (not a folder) */
{
    for (int i = 0; i < npc; i++)
        if (pcmark[i] && !pcl[i].dir && pc_shown(i))
            return 1;
    return 0;
}

static int dir_any(void)                /* a selected named variable; W.mu held */
{
    if (W.port >= 0 || !W.dir_valid)
        return 0;
    for (int i = 0; i < W.dir.n && i < DIRMAX; i++)
        if (dirmark[i] && W.dir.e[i].idlen)
            return 1;
    return 0;
}

static const hpent_t *port_cur(void)    /* the highlighted object of the open port; W.mu held */
{
    return W.port >= 0 && portsel >= 0 && portsel < W.ports.no ? &W.ports.o[portsel] : NULL;
}

static const hpent_t *rename_target(void)  /* the one selected variable; W.mu held */
{
    const hpent_t *t = NULL;
    if (!dir_any() || (pcfocus || hpfocus != DR_DIR))
        return NULL;
    for (int i = 0; i < W.dir.n && i < DIRMAX; i++)
        if (dirmark[i]) {
            if (t)
                return NULL;
            t = &W.dir.e[i];
        }
    return t && t->idlen ? t : NULL;
}

static void hp_up(void)
{
    if (W.port >= 0)
        port_req(-1);
    else
        cd_req(CD_UP);
}

/* action a can run now; W.mu held */
static int ac_ok(int a)
{
    int ok = W.connected && !W.busy, n, f;
    switch (a) {
    case AC_UPLOAD:
    case AC_UPSTACK: return ok && pc_any();
    case AC_UP: return pcfocus || (ok && (W.port >= 0 || W.pathn > 0));
    case AC_BACK: return npcback > 0;
    case AC_UNDO: return und_ok();
    case AC_COPY: return ok && W.depth > 0;
    case AC_PASTE: return ok;
    case AC_SELALL:
    case AC_DESEL: return focus_marks(&n, &f) != NULL;
    case AC_RENAME: return ok && rename_target() != NULL;
    case AC_CONNECT: {
        int st = pill_state(w_busy(), &n);
        if (st == PS_CONNECTING || st == PS_KPROMPT || st == PS_INSTALL)
            return 1;
        if (W.connected)
            return !w_busy();
        return !w_busy() && devedit[0] && st != PS_KASK;
    }
    case AC_DOWNLOAD: return ok && dl_can();
    case AC_NEWDIR: return ok && W.port < 0;
    case AC_HOME: return ok && W.port < 0 && W.pathn > 0;
    case AC_BACKUP:
    case AC_BACKUPC: return W.connected;
    default: return 1;
    }
}

static void ac_run(int a)
{
    switch (a) {
    case AC_UPLOAD: upload_sel(); break;
    case AC_UPSTACK: upload_stack(); break;
    case AC_UP:
        if (pcfocus)
            pc_up();
        else
            hp_up();
        break;
    case AC_BACK: pc_back(); break;
    case AC_GOTO: pcpath_edit = 2; break;
    case AC_REFRESH:
        pc_scan(pcdir);
        if (W.connected && !w_busy()) {
            req(OP_VIEWS);
        }
        break;
    case AC_SETTINGS: set_open = 1; break;
    case AC_QUIT: quit_app = 1; break;
    case AC_UNDO: und_run(); break;
    case AC_COPY: stk_copy(); break;
    case AC_PASTE: stk_paste(); break;
    case AC_SELALL:
    case AC_DESEL:
        SDL_LockMutex(W.mu);
        sel_all(a == AC_SELALL ? 0 : 2);
        SDL_UnlockMutex(W.mu);
        break;
    case AC_RENAME: {
        SDL_LockMutex(W.mu);
        const hpent_t *e = rename_target();
        if (e)
            ask_rename(e);
        SDL_UnlockMutex(W.mu);
        break;
    }
    case AC_PROPS: props_open(); break;
    case AC_PREVIEW: pv_open(); break;
    case AC_FILTER: pcfind_focus = 1; break;
    case AC_HIDDEN: toggle_hidden(); break;
    case AC_STKWIN: stw_show(!stw.open); break;
    case AC_CONNECT: {
        int pct, st = pill_state(w_busy(), &pct);
        if (st == PS_CONNECTING || st == PS_KPROMPT || st == PS_INSTALL)
            w_cancel();
        else
            req_k(W.connected ? OP_DISCONNECT : OP_CONNECT, 1);
        break;
    }
    case AC_DOWNLOAD: download_sel(); break;
    case AC_NEWDIR: ask_crdir(); break;
    case AC_HOME: cd_req(CD_HOME); break;
    case AC_BACKUP: backup_quick(); break;
    case AC_BACKUPC: backup_open(-1, 1); break;
    case AC_HELP: help_open(help_context()); break;
    }
}

static int modal_open(void)
{
    return nameask.open || pick.open || bk.open || rs.open || dlq.asking;
}

/* a key of the table; kt_only: in an own window, only the ones that work everywhere. 1 = taken */
static int ac_key(SDL_Event *e, int kt_only)
{
    if (e->type != SDL_EVENT_KEY_DOWN || e->key.repeat)
        return 0;
    SDL_Keymod m = e->key.mod;
#ifdef __APPLE__
    int pri = (m & SDL_KMOD_GUI) != 0, other = (m & (SDL_KMOD_CTRL | SDL_KMOD_ALT)) != 0;
#else
    int pri = (m & SDL_KMOD_CTRL) != 0, other = (m & (SDL_KMOD_GUI | SDL_KMOD_ALT)) != 0;
#endif
    int sh = (m & SDL_KMOD_SHIFT) != 0;
    SDL_Keycode k = SDL_GetKeyFromScancode(e->key.scancode, SDL_KMOD_NONE, false);   /* Shift+. stays . */
    for (int a = 0; a < AC_N; a++) {
        int am = akey[a].mods;
        if ((am & KX) || akey[a].key != k || pri != !!(am & KP) || sh != !!(am & KS) || other)
            continue;
        if (!(am & KT) && (kt_only || SDL_TextInputActive(win) || modal_open()))
            return 0;
        SDL_LockMutex(W.mu);
        int en = ac_ok(a);
        SDL_UnlockMutex(W.mu);
        if (en)
            ac_run(a);
        return 1;
    }
    return 0;
}

/* menu i's size: its height as measured when it was last drawn (mend); before that a guess */
static float menu_h[8];

static struct nk_vec2 msz(int i, float w, int items, int seps)
{
    return nk_vec2(w, menu_h[i] > 0 ? menu_h[i] : (float)items * 26 + (float)seps * 20 + 16);
}

static void mend(int i)
{
    struct nk_panel *l = ctx->current->layout;
    menu_h[i] = l->at_y + l->row.height - ctx->current->bounds.y + ctx->style.window.menu_padding.y + 2;
    nk_menu_end(ctx);
}

static void msep(void)
{
    nk_layout_row_dynamic(ctx, 6, 1);
    struct nk_rect r = nk_widget_bounds(ctx);
    nk_spacing(ctx, 1);
    nk_stroke_line(nk_window_get_canvas(ctx), r.x, r.y + r.h / 2, r.x + r.w, r.y + r.h / 2, 1, pal[C_FAINT]);
    nk_layout_row_dynamic(ctx, 22, 1);
}

/* the menu bar item of action a: its words, enabled by ac_ok, its shortcut on the right; W.mu held */
static void mact(const char *label, int a)
{
    if (mkey(label, ac_ok(a), a)) {
        SDL_UnlockMutex(W.mu);
        ac_run(a);
        SDL_LockMutex(W.mu);
    }
}

static struct nk_rect menu_rect;
static void menu_bar(int connected);

/* the menu bar as a small window above the main one: a menu's popup is drawn right after what its
   window drew before it, so the panes (drawn after the bar) covered the open menu */
static void menu_window(int connected)
{
    if (menu_rect.w <= 0)
        return;
    struct nk_rect r = nk_rect(0, 0, menu_rect.x * 2 + menu_rect.w, menu_rect.y + menu_rect.h + 2);
    nk_window_set_bounds(ctx, "menu", r);
    if (nk_begin(ctx, "menu", r, NK_WINDOW_NO_SCROLLBAR))
        menu_bar(connected);
    nk_end(ctx);
}

/* File Edit View HP Stack Backup Help: every action; buttons and right-click menus repeat these
   words. Disabled = gray, never hidden */
static void menu_bar(int connected)
{
    char t[160];
    int ok;
    nk_menubar_begin(ctx);
    nk_layout_row_begin(ctx, NK_STATIC, 24, 7);
    SDL_LockMutex(W.mu);
    ok = connected && !W.busy;
    nk_layout_row_push(ctx, 44);
    if (nk_menu_begin_label(ctx, "File", NK_TEXT_LEFT, msz(0, 300, 12, 3))) {
        mfill();
        nk_layout_row_dynamic(ctx, 22, 1);
        mact("Upload", AC_UPLOAD);
        mact("Upload to the stack", AC_UPSTACK);
        if (mitem("Upload to ...", ok && pc_any()))
            pick_pc();
        snprintf(t, sizeof t, trash_arm ? "Move to Trash: sure?" : "Move to Trash");
        int any = 0;
        for (int i = 0; i < npc && !any; i++)
            any = pcmark[i] && pc_shown(i) && strcmp(pcl[i].name, "..");
        if (arm_item(t, &trash_arm, any))
            trash_sel();
        msep();
        mact("Back", AC_BACK);
        if (mkey("Parent folder", 1, AC_UP))
            pc_up();
        mact("Go to folder ...", AC_GOTO);
        if (mitem("Choose folder ...", 1))
            pc_choose();
        mact("Refresh", AC_REFRESH);
        msep();
        mact("Settings ...", AC_SETTINGS);
        msep();
        mact("Quit", AC_QUIT);
        mend(0);
    }
    nk_layout_row_push(ctx, 44);
    if (nk_menu_begin_label(ctx, "Edit", NK_TEXT_LEFT, msz(1, 260, 8, 3))) {   /* the pane clicked last */
        mfill();
        int n, first, can = focus_marks(&n, &first) != NULL;
        nk_layout_row_dynamic(ctx, 22, 1);
        mact("Undo reorder", AC_UNDO);
        msep();
        mact("Copy", AC_COPY);
        mact("Paste", AC_PASTE);
        msep();
        mact("Select all", AC_SELALL);
        mact("Deselect all", AC_DESEL);
        if (mitem("Invert selection", can))
            sel_all(1);
        msep();
        mact("Rename ...", AC_RENAME);
        mact("Properties ...", AC_PROPS);
        mend(1);
    }
    nk_layout_row_push(ctx, 50);
    if (nk_menu_begin_label(ctx, "View", NK_TEXT_LEFT, msz(2, 300, 8, 1))) {
        mfill();
        nk_layout_row_dynamic(ctx, 22, 1);
        mact("Refresh", AC_REFRESH);
        mact("Preview", AC_PREVIEW);
        mact("Filter ...", AC_FILTER);
        mact(show_hidden ? "[x] Hidden entries" : "[ ] Hidden entries", AC_HIDDEN);
        mact(stw.open ? "[x] Stack window" : "[ ] Stack window", AC_STKWIN);
        msep();
        static const char *const thn[] = { "Appearance: Auto", "Appearance: Light", "Appearance: Dark" };
        for (int i = 0; i < 3; i++) {
            snprintf(t, sizeof t, "%s %s", theme_mode == i ? "(o)" : "( )", thn[i]);
            if (mitem(t, 1) && theme_mode != i) {
                theme_mode = i;
                theme_apply();
                if (!prefs_frozen)
                    prefs_save();
            }
        }
        mend(2);
    }
    nk_layout_row_push(ctx, 36);
    if (nk_menu_begin_label(ctx, "HP", NK_TEXT_LEFT, msz(3, 300, 18, 3))) {
        mfill();
        int pct, st = pill_state(w_busy(), &pct);
        const hpent_t *pe = port_cur();
        int dsel = ok && dir_any(), psel = ok && pe;
        nk_layout_row_dynamic(ctx, 22, 1);
        mact(st == PS_CONNECTING || st == PS_KPROMPT || st == PS_INSTALL ? "Cancel connecting" :
             connected ? "Disconnect" : st == PS_LOST ? "Reconnect" : "Connect", AC_CONNECT);
        if (st == PS_ASLEEP ? mitem("Wake up", ok) : mitem("Sleep", ok))
            req(st == PS_ASLEEP ? OP_STACK : OP_SLEEP);
        if (mitem("Quit server", ok))
            req(OP_QUIT);
        msep();
        mact("Download", AC_DOWNLOAD);
        int txt = 0;
        for (int i = 0; dsel && i < W.dir.n && i < DIRMAX && !txt; i++)
            txt = dirmark[i] && W.dir.e[i].idlen && text_ok(W.dir.e[i].prolog);
        if (mitem("Download as text", txt))
            vars_text();
        if (mitem("Recall to the stack", dsel || psel)) {
            if (pe)
                pget_req(portsel, 0);
            else
                vars_marked(OP_RCL);
        }
        if (mitem("Move to ...", dsel || psel)) {
            if (pe)
                pick_port(pe, W.port, 1);
            else
                pick_vars(1);
        }
        if (mitem("Copy to ...", dsel || (psel && pe->libnum < 0))) {
            if (pe)
                pick_port(pe, W.port, 0);
            else
                pick_vars(0);
        }
        snprintf(t, sizeof t, purge_arm ? "Purge: sure?" : "Purge");
        if (arm_item(t, &purge_arm, dsel))
            vars_marked(OP_PURGE);
        mact("Rename ...", AC_RENAME);
        mact("New directory ...", AC_NEWDIR);
        if (mitem("Reorder ...", ok && W.port < 0 && W.dir_valid)) {
            hp_path(t, sizeof t);
            ro_open(t);
        }
        msep();
        if (mkey("Up (UPDIR)", ok && (W.port >= 0 || W.pathn > 0), AC_UP))
            hp_up();
        mact("HOME", AC_HOME);
        msep();
        if (mitem("Set the HP's clock", ok)) {
            wreq_t r;
            memset(&r, 0, sizeof r);
            r.op = OP_CLOCK;
            submit(&r);
        }
        if (W.hp.wmodel == 'G' && mitem(W.hp.wlite ? "NIBLINK: switch to full" : "NIBLINK: switch to light", ok))
            req(OP_NLSWITCH);           /* a GX: with or without compression */
        if (mitem("Capture screen ...", 1))
            cp_show();
        if (mitem("Debugger", connected))
            dbg_show();
        mend(3);
    }
    nk_layout_row_push(ctx, 50);
    if (nk_menu_begin_label(ctx, "Stack", NK_TEXT_LEFT, msz(4, 300, 12, 3))) {
        mfill();
        long depth = W.depth;
        int lv = 0, txt = 0;
        for (long i = 0; i < depth && i < WSTK_MAX; i++)
            lv |= stkmark[i];
        for (long i = 0; i < depth && i < WSTK_MAX && !txt; i++)
            txt = (lv ? stkmark[i] : i == 0) && text_ok(W.stack[i].prolog);
        nk_layout_row_dynamic(ctx, 22, 1);
        mact(stw.open ? "[x] Stack window" : "[ ] Stack window", AC_STKWIN);
        msep();
        mact("Copy", AC_COPY);
        mact("Paste", AC_PASTE);
        msep();
        if (mitem("Drop", ok && depth > 0)) {
            SDL_UnlockMutex(W.mu); drop_marked(depth); SDL_LockMutex(W.mu);
            stksel = -1;
        }
        if (mitem("Swap 1/2", ok && depth >= 2)) {
            SDL_UnlockMutex(W.mu); stack_op(A_xSWAP, "swap"); SDL_LockMutex(W.mu);
        }
        if (mitem("Clear", ok && depth > 0)) {
            SDL_UnlockMutex(W.mu); stack_op(A_xCLEAR, "clear"); SDL_LockMutex(W.mu);
            stksel = -1;
        }
        if (mitem("Store ...", ok && depth > 0)) {
            SDL_UnlockMutex(W.mu); store_marked(depth); SDL_LockMutex(W.mu);
        }
        if (mitem("Eval 1", ok && depth > 0)) {
            SDL_UnlockMutex(W.mu); stack_op(A_xEVAL, "eval level 1"); SDL_LockMutex(W.mu);
        }
        if (mitem("Time 1 (TIM)", ok && depth > 0 && !W.emu)) {
            SDL_UnlockMutex(W.mu); tim_level1(); SDL_LockMutex(W.mu);
        }
        if (mitem("Debug 1 (EVAL)", ok && depth > 0)) {
            SDL_UnlockMutex(W.mu); dbg_start(NULL, 0, -1, 0, 0); SDL_LockMutex(W.mu);
        }
        msep();
        if (mitem("Download to the PC", ok && depth > 0)) {
            SDL_UnlockMutex(W.mu); download_marked(depth); SDL_LockMutex(W.mu);
        }
        if (mitem("Download as text", ok && txt))
            levels_text(depth);
        mend(4);
    }
    nk_layout_row_push(ctx, 60);
    if (nk_menu_begin_label(ctx, "Backup", NK_TEXT_LEFT, msz(5, 360, 6, 1))) {
        mfill();
        nk_layout_row_dynamic(ctx, 22, 1);
        mact("Back up ...", AC_BACKUPC);
        const char *cn = calc_name();
        if (cn[0])
            snprintf(t, sizeof t, "Back up again as \"%.60s\"", cn);
        else
            snprintf(t, sizeof t, "Back up again (after a first backup)");
        mact(t, AC_BACKUP);
        if (mitem("Backups: browse, restore a date ...", 1))
            hist_open();
        msep();
        if (mitem("Save HOME / ports to a .zip or .bak ...", connected))
            backup_open(-1, 0);
        snprintf(t, sizeof t, W.port >= 0 ? "Save port%d to a .zip ..." : "Save a port to a .zip (open one first) ...", W.port);
        if (mitem(t, connected && W.port >= 0))
            backup_open(W.port, 0);
        if (mitem("Restore the selected .zip/.bak ...", connected && sel_zip()))
            restore_open(sel_zip());
        mend(5);
    }
    nk_layout_row_push(ctx, 44);
    if (nk_menu_begin_label(ctx, "Help", NK_TEXT_LEFT, msz(6, 240, 3, 1))) {
        mfill();
        nk_layout_row_dynamic(ctx, 22, 1);
        mact("NibLink Help", AC_HELP);
        if (mitem("Keyboard shortcuts", 1))
            help_open(HS_KEYS);
        msep();
        if (mitem("About NibLink", 1))
            show_help = 2;
        mend(6);
    }
    SDL_UnlockMutex(W.mu);
    nk_layout_row_end(ctx);
    nk_menubar_end(ctx);
}

/* ---- the connection as a state: a pill (click: device, speed, sleep, quit) and one button ---- */
static int pill_state(int busy, int *pct)
{
    int s;
    SDL_LockMutex(W.mu);
    if (W.connected)
        s = W.asleep || (!busy && SDL_GetTicks() - W.last > 270000) ? PS_ASLEEP : PS_AWAKE;
    else if (W.kask)
        s = PS_KASK;
    else if (busy && !strcmp(W.opname, "install"))
        s = PS_INSTALL;
    else if (W.kprompt)
        s = PS_KPROMPT;
    else if (busy && !strcmp(W.opname, "connect"))
        s = PS_CONNECTING;
    else if (W.lost)
        s = PS_LOST;
    else
        s = devedit[0] ? PS_OFF : PS_NODEV;
    *pct = W.total > 0 ? (int)(100 * W.done / W.total) : 0;
    SDL_UnlockMutex(W.mu);
    return s;
}

/* the device as the pill shows it: no /dev/, no cu. or tty. */
static const char *dev_short(const char *d)
{
    static char v[80];
    if (W.vname[0] && !strcmp(d, W.vname)) {
        const char *t = strrchr(W.vname, '/');
        snprintf(v, sizeof v, "virtual %s", t ? t + 1 : W.vname);
        return v;
    }
    const char *b = strrchr(d, '/');
    b = b ? b + 1 : d;
    if (!strncmp(b, "cu.", 3))
        b += 3;
    else if (!strncmp(b, "tty.", 4))
        b += 4;
    return b;
}

/* the pill's drop-down: devices (scanned again at every opening), speed, sleep / quit */
static void pill_panel(int connected, int busy, int opened)
{
    static char custom[512];
    if (opened) {
        scan_devs();
        if (dev_custom)
            snprintf(custom, sizeof custom, "%s", devedit);
    }
    int canpick = !connected && !busy;
    /* the drop-down paints only its rows: the gaps would show the pane below */
    nk_fill_rect(nk_window_get_canvas(ctx), nk_window_get_bounds(ctx), 0,
                 ctx->style.window.fixed_background.data.color);
    nk_layout_row_dynamic(ctx, 20, 1);
    nk_label_colored(ctx, connected ? "Device (Disconnect to change it)" : "Device", NK_TEXT_LEFT, pal[C_DIM]);
    nk_layout_row_dynamic(ctx, 22, 1);
    if (!canpick)
        theme_disable(ctx, 1);
    for (int i = 0; i < ndev; i++)
        if (nk_option_label(ctx, devs[i] + (strncmp(devs[i], "/dev/", 5) ? 0 : 5),
                            !dev_custom && !strcmp(devedit, devs[i])) && canpick && strcmp(devedit, devs[i])) {
            snprintf(devedit, sizeof devedit, "%s", devs[i]);
            dev_custom = 0;
            W.lost = 0;
        }
    static char vpty[64];               /* the virtual cable's pty: selectable, Copy */
    SDL_LockMutex(W.mu);
    int virt = W.vname[0] && !strcmp(devedit, W.vname);
    snprintf(vpty, sizeof vpty, "%s", W.vname);
    SDL_UnlockMutex(W.mu);
    if (nk_option_label(ctx, "Virtual cable (Emu48)", !dev_custom && virt) && canpick && !virt) {
        vport_select();
        dev_custom = 0;
        W.lost = 0;
    }
    if (!canpick)
        theme_disable(ctx, 0);
    if (vpty[0]) {                      /* Emu48's wire: this device */
        nk_layout_row_begin(ctx, NK_DYNAMIC, 24, 3);
        nk_layout_row_push(ctx, 0.06f);
        nk_spacing(ctx, 1);
        nk_layout_row_push(ctx, 0.66f);
        int len = (int)strlen(vpty);
        nk_edit_string(ctx, NK_EDIT_SELECTABLE | NK_EDIT_READ_ONLY | NK_EDIT_CLIPBOARD, vpty, &len, (int)sizeof vpty,
                       nk_filter_default);
        nk_layout_row_push(ctx, 0.28f);
        if (btnt("Copy", 1, "the pty to the clipboard: Emu48's wire (Edit > Settings > Serial ports)"))
            SDL_SetClipboardText(vpty);
        nk_layout_row_end(ctx);
        nk_layout_row_dynamic(ctx, 22, 1);
    }
    if (!canpick)
        theme_disable(ctx, 1);
    if (nk_option_label(ctx, "Custom:", dev_custom) && canpick && !dev_custom) {
        dev_custom = 1;
        snprintf(devedit, sizeof devedit, "%s", custom);
    }
    if (dev_custom) {
        if (edit_field(NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, custom, sizeof custom, nk_filter_default) && canpick)
            snprintf(devedit, sizeof devedit, "%s", custom);
    }
    if (!canpick)
        theme_disable(ctx, 0);
    nk_layout_row_dynamic(ctx, 20, 1);
    nk_label_colored(ctx, "Speed", NK_TEXT_LEFT, pal[C_DIM]);
    nk_layout_row_dynamic(ctx, 22, 2);
    int old = rate;
    if (nk_option_label(ctx, "9600", rate == 9600))
        rate = 9600;
    if (nk_option_label(ctx, "15360", rate == 15360))
        rate = 15360;
    if (rate != old && connected && !busy)
        req(OP_BAUD);
    nk_layout_row_dynamic(ctx, 20, 1);
    nk_label_colored(ctx, "The HP", NK_TEXT_LEFT, pal[C_DIM]);
    nk_layout_row_dynamic(ctx, 24, 2);
    if (btnt("Sleep", connected && !busy, "the HP sleeps, saving its batteries (any command wakes it)")) {
        req(OP_SLEEP);
        nk_combo_close(ctx);
    }
    if (btnt("Quit server", connected && !busy, "end server mode on the HP (back to its stack)")) {
        req(OP_QUIT);
        nk_combo_close(ctx);
    }
}

/* the drop-down's height: its rows (pill_panel) */
static float pill_h(void)
{
    int n22 = ndev + 3 + dev_custom, n24 = 1 + (W.vname[0] != 0), n20 = 3;
    return 20.0f * n20 + 22.0f * n22 + 24.0f * n24 + 4.0f * (n20 + n22 + n24) + 6;
}

/* the pill + the button (two pushes in a row of 2) */
static void conn_row(int connected, int busy)
{
    static const char spin[] = "|/-\\";
    char lab[160], tipb[200];
    int pct, st = pill_state(busy, &pct);
    struct nk_color c = st == PS_AWAKE ? pal[C_OK] : st == PS_ASLEEP ? pal[C_WARN]
                      : st == PS_NODEV ? pal[C_HIDDEN] : st == PS_OFF || st == PS_LOST ? pal[C_ERR] : pal[C_LINK];
    char sp = spin[(SDL_GetTicks() / 150) % 4];
    SDL_LockMutex(W.mu);
    int r = W.rate ? W.rate : rate;
    switch (st) {
    case PS_NODEV: snprintf(lab, sizeof lab, "No device"); break;
    case PS_OFF: snprintf(lab, sizeof lab, "Not connected \xC2\xB7 %s", dev_short(devedit)); break;
    case PS_LOST: snprintf(lab, sizeof lab, "Connection lost"); break;
    case PS_CONNECTING: snprintf(lab, sizeof lab, "Connecting\xE2\x80\xA6 %c", sp); break;
    case PS_KPROMPT: snprintf(lab, sizeof lab, "Start the server on the HP %c", sp); break;
    case PS_KASK: snprintf(lab, sizeof lab, "Choose NIBLINK's port"); break;
    case PS_INSTALL: snprintf(lab, sizeof lab, "Installing NIBLINK %d%% %c", pct, sp); break;
    case PS_AWAKE: snprintf(lab, sizeof lab, "HP awake \xC2\xB7 %d", r); break;
    default: snprintf(lab, sizeof lab, "HP asleep"); break;
    }
    snprintf(tipb, sizeof tipb, "%s", st == PS_ASLEEP ? "Click: wake the HP up" :
             st == PS_LOST ? "no beacon or the line failed: Reconnect, or click for device and speed" :
             "Click: device, speed, sleep, quit server");
    SDL_UnlockMutex(W.mu);
    char padded[200];
    snprintf(padded, sizeof padded, "       %s", lab);    /* room for the dot */
    nk_layout_row_push(ctx, 0.72f);
    struct nk_rect b = nk_widget_bounds(ctx);
    static int was_open;
    if (st == PS_ASLEEP) {              /* a click wakes it (any command does; this one redraws its screen) */
        was_open = 0;
        nk_style_push_flags(ctx, &ctx->style.button.text_alignment, NK_TEXT_LEFT);
        if (btn(padded, !busy))
            req(OP_STACK);
        nk_style_pop_flags(ctx);
        tip(b, tipb);
    } else if (nk_combo_begin_label(ctx, padded, nk_vec2(340, pill_h()))) {
        pill_panel(connected, busy, !was_open);
        was_open = 1;
        nk_combo_end(ctx);
    } else {
        was_open = 0;
        tip(b, tipb);
    }
    float d = b.h * 0.42f;
    nk_fill_circle(nk_window_get_canvas(ctx), nk_rect(b.x + 8, b.y + (b.h - d) / 2, d, d), c);
    nk_layout_row_push(ctx, 0.28f);
    int working = st == PS_CONNECTING || st == PS_KPROMPT || st == PS_INSTALL;
    if (working) {
        if (btnt("Cancel", 1, "stop connecting (Esc)"))
            w_cancel();
    } else if (connected) {
        if (btnt("Disconnect", !busy, tipk("close the serial device (the HP stays in server mode)", AC_CONNECT)))
            req_k(OP_DISCONNECT, 1);
    } else if (btnt(st == PS_LOST ? "Reconnect" : "Connect", !busy && devedit[0] && st != PS_KASK,
                    devedit[0] ? tipk("connect to NIBLINK on this device; without it, through the HP's Kermit or XModem server", AC_CONNECT)
                               : "choose a device first: click the field on the left"))
        req_k(OP_CONNECT, 1);
}

/* the HP pane's header cell conn_rect as a small window above the main one: the pill's drop-down
   is drawn over the panes (a popup inside a group is drawn over by what the group draws later) */
static void conn_window(int connected, int busy)
{
    if (conn_rect.w <= 0)
        return;
    nk_window_set_bounds(ctx, "conn", conn_rect);
    nk_style_push_vec2(ctx, &ctx->style.window.padding, nk_vec2(0, 0));
    if (nk_begin(ctx, "conn", conn_rect, NK_WINDOW_NO_SCROLLBAR)) {
        nk_layout_row_begin(ctx, NK_DYNAMIC, conn_rect.h, 2);
        conn_row(connected, busy);
        nk_layout_row_end(ctx);
    }
    nk_end(ctx);
    nk_style_pop_vec2(ctx);
}

/* the breadcrumbs, as their own window over crumb_rect (the switch's drop-down over the panes):
   a switch HOME / portN, then HOME's directories down to the current one (a click goes up there),
   the first ones left out when the row is too short; notes right-aligned; W.mu held */
#define SEP "\xE2\x80\xBA"            /* › */
#define ELL "\xE2\x80\xA6"            /* … */
static void crumbs(int ok)
{
    const hpport_t *pp = W.port >= 0 ? hpport_find(&W.ports, W.port) : NULL;
    float pad = 2 * ctx->style.selectable.padding.x + 4, sw = textw(SEP) + 8, ew = textw(ELL) + 8;
    char root[32], note[96], lab[64];
    if (W.port >= 0)
        snprintf(root, sizeof root, "port%d", W.port);
    else
        snprintf(root, sizeof root, "HOME");
    snprintf(note, sizeof note, "%s%s%s%s", pp && pp->cut ? "unknown object: rest not listed" : "",
             W.dir_stale ? "not current: Refresh" : "", W.dir_stale && show_hidden ? "   " : "",
             show_hidden && W.port < 0 ? "(hidden shown)" : "");
    float cw = textw("port00") + 40, nw = note[0] ? textw(note) + 12 : 0;
    float room = crumb_rect.w - cw - nw - 8;
    int n = W.port < 0 && W.dir_valid ? W.pathn : 0, first = 0;
    if (n > 0) {                        /* the last crumbs that fit */
        float used = 0;
        for (first = n; first > 0; first--) {
            const char *c = first - 1 || W.pathv[0][0] ? W.pathv[first - 1] : "-";
            float wc = sw + textw(c) + pad;
            if (first < n && used + wc > room - (first > 1 ? sw + ew : 0))
                break;
            used += wc;
        }
    }
    nk_layout_row_begin(ctx, NK_STATIC, crumb_rect.h, 2 * WPATH_MAX + 8);
    nk_layout_row_push(ctx, cw);
    if (!ok)
        theme_disable(ctx, 1);
    int np = W.ports_valid ? W.ports.np : 0;
    if (nk_combo_begin_label(ctx, root, nk_vec2(220, 22.0f * (float)(np + 1) + 6))) {
        mfill();
        nk_layout_row_dynamic(ctx, 22, 1);
        nk_bool sel = W.port < 0;
        if (nk_selectable_label(ctx, "HOME", NK_TEXT_LEFT, &sel)) {
            nk_combo_close(ctx);
            if (ok)
                cd_req(CD_HOME);
        }
        for (int i = 0; i < np; i++) {
            const hpport_t *p = &W.ports.p[i];
            char fr[32];
            if (p->ram)
                snprintf(lab, sizeof lab, "port%d   %s free", p->num, fmtsize(p->freen, fr, sizeof fr));
            else
                snprintf(lab, sizeof lab, "port%d   ROM card", p->num);
            sel = W.port == p->num;
            if (nk_selectable_label(ctx, lab, NK_TEXT_LEFT, &sel)) {
                nk_combo_close(ctx);
                if (ok && W.port != p->num)
                    port_req(p->num);
            }
        }
        nk_combo_end(ctx);
    }
    if (!ok)
        theme_disable(ctx, 0);
    float used = cw;
    if (W.port < 0 && W.dir_valid && W.pathn < 0) {
        nk_layout_row_push(ctx, sw);
        nk_label_colored(ctx, SEP, NK_TEXT_CENTERED, pal[C_DIM]);
        nk_layout_row_push(ctx, textw("?") + pad);
        nk_label(ctx, "?", NK_TEXT_LEFT);
        used += sw + textw("?") + pad;
    }
    if (first > 0) {                    /* left out: the whole path as a tooltip */
        char t[300];
        hp_path(t, sizeof t);
        nk_layout_row_push(ctx, sw);
        nk_label_colored(ctx, SEP, NK_TEXT_CENTERED, pal[C_DIM]);
        nk_layout_row_push(ctx, ew);
        struct nk_rect r = nk_widget_bounds(ctx);
        nk_label(ctx, ELL, NK_TEXT_LEFT);
        tip(r, t);
        used += sw + ew;
    }
    for (int i = first; i < n; i++) {
        const char *c = i || W.pathv[0][0] ? W.pathv[i] : "-";
        float wc = textw(c) + pad;
        if (used + sw + wc > crumb_rect.w - nw)
            wc = crumb_rect.w - nw - used - sw;     /* one long name: cut */
        if (wc < 8)
            break;
        nk_layout_row_push(ctx, sw);
        nk_label_colored(ctx, SEP, NK_TEXT_CENTERED, pal[C_DIM]);
        nk_layout_row_push(ctx, wc);
        if (i == n - 1)                 /* the current directory */
            nk_label(ctx, c, NK_TEXT_LEFT);
        else {
            nk_bool sel = 0;
            struct nk_rect r = nk_widget_bounds(ctx);
            if (!ok)
                theme_disable(ctx, 1);
            if (nk_selectable_label(ctx, c, NK_TEXT_LEFT, &sel) && ok)
                cd_to(i + 1);
            if (!ok)
                theme_disable(ctx, 0);
            tip(r, "go up to this directory");
        }
        used += sw + wc;
    }
    if (nw > 0 && crumb_rect.w - used - nw - 4 > 0) {
        nk_layout_row_push(ctx, crumb_rect.w - used - nw - 4);
        nk_spacing(ctx, 1);
        nk_layout_row_push(ctx, nw);
        nk_label_colored(ctx, note, NK_TEXT_RIGHT, pal[C_DIM]);
    }
    nk_layout_row_end(ctx);
}
#undef SEP
#undef ELL

static void crumb_window(int connected, int busy)
{
    if (crumb_rect.w <= 0)
        return;
    nk_window_set_bounds(ctx, "crumbs", crumb_rect);
    nk_style_push_vec2(ctx, &ctx->style.window.padding, nk_vec2(0, 0));
    nk_style_push_vec2(ctx, &ctx->style.window.spacing, nk_vec2(0, 0));
    if (nk_begin(ctx, "crumbs", crumb_rect, NK_WINDOW_NO_SCROLLBAR)) {
        SDL_LockMutex(W.mu);
        crumbs(connected && !busy && !W.busy);
        SDL_UnlockMutex(W.mu);
    }
    nk_end(ctx);
    nk_style_pop_vec2(ctx);
    nk_style_pop_vec2(ctx);
}

/* the status bar, one row: the last message (cut: the whole one as a tooltip); while a job runs
   also the job, its progress and Cancel */
static void status_bar(int busy)
{
    char op[32], st[300], pct[32];
    long done, total;
    int err;
    SDL_LockMutex(W.mu);
    snprintf(op, sizeof op, "%s", W.opname);
    snprintf(st, sizeof st, "%s", W.status);
    err = W.status_err;
    done = W.done;
    total = W.total;
    SDL_UnlockMutex(W.mu);
    nk_layout_row_template_begin(ctx, 22);
    nk_layout_row_template_push_dynamic(ctx);
    if (busy) {
        nk_layout_row_template_push_static(ctx, 120);
        if (total > 0) {
            nk_layout_row_template_push_static(ctx, 160);
            nk_layout_row_template_push_static(ctx, 130);
        }
        nk_layout_row_template_push_static(ctx, 70);
    }
    nk_layout_row_template_end(ctx);
    struct nk_rect r = nk_widget_bounds(ctx);
    const struct nk_user_font *f = ctx->style.font;
    float room = r.w - 2 * ctx->style.text.padding.x;
    char cut[300 + 4];
    snprintf(cut, sizeof cut, "%s", st);
    if (f->width(f->userdata, f->height, st, (int)strlen(st)) > room) {
        tip(r, st);
        size_t n = strlen(st);          /* cut at a character (UTF-8) boundary, "..." after it */
        do {
            while (n > 0 && ((unsigned char)st[--n] & 0xC0) == 0x80)
                ;
            snprintf(cut, sizeof cut, "%.*s...", (int)n, st);
        } while (n > 0 && f->width(f->userdata, f->height, cut, (int)strlen(cut)) > room);
    }
    nk_label_colored(ctx, cut, NK_TEXT_LEFT, err ? pal[C_ERRTEXT] : pal[C_TEXT]);
    if (!busy)
        return;
    {
        static const char spin[] = "|/-\\";
        char b[48];
        snprintf(b, sizeof b, "%c %s", spin[(SDL_GetTicks() / 150) % 4], op);
        nk_label(ctx, b, NK_TEXT_LEFT);
    }
    if (total > 0) {
        nk_size cur = (nk_size)done;
        nk_progress(ctx, &cur, (nk_size)total, nk_false);
        snprintf(pct, sizeof pct, "%ld / %ld nib", done, total);
        nk_label(ctx, pct, NK_TEXT_CENTERED);
    }
    if (btnt("Cancel", 1, "stop the running operation (Esc)"))
        w_cancel();
}

/* a point of window k (its own coordinates) in window j's; inside it (and j open)? */
static int pt_in(int k, struct nk_vec2 m, int j, struct nk_rect r)
{
    int kx = 0, ky = 0, jx = 0, jy = 0;
    if (!gw[k].win || !gw[j].win || r.w <= 0)
        return 0;
    SDL_GetWindowPosition(gw[k].win, &kx, &ky);
    SDL_GetWindowPosition(gw[j].win, &jx, &jy);
    m.x += (float)(kx - jx), m.y += (float)(ky - jy);
    return NK_INBOX(m.x, m.y, r.x, r.y, r.w, r.h);
}

/* the drag ghost, and the drop when the button is released; run in the main and the stack window,
 * acts in the one the press was in (drags go from one to the other) */
static void drag_update(void)
{
    static int was_down_w[GW_N];
    int me = (int)(gcur - gw);
    int *pwas = &was_down_w[me];
#define was_down (*pwas)
    int down = ctx->input.mouse.buttons[NK_BUTTON_LEFT].down;
    struct nk_vec2 m = ctx->input.mouse.pos;
    if ((drag.src != DR_NONE && drag.win != me) || (narrow.m && narrow.win != me)) {
        was_down = down;                /* the other window's press */
        return;
    }
    if (drag.src != DR_NONE && down && !drag.active &&
        (m.x - drag.x) * (m.x - drag.x) + (m.y - drag.y) * (m.y - drag.y) > 36)
        drag.active = 1;
    if (drag.active && down) {
        struct nk_rect r = nk_rect(m.x + 12, m.y + 8, 150, 26);
        if (nk_begin(ctx, "drag", r, NK_WINDOW_NO_SCROLLBAR | NK_WINDOW_BORDER | NK_WINDOW_NO_INPUT)) {
            nk_layout_row_dynamic(ctx, 16, 1);
            nk_label(ctx, drag.label, NK_TEXT_LEFT);
        }
        nk_end(ctx);
    }
    if (was_down && !down && !drag.active && narrow.m) {   /* a click, no drag: only that row */
        memset(narrow.m, 0, (size_t)narrow.n);
        narrow.m[narrow.idx] = 1;
    }
    if (!down)
        narrow.m = NULL;
    if (was_down && !down && drag.active) {
        int to_stk = pt_in(me, m, GW_STK, rect_stk), M = GW_MAIN;   /* the stack window lies on top */
        int to_hp = !to_stk && pt_in(me, m, M, rect_hp);
        int to_pc = !to_stk && pt_in(me, m, M, rect_pc);
        int to_dir = !to_stk && pt_in(me, m, M, rect_dir);
        int ok = !w_busy() && W.connected;
        int to_port = to_dir && W.port >= 0 ? W.port : -1;  /* into the open /portN */
        if (drag.src == DR_DIR && to_dir && dir_at >= 0 && ok) {   /* within the directory: reorder */
            dir_drop(drag.idx, dir_at);
        } else if (drag.src == DR_PC && to_port >= 0 && ok) {     /* files -> a port */
            if (!pcmark[drag.idx]) {
                memset(pcmark, 0, (size_t)npc);
                pcmark[drag.idx] = 1;
            }
            pinst_req(to_port);
        } else if (drag.src == DR_PORT && (to_pc || to_stk) && ok) {   /* port object -> PC/stack */
            SDL_LockMutex(W.mu);
            if (drag.idx < W.ports.no)
                pget_req(drag.idx, to_pc);
            SDL_UnlockMutex(W.mu);
        } else if (drag.src == DR_PC && to_dir && ok) {    /* files -> variables */
            if (!pcmark[drag.idx]) {
                memset(pcmark, 0, (size_t)npc);
                pcmark[drag.idx] = 1;
            }
            for (int i = 0; i < npc; i++)
                if (pcmark[i] && !pcl[i].dir) {
                    char p[PATH_MAX + 300];
                    snprintf(p, sizeof p, "%s/%s", pcdir, pcl[i].name);
                    upload_store(p);
                }
        } else if (drag.src == DR_DIR && to_stk && ok) {   /* variables -> stack: recall */
            SDL_LockMutex(W.mu);
            if (drag.idx < DIRMAX && !dirmark[drag.idx]) {
                memset(dirmark, 0, sizeof dirmark);
                dirmark[drag.idx] = 1;
            }
            vars_marked(OP_RCL);
            SDL_UnlockMutex(W.mu);
        } else if (drag.src == DR_STACK && to_dir && ok) { /* a level -> a variable */
            ask_name(NA_STORE, drag.idx + 1);
        } else if (drag.src == DR_PC && to_stk && ok) {     /* files -> the stack */
            if (!pcmark[drag.idx]) {
                memset(pcmark, 0, (size_t)npc);
                pcmark[drag.idx] = 1;
            }
            upload_stack();
        } else if (drag.src == DR_PC && to_hp && ok) {
            if (!pcmark[drag.idx]) {    /* dragged an unselected one: only that one */
                memset(pcmark, 0, (size_t)npc);
                pcmark[drag.idx] = 1;
            }
            upload_sel();
        } else if (drag.src == DR_STACK && to_pc && !w_busy()) {
            if (!stkmark[drag.idx]) {
                memset(stkmark, 0, sizeof stkmark);
                stkmark[drag.idx] = 1;
            }
            download_marked(W.depth);
        } else if (drag.src == DR_DIR && to_pc && !w_busy() && W.connected) {
            SDL_LockMutex(W.mu);
            if (drag.idx < DIRMAX && !dirmark[drag.idx]) {
                memset(dirmark, 0, sizeof dirmark);
                dirmark[drag.idx] = 1;
            }
            vars_marked(OP_VGET);
            SDL_UnlockMutex(W.mu);
        }
    }
    if (!down) {
        drag.src = DR_NONE;
        drag.active = 0;
    }
    was_down = down;
#undef was_down
}

#ifndef NL_VERSION
#define NL_VERSION "0.1"
#endif

/* Help > Keyboard shortcuts: the table (akey) and the keys handled elsewhere */
/* path for a field or label w pixels wide (font f): ~ for the home folder, then the start cut
   ("...") until it fits; the end (the folder's own name) stays */
static const char *path_fit(const char *path, float w, const struct nk_user_font *f)
{
    static char b[PATH_MAX + 8];
    const char *hm = getenv("HOME");
    size_t hl = hm ? strlen(hm) : 0;
    if (hl > 1 && !strncmp(path, hm, hl) && (path[hl] == '/' || !path[hl]))
        snprintf(b, sizeof b, "~%s", path + hl);
    else
        snprintf(b, sizeof b, "%s", path);
    const char *p = b;
    float dw = f->width(f->userdata, f->height, "...", 3);
    if (f->width(f->userdata, f->height, p, (int)strlen(p)) <= w)
        return b;
    while (*p && dw + f->width(f->userdata, f->height, p, (int)strlen(p)) > w) {
        const char *n = strchr(p + 1, '/');
        p = n ? n : p + strlen(p);
    }
    if (!*p)                            /* not even the last folder fits: its end */
        p = strrchr(b, '/') ? strrchr(b, '/') : b;
    memmove(b + 3, p, strlen(p) + 1);
    memcpy(b, "...", 3);
    return b;
}

/* lines a greedy word wrap of t needs in width w (as nk_label_wrap breaks it) */
static int wrap_lines(const char *t, float w)
{
    const struct nk_user_font *f = ctx->style.font;
    int n = 1;
    float x = 0, sp = f->width(f->userdata, f->height, " ", 1);
    for (const char *p = t; *p;) {
        const char *e = p;
        while (*e && *e != ' ')
            e++;
        float ww = f->width(f->userdata, f->height, p, (int)(e - p));
        if (x > 0 && x + sp + ww > w)
            n++, x = ww;
        else
            x += (x > 0 ? sp : 0) + ww;
        p = *e ? e + 1 : e;
    }
    return n;
}

/* a row of the table: keys (30 %) and what they do (70 %, wrapped) */
static void keys_row(const char *keys, const char *what, float w)
{
    float dw = w * 0.7f - ctx->style.window.spacing.x - 2 * ctx->style.text.padding.x;
    nk_layout_row_begin(ctx, NK_DYNAMIC, 18.0f * (float)wrap_lines(what, dw), 2);
    nk_layout_row_push(ctx, 0.3f);
    nk_label_colored(ctx, keys, NK_TEXT_ALIGN_LEFT | NK_TEXT_ALIGN_TOP, pal[C_LINK]);
    nk_layout_row_push(ctx, 0.7f);
    nk_label_wrap(ctx, what);
    nk_layout_row_end(ctx);
}

static void keys_list(float w)
{
    static const char *const more[][2] = {
        { "Up / Down", "The selection in a list; in the preview: the next object" },
        { "Double click", "Open a folder or directory; a file or variable: upload / download it" },
        { "Right click", "The row's menu" },
        { "Shift+click, " MOD "+click", "Select a range; add or remove one" },
        { "Stack window", "" },
        { "Typing", "The command line; Enter runs it on the HP (<< >> -> become \xC2\xAB \xC2\xBB \xE2\x86\x92)" },
        { "Enter (empty line)", "DUP; a selected level: PICK it" },
        { "Backspace (empty line)", "DROP the selected levels, else level 1" },
        { "Right (empty line)", "SWAP" },
        { "Up / Down (empty line)", "Select a level" },
        { "Esc", "Clear the line, then the selection, then close the window" },
        { "Debugger", "" },
        { "F5 or G", "Go: full speed to the end or the next hook" },
        { "F6 or R", "Run to the next breakpoint" },
        { "Right click a code line", "Run to here; the breakpoint on/off" },
        { "F7 or I", "Into" },
        { "F8 or N", "Over (next)" },
        { "F9 or O", "Out" },
        { "S / Shift+S", "RPL: skip the next object / the rest (SEMI)" },
        { "E", "RPL: level 1 as the next object" },
    };
    for (int a = 0; a < AC_N; a++)
        keys_row(ac_keys(a), akey[a].what, w);
    for (size_t i = 0; i < sizeof more / sizeof *more; i++) {
        if (!more[i][1][0]) {
            nk_layout_row_dynamic(ctx, 26, 1);
            nk_label_colored(ctx, more[i][0], NK_TEXT_LEFT, pal[C_LINK]);
            continue;
        }
        keys_row(more[i][0], more[i][1], w);
    }
}

#include "nl_icon.h"                    /* generated: nl_icon_png[] (icon/mkicon.py, 256 x 256) */

/* the built-in NIBLINK library's CRC (the last 4 nibbles of the library object, as W sends it) */
static unsigned builtin_crc(void)
{
    size_t fb;
    const uint8_t *f = nl_niblink_file(W.hp.wmodel, W.hp.wlite, &fb);
    uint8_t n[10];
    if (fb < 8 + 10)
        return 0;
    nl_bytes_to_nibs(f + 8, 5, 10, n);
    size_t len = 5 + nl_nibs_num(n + 5);         /* the library object: prolog + its size field */
    if (len > 2 * (fb - 8))
        return 0;
    uint8_t c[5] = { 0 };
    size_t at = 8 + (len - 4) / 2;              /* the 4 nibbles from nibble len - 4 */
    uint8_t t[6];
    nl_bytes_to_nibs(f + at, 3, 6, t);
    memcpy(c, t + ((len - 4) & 1), 4);
    return (unsigned)(c[0] | c[1] << 4 | c[2] << 8 | c[3] << 12);
}

static void about_text(char *t, size_t n)
{
    unsigned bc = builtin_crc(), hc = 0;
    int con = 0;
    SDL_LockMutex(W.mu);
    con = W.connected;
    hc = W.hp.wcrc;
    SDL_UnlockMutex(W.mu);
    snprintf(t, n, "NibLink %s (built %s)\nNIBLINK library 1723 (#6BB), CRC %04X\n%s%s%s\nSDL %d.%d.%d, %s",
             NL_VERSION, __DATE__, bc, con ? "Connected HP: " : "Not connected",
             con ? (hc == bc ? "the same library" : "another library (updated on connect)") : "",
             "", SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_MICRO_VERSION,
#ifdef __APPLE__
             "macOS"
#elif defined _WIN32
             "Windows"
#else
             "Linux"
#endif
             );
}

/* a thin line across the row (Help's headings, About's sections) */
static void hairline(float hgt)
{
    struct nk_rect r;
    nk_layout_row_dynamic(ctx, hgt, 1);
    if (nk_widget(&r, ctx) == NK_WIDGET_INVALID)
        return;
    float y = r.y + r.h / 2;
    nk_stroke_line(nk_window_get_canvas(ctx), r.x, y, r.x + r.w, y, 1.0f, pal[C_FAINT]);
}

/* About: the icon, the name, what it is, the versions, the license; Copy for bug reports */
static void about_window(int w, int h)
{
    (void)h;
    if (!gcur->icon) {
        SDL_Surface *sf = SDL_LoadPNG_IO(SDL_IOFromConstMem(nl_icon_png, sizeof nl_icon_png), true);
        if (sf) {
            gcur->icon = SDL_CreateTextureFromSurface(ren, sf);
            SDL_DestroySurface(sf);
            if (gcur->icon)
                SDL_SetTextureScaleMode(gcur->icon, SDL_SCALEMODE_LINEAR);
        }
    }
    char t[400];
    about_text(t, sizeof t);
    char *l2 = strchr(t, '\n'), *l3 = l2 ? strchr(l2 + 1, '\n') : NULL, *l4 = l3 ? strchr(l3 + 1, '\n') : NULL;
    if (l2) *l2++ = 0;
    if (l3) *l3++ = 0;
    if (l4) *l4++ = 0;
    nk_layout_row_begin(ctx, NK_STATIC, 112, 2);
    nk_layout_row_push(ctx, 112);
    if (gcur->icon)
        nk_image(ctx, nk_image_ptr(gcur->icon));
    else
        nk_spacing(ctx, 1);
    nk_layout_row_push(ctx, (float)w - 112 - 60);
    if (nk_group_begin(ctx, "abouthead", NK_WINDOW_NO_SCROLLBAR)) {
        nk_layout_row_dynamic(ctx, 38, 1);
        nk_style_push_font(ctx, &tfont);
        nk_label(ctx, "NibLink", NK_TEXT_LEFT);
        nk_style_pop_font(ctx);
        nk_layout_row_dynamic(ctx, 18, 1);
        nk_label_colored(ctx, t + 8, NK_TEXT_LEFT, pal[C_DIM]);       /* "NibLink " cut: the version */
        nk_label(ctx, "Fast link between the PC and an HP48GX, HP48SX or HP49G.", NK_TEXT_LEFT);
        nk_label(ctx, "Files, backups, the stack and a debugger, over the serial cable.", NK_TEXT_LEFT);
        nk_group_end(ctx);
    }
    nk_layout_row_end(ctx);
    hairline(14);
    nk_layout_row_dynamic(ctx, 18, 1);
    if (l2)
        nk_label_colored(ctx, l2, NK_TEXT_LEFT, pal[C_DIM]);
    if (l3)
        nk_label_colored(ctx, l3, NK_TEXT_LEFT, pal[C_DIM]);
    if (l4)
        nk_label_colored(ctx, l4, NK_TEXT_LEFT, pal[C_DIM]);
    hairline(14);
    nk_layout_row_begin(ctx, NK_DYNAMIC, 26, 2);
    nk_layout_row_push(ctx, 0.70f);
    nk_label(ctx, "Copyright \xC2\xA9 2026 Fabian Hassler. MIT License.", NK_TEXT_LEFT);
    nk_layout_row_push(ctx, 0.30f);
    if (btnt("Copy version info", 1, "The versions above as text, for a bug report")) {
        about_text(t, sizeof t);
        SDL_SetClipboardText(t);
        SDL_LockMutex(W.mu);
        snprintf(W.status, sizeof W.status, "version info copied");
        SDL_UnlockMutex(W.mu);
    }
    nk_layout_row_end(ctx);
}

/* Help at section sec (F1, the menu) */
static void help_open(int sec)
{
    show_help = 1;
    help_sec = sec >= 0 && sec < HS_N ? sec : HS_START;
}

/* the help section of own window k, -1 none (F1 there) */
static int help_sec_of(int k)
{
    static const struct { int gw, sec; } map[] = {
        { GW_DBG, HS_DEBUG }, { GW_PV, HS_PREVIEW }, { GW_CAP, HS_CAPTURE }, { GW_STK, HS_STACK },
        { GW_BK, HS_BACKUP }, { GW_BKW, HS_BACKUP }, { GW_HIST, HS_BACKUP }, { GW_RS, HS_BACKUP },
        { GW_SET, HS_SETTINGS }, { GW_RO, HS_HPDIR }, { GW_LC, HS_DEBUG },
    };
    for (size_t i = 0; i < sizeof map / sizeof *map; i++)
        if (map[i].gw == k)
            return map[i].sec;
    return -1;
}

/* F1: the section of where the user is (the focused window; in the main one the pane clicked last) */
static int help_context(void)
{
    SDL_Window *f = SDL_GetKeyboardFocus();
    for (int k = 1; f && k < GW_N; k++)
        if (gw[k].win == f && help_sec_of(k) >= 0)
            return help_sec_of(k);
    if (f && gw[GW_HELP].win == f)
        return help_sec;
    if (!W.connected)
        return HS_START;
    return pcfocus ? HS_PC : hpfocus == DR_STACK ? HS_STACK : HS_HPDIR;
}

/* the help text's tokens (help.c): {k:NAME} the keys of action NAME on this system, {MOD} Cmd or
   Ctrl, {CFG} the settings folder, {mac:text} text only on macOS, [[Label|NAME]] a link: "Label (keys)", a click runs the
   action */
static const struct { const char *n; int a; } acname[] = {
    { "UPLOAD", AC_UPLOAD }, { "UPSTACK", AC_UPSTACK }, { "UP", AC_UP }, { "BACK", AC_BACK }, { "GOTO", AC_GOTO },
    { "REFRESH", AC_REFRESH }, { "SETTINGS", AC_SETTINGS }, { "QUIT", AC_QUIT }, { "UNDO", AC_UNDO },
    { "COPY", AC_COPY }, { "PASTE", AC_PASTE }, { "SELALL", AC_SELALL }, { "DESEL", AC_DESEL },
    { "RENAME", AC_RENAME }, { "PROPS", AC_PROPS }, { "PREVIEW", AC_PREVIEW }, { "FILTER", AC_FILTER },
    { "HIDDEN", AC_HIDDEN }, { "STKWIN", AC_STKWIN }, { "CONNECT", AC_CONNECT }, { "DOWNLOAD", AC_DOWNLOAD },
    { "NEWDIR", AC_NEWDIR }, { "HOME", AC_HOME }, { "BACKUP", AC_BACKUP }, { "BACKUPC", AC_BACKUPC },
    { "HELP", AC_HELP },
};

static int ac_byname(const char *n, int len)
{
    for (size_t i = 0; i < sizeof acname / sizeof *acname; i++)
        if ((int)strlen(acname[i].n) == len && !memcmp(acname[i].n, n, (size_t)len))
            return acname[i].a;
    return -1;
}

/* the pref folder for {CFG} (SDL's: macOS ~/Library/Application Support/niblink, Linux
   $XDG_CONFIG_HOME/niblink or ~/.config/niblink, Windows %APPDATA%\niblink), a leading home as ~ */
static const char *cfg_dir(void)
{
    static char t[PATH_MAX];
    char *d = SDL_GetPrefPath(NULL, "niblink");
    const char *h = getenv("HOME");
    size_t n, hl = h ? strlen(h) : 0;
    snprintf(t, sizeof t, "%s", d ? d : "the settings folder");
    SDL_free(d);
    n = strlen(t);
    if (n > 1 && (t[n - 1] == '/' || t[n - 1] == '\\'))
        t[n - 1] = 0;
#ifndef _WIN32
    if (hl > 1 && !strncmp(t, h, hl) && t[hl] == '/')
        memmove(t + 1, t + hl, strlen(t + hl) + 1), t[0] = '~';
#else
    (void)hl;
#endif
    return t;
}

/* help section links [[Label|#NAME]] (the at[] value is 64 + the section) */
static int hsec_byname(const char *n, int len)
{
    static const char *const nm[HS_N] = { "START", "MODELS", "PC", "HPDIR", "STACK", "PREVIEW", "TEXT", "BACKUP",
        "CAPTURE", "DEBUG", "SETTINGS", "SELECT", "MENUS", "CANCEL", "ERRORS", "HOW", "CREDITS", "KEYS" };
    for (int i = 0; i < HS_N; i++)
        if ((int)strlen(nm[i]) == len && !memcmp(nm[i], n, (size_t)len))
            return 64 + i;
    return -1;
}

/* p[0..len) with the tokens expanded into out; at[i] = the action of a link's byte, -2 code, else -1 */
static int help_expand(const char *p, int len, char *out, signed char *at, int max)
{
    int k = 0, code = 0;
    for (int i = 0; i < len && k < max - 1;) {
        const char *e;
        char t[1100];
        int a = -1, tl = 0;
        if (p[i] == '`') {              /* `code`: monospaced (at -2), taken as it is */
            code = !code, i++;
            continue;
        }
        if (code) {
            out[k] = p[i], at[k++] = -2, i++;
            continue;
        }
        if (p[i] == '{' && (e = memchr(p + i, '}', (size_t)(len - i)))) {
            if (!strncmp(p + i, "{MOD}", 5))
                tl = snprintf(t, sizeof t, "%s", MOD);
            else if (!strncmp(p + i, "{CFG}", 5))
                tl = snprintf(t, sizeof t, "%s", cfg_dir());
            else if (!strncmp(p + i, "{mac:", 5))       /* only on macOS */
#ifdef __APPLE__
                tl = snprintf(t, sizeof t, "%.*s", (int)(e - p - i - 5), p + i + 5);
#else
                tl = 0;
#endif
            else if (!strncmp(p + i, "{k:", 3) && (a = ac_byname(p + i + 3, (int)(e - p - i - 3))) >= 0)
                tl = snprintf(t, sizeof t, "%s", ac_keys(a));
            else {
                out[k] = p[i], at[k++] = -1, i++;
                continue;
            }
            a = -1;
            i = (int)(e - p) + 1;
        } else if (p[i] == '[' && i + 1 < len && p[i + 1] == '[' &&
                   (e = strstr(p + i, "]]")) && e < p + len) {
            const char *bar = memchr(p + i, '|', (size_t)(e - p - i));
            int ll = (int)((bar ? bar : e) - p - i - 2);
            a = bar ? ac_byname(bar + 1, (int)(e - bar - 1)) : -1;
            if (bar && bar[1] == '#')                   /* [[Label|#SECTION]]: a help section, at = 64 + it */
                a = hsec_byname(bar + 2, (int)(e - bar - 2));
            const char *ks = a >= 0 && a < 64 ? ac_keys(a) : "";
            tl = snprintf(t, sizeof t, ks[0] ? "%.*s (%s)" : "%.*s", ll, p + i + 2, ks);
            i = (int)(e - p) + 2;
        } else {
            out[k] = p[i], at[k++] = -1, i++;
            continue;
        }
        for (int j = 0; j < tl && k < max - 1; j++)
            out[k] = t[j], at[k++] = (signed char)a;
    }
    out[k] = 0;
    return k;
}

/* the width of help text p[0..n): code runs (at -2) in the monospaced font */
static float help_width(const char *p, const signed char *at, int n)
{
    float w = 0;
    for (int i = 0; i < n;) {
        int j = i;
        while (j < n && (at[j] == -2) == (at[i] == -2))
            j++;
        const struct nk_user_font *f = at[i] == -2 ? &cfont : &bfont;
        w += f->width(f->userdata, f->height, p + i, j - i);
        i = j;
    }
    return w;
}

/* one line of help text: plain runs in the text color, code monospaced, links in the link color
   (gray when they can't run now), underlined under the mouse; a click on one runs its action */
static void help_line(const char *p, const signed char *at, int n, struct nk_rect r)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    float x = r.x;
    for (int i = 0; i < n;) {
        int j = i;
        while (j < n && at[j] == at[i])
            j++;
        const struct nk_user_font *f = at[i] == -2 ? &cfont : &bfont;
        float y = r.y + (r.h - bfont.height) / 2 + (bfont.height - f->height) * 0.7f;  /* (baselines about level) */
        float w = f->width(f->userdata, f->height, p + i, j - i);
        struct nk_rect b = nk_rect(x, r.y, w, r.h);
        struct nk_color c = ctx->style.text.color;
        if (at[i] >= 0) {
            int ok = 1;
            if (at[i] < 64) {
                SDL_LockMutex(W.mu);
                ok = ac_ok(at[i]);
                SDL_UnlockMutex(W.mu);
            }
            c = ok ? pal[C_LINK] : pal[C_HIDDEN];
            if (ok && nk_input_is_mouse_hovering_rect(&ctx->input, b))
                nk_stroke_line(cv, x, y + f->height + 1, x + w, y + f->height + 1, 1.0f, c);
            if (ok && nk_input_is_mouse_hovering_rect(&ctx->input, b) &&   /* released over it, pressed on it */
                nk_input_is_mouse_released(&ctx->input, NK_BUTTON_LEFT) &&
                nk_input_has_mouse_click_in_rect(&ctx->input, NK_BUTTON_LEFT, b))
            {
                if (at[i] < 64)
                    ac_run(at[i]);
                else {
                    help_sec = at[i] - 64;
                    nk_group_set_scroll(ctx, "helpbody", 0, 0);
                }
            }
        }
        nk_draw_text(cv, nk_rect(x, y, w + 2, f->height), p + i, j - i, f, nk_rgba(0, 0, 0, 0), c);
        x += w;
        i = j;
    }
}

/* one paragraph wrapped to width (the text font), a little space after it; "• " starts a list item:
   the bullet in its own column, the wrapped lines under the text */
static void help_para(const char *src, int slen, float width, int *was_item)
{
    const struct nk_user_font *f = &bfont;
    const float ind = 16;
    char buf[2048];
    signed char at[2048];
    int len = help_expand(src, slen, buf, at, (int)sizeof buf);
    if (len > 3 && !memcmp(buf, "## ", 3)) {     /* a subsection heading: bold (drawn twice, 1 px apart) */
        struct nk_rect r;
        struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
        nk_layout_row_dynamic(ctx, 2, 1);
        nk_spacing(ctx, 1);
        *was_item = 0;
        nk_layout_row_dynamic(ctx, 20, 1);
        if (nk_widget(&r, ctx) != NK_WIDGET_INVALID) {
            float y = r.y + (r.h - f->height) / 2;
            for (int k = 0; k < 2; k++)
                nk_draw_text(cv, nk_rect(r.x + (float)k, y, r.w, f->height), buf + 3, len - 3, f,
                             nk_rgba(0, 0, 0, 0), ctx->style.text.color);
        }
        return;
    }
    const char *p = buf;
    const signed char *ap = at;
    int bullet = len >= 4 && !memcmp(p, "\xE2\x80\xA2 ", 4), first = 1;
    int tight = bullet || (len > 0 && p[len - 1] == ':');   /* a list (and its intro): no gap */
    if (*was_item && !bullet) {         /* the end of a list: the gap before the next paragraph */
        nk_layout_row_dynamic(ctx, 1, 1);
        nk_spacing(ctx, 1);
    }
    *was_item = bullet;
    if (bullet)
        p += 4, ap += 4, len -= 4, width -= ind;
    while (len > 0) {
        int n = 0, cut = 0;             /* the most words that fit */
        while (n < len) {
            int e = n;
            while (e < len && (p[e] != ' ' || ap[e] == -2))   /* (a code run is not broken) */
                e++;
            if (cut && help_width(p, ap, e) > width)
                break;
            cut = e;
            n = e + 1;
        }
        if (!cut)
            cut = len;
        struct nk_rect r;
        if (bullet) {
            nk_layout_row_begin(ctx, NK_STATIC, 19, 2);
            nk_layout_row_push(ctx, ind - 4);
            if (first)
                nk_label(ctx, "\xE2\x80\xA2", NK_TEXT_LEFT);
            else
                nk_spacing(ctx, 1);
            nk_layout_row_push(ctx, width + 4);
            if (nk_widget(&r, ctx) != NK_WIDGET_INVALID)
                help_line(p, ap, cut, r);
            nk_layout_row_end(ctx);
        } else {
            nk_layout_row_dynamic(ctx, 19, 1);
            if (nk_widget(&r, ctx) != NK_WIDGET_INVALID)
                help_line(p, ap, cut, r);
        }
        first = 0;
        p += cut, ap += cut, len -= cut;
        while (len > 0 && *p == ' ')
            p++, ap++, len--;
    }
    if (tight)
        return;
    nk_layout_row_dynamic(ctx, 1, 1);     /* (+ the row spacing: a paragraph's gap) */
    nk_spacing(ctx, 1);
}

/* the help (F1) and about windows: own windows above the main one, closed with x or Esc.
   Help: the contents on the left, the section on the right (its heading, the text wrapped). */
static void help_window(int w, int h)
{
    nk_style_push_vec2(ctx, &ctx->style.window.padding, nk_vec2(18, 14));
    int ok = nk_begin(ctx, "help", nk_rect(0, 0, (float)w, (float)h), NK_WINDOW_NO_SCROLLBAR);
    nk_style_pop_vec2(ctx);
    if (ok && show_help == 2)
        about_window(w, h);
    else if (ok) {
        const float tw = 190, gap = 14;
        float ch = (float)h - 28;
        nk_style_push_font(ctx, &bfont);        /* the help's text is 1 pt larger than the app's */
        nk_layout_row_begin(ctx, NK_STATIC, ch, 2);
        nk_layout_row_push(ctx, tw);
        if (nk_group_begin(ctx, "helptoc", NK_WINDOW_NO_SCROLLBAR)) {
            for (int i = 0; i < HS_N; i++) {
                if (i == HS_KEYS) {
                    hairline(10);
                }
                nk_layout_row_dynamic(ctx, 24, 1);
                nk_bool on = i == help_sec;
                if (nk_selectable_label(ctx, help_secs[i].title, NK_TEXT_LEFT, &on) && i != help_sec) {
                    help_sec = i;
                    nk_group_set_scroll(ctx, "helpbody", 0, 0);
                }
            }
            nk_group_end(ctx);
        }
        nk_layout_row_push(ctx, (float)w - tw - 36 - gap);
        if (nk_group_begin(ctx, "helpbody", 0)) {
            float bw = (float)w - tw - 36 - gap - 30;    /* the group's padding and scrollbar */
            nk_layout_row_dynamic(ctx, 32, 1);
            nk_style_push_font(ctx, &hfont);
            nk_label(ctx, help_secs[help_sec].title, NK_TEXT_LEFT);
            nk_style_pop_font(ctx);
            hairline(10);
            if (help_sec == HS_KEYS)
                keys_list(bw);
            else {
                int item = 0;
                for (const char *p = help_secs[help_sec].text, *e; *p; p = *e ? e + 1 : e) {
                    if (!(e = strchr(p, '\n')))
                        e = p + strlen(p);
                    help_para(p, (int)(e - p), bw, &item);
                }
            }
            nk_group_end(ctx);
        }
        nk_layout_row_end(ctx);
        nk_style_pop_font(ctx);
    }
    nk_end(ctx);
}

/* ---- preview (Space): the selected object of the HP pane, decoded on the PC (objview.c) ---- */
static struct {
    int open, src, libnum, idlen, hex, seen;
    long level;
    unsigned char id[128];
    char name[200];             /* what it shows */
    int have;                   /* v holds a decoded object */
    objview_t v;
    uint8_t *nibs;              /* the object (a copy of W.pv) */
    long n, size;
    char err[200];
    char *buf, **lines;         /* the text shown (view or hex), split in place */
    int nlines, shown_hex;
} pv = { .src = -2 };
static int pv_log;                      /* test runs: each preview result on stderr */

static void pv_clear(void)
{
    if (pv.have)
        ov_free(&pv.v);
    pv.have = 0;
    free(pv.nibs);
    pv.nibs = NULL;
    free(pv.buf);
    free(pv.lines);
    pv.buf = NULL;
    pv.lines = NULL;
    pv.nlines = 0;
    pv.n = pv.size = 0;
    pv.err[0] = 0;
}

/* the text to show as lines (pv.hex: the dump) */
static void pv_lines(void)
{
    free(pv.buf);
    free(pv.lines);
    pv.lines = NULL;
    pv.nlines = 0;
    pv.shown_hex = pv.hex;
    pv.buf = pv.hex ? ov_hex(pv.nibs, pv.n) : pv.have && pv.v.text ? strdup(pv.v.text) : NULL;
    if (!pv.buf)
        return;
    int k = 1;
    for (char *c = pv.buf; *c; c++)
        k += *c == '\n';
    if (!(pv.lines = malloc(sizeof *pv.lines * (size_t)k)))
        return;
    for (char *c = pv.buf, *l = c;; c++)
        if (!*c || *c == '\n') {
            int end = !*c;
            *c = 0;
            if (!end || *l || !pv.nlines)
                pv.lines[pv.nlines++] = l;
            if (end)
                break;
            l = c + 1;
        }
}

/* the key of the selected row (pvfocus); 0: none. W.mu held */
static int pv_key(int *src, long *level, int *libnum, unsigned char *id, int *idlen, char *name)
{
    *libnum = -1;
    *idlen = 0;
    if (pvfocus == DR_STACK && stksel >= 0 && stksel < W.depth && stksel < WSTK_MAX) {
        *src = 0;
        *level = stksel + 1;
        snprintf(name, 200, "Level %d", stksel + 1);
        return 1;
    }
    if (pvfocus == DR_DIR && W.port < 0 && W.dir_valid && dirsel >= 0 && dirsel < W.dir.n &&
        W.dir.e[dirsel].idlen) {
        const hpent_t *e = &W.dir.e[dirsel];
        *src = XS_DIR;
        *level = 0;
        *idlen = e->idlen;
        memcpy(id, e->id, (size_t)e->idlen);
        snprintf(name, 200, "%s", e->name);
        return 1;
    }
    if (pvfocus == DR_PORT && W.port >= 0 && W.ports_valid && portsel >= 0 && portsel < W.ports.no) {
        const hpent_t *e = &W.ports.o[portsel];
        *src = XS_PORT;
        *level = W.port;
        *libnum = e->libnum;
        *idlen = e->idlen;
        memcpy(id, e->id, (size_t)e->idlen);
        if (e->libnum >= 0)
            snprintf(name, 200, ":%d: %d %s", W.port, e->libnum, e->idlen ? e->name : "");
        else
            snprintf(name, 200, ":%d: %s", W.port, e->name);
        return 1;
    }
    return 0;
}

static void pv_request(int all)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_PEEK;
    r.src = pv.src;
    r.level = pv.level;
    r.libnum = pv.libnum;
    r.idlen = pv.idlen;
    memcpy(r.id, pv.id, (size_t)pv.idlen);
    r.to = all;
    submit(&r);
}

/* every frame while open: follow the selection, take the worker's result. W.mu held */
static void pv_sync(void)
{
    int src, libnum, idlen;
    long level;
    unsigned char id[128];
    char name[200];
    if (pv.nibs && pv.hex != pv.shown_hex)
        pv_lines();
    if (pv.src == -3)                   /* test op pvfile: a PC file, no HP */
        return;
    if (pvfocus == DR_PC) {             /* a PC file: decoded here, no HP needed */
        static char path[PATH_MAX + 300];
        char p[PATH_MAX + 300] = "";
        if (pcsel >= 0 && pcsel < npc && !pcl[pcsel].dir)
            snprintf(p, sizeof p, "%s/%s", pcdir, pcl[pcsel].name);
        if (pv.src == -4 && !strcmp(p, path))
            return;
        snprintf(path, sizeof path, "%s", p);
        pv_clear();
        pv.src = -4;
        pv.idlen = 0;
        if (!p[0]) {
            snprintf(pv.name, sizeof pv.name, "nothing selected");
            return;
        }
        snprintf(pv.name, sizeof pv.name, "%s", pcl[pcsel].name);
        uint8_t *o = NULL;
        long n = 0;
        char msg[NL_MSGLEN];
        if (nl_read_hpfile(p, &o, &n, msg)) {   /* no HP binary file: its bytes as a string */
            FILE *f = fopen(p, "rb");
            long nb = 0;
            uint8_t *b = f ? malloc(1L << 20) : NULL;
            if (b)
                nb = (long)fread(b, 1, 1L << 20, f);
            if (f)
                fclose(f);
            if (b && (o = malloc((size_t)(10 + 2 * nb + 1)))) {
                uint8_t t[6];
                static const uint8_t pro[5] = { 0xC, 0x2, 0xA, 0x2, 0x0 };    /* 02A2C, low nibble first */
                memcpy(o, pro, 5);
                nl_num_nibs((unsigned long)(5 + 2 * nb), t);
                memcpy(o + 5, t, 5);
                nl_bytes_to_nibs(b, (size_t)nb, (size_t)(2 * nb), o + 10);
                n = 10 + 2 * nb;
            } else
                snprintf(pv.err, sizeof pv.err, "%s: cannot read", pv.name);
            free(b);
        }
        if (o) {
            pv.nibs = o;
            pv.n = pv.size = n;
            pv.have = !ov_decode(o, n, &pv.v);
        }
        pv_lines();
        if (pv_log)
            fprintf(stderr, "preview: %s | %s | %ld/%ld | %.80s\n", pv.name, pv.have ? pv.v.title : pv.err,
                    pv.n, pv.size, pv.nlines ? pv.lines[0] : "");
        return;
    }
    if (!pv_key(&src, &level, &libnum, id, &idlen, name)) {
        if (pv.src != -1) {
            pv_clear();
            pv.src = -1;
            snprintf(pv.name, sizeof pv.name, "nothing selected");
        }
    } else if (src != pv.src || level != pv.level || libnum != pv.libnum || idlen != pv.idlen ||
               memcmp(id, pv.id, (size_t)idlen) || strcmp(name, pv.name)) {
        pv_clear();
        pv.src = src;
        pv.level = level;
        pv.libnum = libnum;
        pv.idlen = idlen;
        memcpy(pv.id, id, (size_t)idlen);
        snprintf(pv.name, sizeof pv.name, "%s", name);
        if (W.connected)
            pv_request(0);
        else
            snprintf(pv.err, sizeof pv.err, "not connected");
    }
    if (W.pv.seq != pv.seen) {
        pv.seen = W.pv.seq;
        if (W.pv.src == pv.src && W.pv.level == pv.level && W.pv.libnum == pv.libnum &&
            W.pv.idlen == pv.idlen && !memcmp(W.pv.id, pv.id, (size_t)pv.idlen)) {
            pv_clear();
            snprintf(pv.err, sizeof pv.err, "%s", W.pv.err);
            if (W.pv.nibs && (pv.nibs = malloc((size_t)W.pv.n + 1))) {
                memcpy(pv.nibs, W.pv.nibs, (size_t)W.pv.n);
                pv.n = W.pv.n;
                pv.size = W.pv.size;
                pv.have = !ov_decode(pv.nibs, pv.n, &pv.v);
            }
            pv_lines();
            if (pv_log)
                fprintf(stderr, "preview: %s | %s | %ld/%ld | %.80s\n", pv.name, pv.have ? pv.v.title : pv.err,
                        pv.n, pv.size, pv.nlines ? pv.lines[0] : "");
        }
    }
    if (pv.nibs && pv.hex != pv.shown_hex)
        pv_lines();
}

/* the grob in b: as large as fits (whole multiples when it's small), LCD colors */
static void grob_draw(const objview_t *v, struct nk_rect b)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    float s = b.w / (float)v->w < b.h / (float)v->h ? b.w / (float)v->w : b.h / (float)v->h;
    if (s >= 1)
        s = (float)(int)s;
    float gw = s * (float)v->w, gh = s * (float)v->h, x0 = b.x + (b.w - gw) / 2, y0 = b.y + (b.h - gh) / 2;
    nk_fill_rect(cv, nk_rect(x0 - 4, y0 - 4, gw + 8, gh + 8), 0, nk_rgb(186, 196, 168));
    for (int y = 0; y < v->h; y++) {
        const unsigned char *row = v->pix + (long)y * v->w;
        for (int x = 0; x < v->w;) {
            if (!row[x]) {
                x++;
                continue;
            }
            int x1 = x;
            while (x1 < v->w && row[x1])
                x1++;
            nk_fill_rect(cv, nk_rect(x0 + s * (float)x, y0 + s * (float)y, s * (float)(x1 - x),
                                     s < 1 ? 1 : s), 0, nk_rgb(28, 34, 40));
            x = x1;
        }
    }
}

static void pv_grob(struct nk_rect b)
{
    grob_draw(&pv.v, b);
}

/* ---- Capture: the HP's printed screen (ON+1, flag -34) or PICT, Copy / Save as grob ---- */
static struct {
    int open, seq;
    uint8_t *nibs;              /* the grob object (a copy of W.cap) */
    long n;
    objview_t v;
    int have, bands;
    char src[24];
    char test_file[512];        /* test op capsave/pictsave: save the first whole picture there */
    int test_print;             /* 1: wait for a whole print (then stop listening) */
} cp;

static void cp_sync(void)       /* under W.mu */
{
    if (W.cap_seq == cp.seq)
        return;
    cp.seq = W.cap_seq;
    if (cp.have)
        ov_free(&cp.v);
    free(cp.nibs);
    cp.nibs = NULL, cp.have = 0;
    if (W.cap && (cp.nibs = malloc((size_t)W.ncap))) {
        memcpy(cp.nibs, W.cap, (size_t)W.ncap);
        cp.n = W.ncap;
        cp.have = !ov_decode(cp.nibs, cp.n, &cp.v) && cp.v.kind == OV_GROB;
    }
    cp.bands = W.cap_bands;
    snprintf(cp.src, sizeof cp.src, "%s", W.cap_src);
}

/* Save as grob: an HP binary file in the PC pane's folder (or path) */
static void cp_save(const char *path)
{
    char p[PATH_MAX + 64], m[NL_MSGLEN];
    if (path)
        snprintf(p, sizeof p, "%s", path);
    else {
        time_t now = time(NULL);
        struct tm tm;
        char f[64];
        localtime_r(&now, &tm);
        strftime(f, sizeof f, "%Y%m%d-%H%M%S", &tm);
        snprintf(p, sizeof p, "%s/%s-%s.hp", pcdir, strcmp(cp.src, "PICT") ? "screen" : "pict", f);
    }
    int r = nl_write_hpfile(p, cp.nibs, cp.n, W.hp.wmodel, m);
    SDL_LockMutex(W.mu);
    if (r)
        snprintf(W.status, sizeof W.status, "save: %s", m);
    else
        snprintf(W.status, sizeof W.status, "saved as %s", p);
    W.status_err = r != 0;
    SDL_UnlockMutex(W.mu);
    pc_dirty = 1;
}

static void cp_show(void)
{
    cp.open = 1;
}

static const void *cp_clipdata(void *ud, const char *mime, size_t *size)
{
    (void)mime;
    SDL_IOStream *io = ud;
    *size = (size_t)SDL_GetIOSize(io);
    return SDL_GetPointerProperty(SDL_GetIOProperties(io), SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, NULL);
}

static void cp_clipclean(void *ud)
{
    SDL_CloseIO(ud);
}

/* Copy: the picture as a PNG image, 1:1, black on white */
static void cp_copy(void)
{
    SDL_Surface *sf = SDL_CreateSurface(cp.v.w, cp.v.h, SDL_PIXELFORMAT_RGBA32);
    SDL_IOStream *io = SDL_IOFromDynamicMem();
    int ok = sf && io;
    for (int y = 0; ok && y < cp.v.h; y++) {
        Uint32 *row = (Uint32 *)((Uint8 *)sf->pixels + (long)y * sf->pitch);
        for (int x = 0; x < cp.v.w; x++)
            row[x] = cp.v.pix[(long)y * cp.v.w + x] ? SDL_MapSurfaceRGB(sf, 0, 0, 0)
                                                    : SDL_MapSurfaceRGB(sf, 255, 255, 255);
    }
    static const char *mimes[] = { "image/png" };
    ok = ok && SDL_SavePNG_IO(sf, io, false) &&
         SDL_SetClipboardData(cp_clipdata, cp_clipclean, io, mimes, 1);
    if (!ok && io)
        SDL_CloseIO(io);
    SDL_DestroySurface(sf);
    SDL_LockMutex(W.mu);
    if (ok)
        snprintf(W.status, sizeof W.status, "copied as an image (%d x %d)", cp.v.w, cp.v.h);
    else
        snprintf(W.status, sizeof W.status, "copy: %s", SDL_GetError());
    W.status_err = !ok;
    SDL_UnlockMutex(W.mu);
}

static void capture_window(int w, int h)
{
    SDL_LockMutex(W.mu);
    cp_sync();
    int listen = W.cap_listen, busy = W.busy, conn = W.connected;
    char st[300];
    snprintf(st, sizeof st, "%s", W.status);
    SDL_UnlockMutex(W.mu);
    if (cp.test_file[0] && cp.have && (!cp.test_print || cp.bands == 8)) {
        cp_save(cp.test_file);
        cp.test_file[0] = 0;
        if (listen)
            w_cancel();
    }
    if (nk_begin(ctx, "Capture", nk_rect(0, 0, (float)w, (float)h), NK_WINDOW_NO_SCROLLBAR)) {
        struct nk_rect cr = nk_window_get_content_region(ctx);
        nk_layout_row_dynamic(ctx, 26, 4);
        if (listen) {
            if (btnt("Stop", 1, "stop waiting for prints"))
                w_cancel();
        } else if (btnt("Wait for print", !busy && devedit[0], conn ? "quits NIBLINK's server, then waits: ON+1 on the HP "
                        "prints its screen (flag -34 set: over the wire)" : "waits: ON+1 on the HP prints its screen "
                        "(flag -34 set: over the wire)"))
            req(OP_PRINT);
        if (btnt("Read PICT", conn && !busy, "the graphics picture (PICT), whole"))
            req(OP_PICT);
        if (btnt("Copy", cp.have, "the picture to the clipboard as an image, 1:1"))
            cp_copy();
        if (btnt("Save as grob", cp.have, "an HP binary file (GROB) in the PC pane's folder"))
            cp_save(NULL);
        nk_layout_row_dynamic(ctx, 18, 1);
        char t[340];
        if (listen || !cp.have)
            snprintf(t, sizeof t, "%s", listen ? st : "Wait for print: ON+1 on the HP sends its screen. Read PICT: "
                     "the graphics picture.");
        else
            snprintf(t, sizeof t, "%s, %d x %d%s", cp.src, cp.v.w, cp.v.h,
                     cp.bands < 8 ? " (incomplete)" : "");
        nk_label_colored(ctx, t, NK_TEXT_LEFT, pal[C_DIM]);
        float rest = cr.h - 26 - 18 - 3 * ctx->style.window.spacing.y;
        struct nk_rect b;
        nk_layout_row_dynamic(ctx, rest > 40 ? rest : 40, 1);
        if (nk_widget(&b, ctx) && cp.have)
            grob_draw(&cp.v, nk_rect(b.x + 6, b.y + 6, b.w - 12, b.h - 12));
    }
    nk_end(ctx);
}

static void preview_window(int w, int h)
{
    SDL_LockMutex(W.mu);
    pv_sync();
    int ok = W.connected && !W.busy;
    SDL_UnlockMutex(W.mu);
    if (nk_begin(ctx, "Preview", nk_rect(0, 0, (float)w, (float)h), NK_WINDOW_NO_SCROLLBAR)) {
        char t[300], sz[64];
        struct nk_rect cr = nk_window_get_content_region(ctx);
        snprintf(t, sizeof t, "%s", pv.name);
        nk_layout_row_begin(ctx, NK_DYNAMIC, 22, 3);
        nk_layout_row_push(ctx, 0.62f);
        nk_label(ctx, t, NK_TEXT_LEFT);
        nk_layout_row_push(ctx, 0.17f);
        if (btn(pv.hex ? "View" : "Hex", pv.nibs != NULL))
            pv.hex = !pv.hex;
        nk_layout_row_push(ctx, 0.19f);
        if (btn("Load all", ok && pv.nibs && pv.n < pv.size)) {
            SDL_LockMutex(W.mu);
            pv_request(1);
            SDL_UnlockMutex(W.mu);
        }
        nk_layout_row_end(ctx);
        nk_layout_row_dynamic(ctx, 18, 1);
        if (pv.err[0])
            nk_label_colored(ctx, pv.err, NK_TEXT_LEFT, pal[C_ERRTEXT]);
        else if (!pv.nibs)
            nk_label(ctx, pv.src >= 0 ? "reading ..." : "", NK_TEXT_LEFT);
        else {
            const char *ty = pv.have ? pv.v.title : "";
            fmtsize(pv.size, sz, sizeof sz);
            if (pv.n < pv.size)
                snprintf(t, sizeof t, "%s%s%s (%ld nibbles): the first %ld shown, Load all reads the rest",
                         ty, *ty ? ", " : "", sz, pv.size, pv.n);
            else
                snprintf(t, sizeof t, "%s%s%s (%ld nibbles)", ty, *ty ? ", " : "", sz, pv.size);
            nk_label_colored(ctx, t, NK_TEXT_LEFT, pal[C_DIM]);
        }
        float rest = cr.h - 2 * (22 + ctx->style.window.spacing.y) - 2 * ctx->style.window.spacing.y;
        int grob = pv.have && !pv.hex && pv.v.kind == OV_GROB && pv.v.w > 0 && pv.v.h > 0 && pv.v.pix;
        if (grob) {
            float cap = pv.nlines ? 17.0f * (float)(pv.nlines < 4 ? pv.nlines : 4) + 30 : 0;
            struct nk_rect b;
            nk_layout_row_dynamic(ctx, rest - cap > 40 ? rest - cap : 40, 1);
            if (nk_widget(&b, ctx))
                pv_grob(nk_rect(b.x + 6, b.y + 6, b.w - 12, b.h - 12));
            rest = cap;
        }
        if (rest > 20 && pv.nlines) {
            struct nk_list_view lv;
            nk_layout_row_dynamic(ctx, rest, 1);
            nk_style_push_font(ctx, &mfont);
            if (nk_list_view_begin(ctx, &lv, "pvlines", NK_WINDOW_BORDER, 17, pv.nlines)) {
                nk_layout_row_dynamic(ctx, 17, 1);
                for (int i = lv.begin; i < lv.end && i < pv.nlines; i++)
                    nk_label(ctx, pv.lines[i], NK_TEXT_LEFT);
                nk_list_view_end(&lv);
            }
            nk_style_pop_font(ctx);
        }
    }
    nk_end(ctx);
}

/* Space: open/close; on open the selected row is read again */
static void pv_toggle(void)
{
    pv.open = !pv.open;
    if (pv.open) {
        pv_clear();
        pv.src = -2;
        pv.name[0] = 0;
    }
}

/* test ops: open the preview on a level / a variable once the listing has it (in frame) */
static long pv_test_level;
static char pv_test_var[200];
static int pv_test_port = -1, pv_test_lib = -1;
static char pv_test_pname[200];

static void pv_test(void)
{
    SDL_LockMutex(W.mu);
    if (W.busy) {                       /* a listing on its way would reset the selection */
        SDL_UnlockMutex(W.mu);
        return;
    }
    if (pv_test_level && W.depth >= pv_test_level) {
        stksel = (int)pv_test_level - 1;
        pvfocus = DR_STACK;
        pv_test_level = 0;
        pv_open();
    }
    for (int i = 0; pv_test_port >= 0 && W.port == pv_test_port && W.ports_valid && i < W.ports.no; i++)
        if (pv_test_lib >= 0 ? W.ports.o[i].libnum == pv_test_lib
                             : W.ports.o[i].libnum < 0 && !strcmp(W.ports.o[i].name, pv_test_pname)) {
            portsel = i;
            pvfocus = DR_PORT;
            pv_test_port = -1;
            pv_open();
            break;
        }
    for (int i = 0; pv_test_var[0] && W.dir_valid && i < W.dir.n; i++)
        if (!strcmp(W.dir.e[i].name, pv_test_var)) {
            dirsel = i;
            pvfocus = DR_DIR;
            pv_test_var[0] = 0;
            pv_open();
        }
    SDL_UnlockMutex(W.mu);
}

static void pv_open(void)
{
    if (!pv.open)
        pv_toggle();
}

/* the arrow keys while the preview is open: the selection moves, the preview follows */
static void pv_move(int up)
{
    SDL_LockMutex(W.mu);
    if (pvfocus == DR_PC) {             /* the next shown file or folder */
        int k = pcsel;
        do
            k += up ? -1 : 1;
        while (k >= 0 && k < npc && !pc_shown(k));
        if (k >= 0 && k < npc && strcmp(pcl[k].name, "..")) {
            memset(pcmark, 0, (size_t)npc);
            pcmark[k] = 1;
            pcsel = k;
        }
    } else if (pvfocus == DR_STACK) {
        long n = W.depth < WSTK_MAX ? W.depth : WSTK_MAX;
        int k = stksel < 0 ? 0 : stksel + (up ? 1 : -1);  /* level 1 is at the bottom */
        if (n > 0 && k >= 0 && k < n) {
            memset(stkmark, 0, sizeof stkmark);
            stkmark[k] = 1;
            stksel = k;
        }
    } else if (pvfocus == DR_DIR && W.dir_valid) {
        int n = W.dir.n < DIRMAX ? W.dir.n : DIRMAX, k = dirsel < 0 ? 0 : dirsel + (up ? -1 : 1);
        if (k >= 0 && k < n) {
            memset(dirmark, 0, sizeof dirmark);
            dirmark[k] = 1;
            dirsel = k;
            dir_scroll_to = k;
        }
    } else if (pvfocus == DR_PORT && W.ports_valid) {
        const hpport_t *p = hpport_find(&W.ports, W.port);
        int k = portsel < 0 && p ? p->first : portsel + (up ? -1 : 1);
        if (p && k >= p->first && k < p->first + p->n) {
            portsel = k;
            dir_scroll_to = k - p->first;
        }
    }
    SDL_UnlockMutex(W.mu);
}

/* ---- debugger (remote, the engine nldbg on the HP): laid out like Emu48's ---- */
static struct {
    int open;
    int eid;                    /* value being edited: DE_REG(A)+i, DE_RSTK+level, DE_MEM+byte; -1 none */
    int efocus;                 /* eid is new: its field takes the focus when drawn (2: from the next frame) */
    int efield;                 /* eid's field had the focus in the last frame */
    char ebuf[24];
    int seen;                   /* W.dbg.seq shown */
    int typing;                 /* a view's target field has the focus: letters are text */
    unsigned long *bp;          /* breakpoints (Run checks them after every step), no limit */
    int nbp, bpcap;
    unsigned long hka[NL_DBG_HOOKN];  /* the session's hooks (W.dbg.hk, copied each frame): Go stops there */
    unsigned char hkc[NL_DBG_HOOKN];  /* compiled (GOSBVL =nlHOOK in the program) */
    long hkh[NL_DBG_HOOKN];
    int nhk;
    unsigned long *ro;          /* in covered-port commands: (lib << 12 | cmd, offset) pairs, set in a
                                   copy ROMPTR@ made (W.dbg.cp): they hold for every copy */
    int nro, rocap;
    long *bpstop, *bphit;       /* per bp: stop at hit n (0, 1: every hit), hits so far (Runs count them) */
    long *rostop, *rohit;       /* the same per ro */
    char bpbuf[40];             /* Break at: hex address or entry name */
    int bptyping;
    nl_regs_t cur, old;         /* the registers shown and those of the view before: changes in color */
    struct {                    /* the views list: the request, the target field's text, the nibbles of this view and of the view before */
        wview_t q;
        char tgt[24], cmt[24];  /* typed text; the text q came from */
        int bad;                /* tgt is not a target */
        uint8_t cur[WDBG_VM], old[WDBG_VM];
        unsigned long cura, olda;
        long curn, oldn;
    } vw[WDBG_NV];
    int nv, vlive;              /* views; a session's list is loaded (the worker's defaults) */
    int vmode;                  /* the list shown is ML's (0) or RPL's (1); -1: none yet */
    char vs[3][200];            /* this session's lists: ML, RPL, address views (as dbgviews; test runs: not saved) */
    int views;
    struct { unsigned long a; char hx[16], mn[64]; } lines[64];   /* code lines shown (for the PCs before) */
    int nlines;
    int xtest;                  /* test op dbgx: the window closes as by its x, when idle and live */
} dw = { .eid = -1, .seen = -1, .vmode = -1 };
enum { DE_REG = 0, DE_REGA = 20, DE_RSTK = 100, DE_MEM = 200 };   /* DE_REGA: [A] of A-D, R0-R4; DE_MEM: + 128 a view + byte */

/* the views changed: the worker gets them (W.dbg.vq) and reads again; the mode's list is kept */
static int dbg_vshared(int i)          /* view i shows a fixed address: in both modes' lists */
{
    return dw.vw[i].q.kind == WV_ADDR && !dw.vw[i].q.ptr;
}

static void dbg_vsend(void)
{
    wreq_t r;
    SDL_LockMutex(W.mu);
    for (int i = 0; i < dw.nv; i++)
        W.dbg.vq[i] = dw.vw[i].q;
    W.dbg.nvq = dw.nv;
    int live = W.dbg.live;
    SDL_UnlockMutex(W.mu);
    char nv[2][sizeof dw.vs[0]];        /* the mode's views, the address views: what the next session starts
                                           with (not saved in test runs) */
    int n[2] = { 0, 0 }, md = dw.vmode > 0, ch = 0;
    nv[0][0] = nv[1][0] = 0;
    for (int i = 0; i < dw.nv; i++) {
        int k = dbg_vshared(i);
        if (n[k] < (int)sizeof nv[k] - 40)
            n[k] += snprintf(nv[k] + n[k], sizeof nv[k] - (size_t)n[k], "%s%s:%c:%d", n[k] ? "," : "",
                             dw.vw[i].cmt, dw.vw[i].q.rpl ? 'r' : 'h', dw.vw[i].q.lines);
    }
    for (int k = 0; k < 2; k++) {
        int j = k ? 2 : md;
        memcpy(dw.vs[j], nv[k], sizeof nv[k]);
        if (!test_run && strcmp(nv[k], dbgviews[j]))
            memcpy(dbgviews[j], nv[k], sizeof nv[k]), ch = 1;
    }
    if (ch)
        prefs_save();
    if (!live)
        return;
    memset(&r, 0, sizeof r);
    r.op = OP_DBG;
    r.sub = DBG_MEM;
    submit(&r);
}

static int dbg_vparse(const char *t, wview_t *q);

/* views from a list TARGET:h|r:LINES,... appended (8 at most) */
static void dbg_vparse_list(const char *s)
{
    char l[sizeof dw.vs[0]], *sv = NULL;
    snprintf(l, sizeof l, "%s", s);
    for (char *it = strtok_r(l, ",", &sv); it && dw.nv < WDBG_NV; it = strtok_r(NULL, ",", &sv)) {
        char *f = strchr(it, ':'), *ln = f ? strchr(f + 1, ':') : NULL;
        wview_t q;
        if (!f || !ln)
            continue;
        *f = 0;
        memset(&q, 0, sizeof q);
        if (dbg_vparse(it, &q))
            continue;                   /* (e.g. an entry name no longer known) */
        q.rpl = f[1] == 'r';
        q.lines = atoi(ln + 1);
        if (q.lines < 1 || q.lines > 32)
            q.lines = 4;
        memset(&dw.vw[dw.nv], 0, sizeof dw.vw[dw.nv]);
        dw.vw[dw.nv].q = q;
        snprintf(dw.vw[dw.nv].tgt, sizeof dw.vw[dw.nv].tgt, "%s", it);
        memcpy(dw.vw[dw.nv].cmt, dw.vw[dw.nv].tgt, sizeof dw.vw[dw.nv].cmt);
        dw.nv++;
    }
}

/* the list of the session's mode: its own views (ML: D0 D1 PC, RPL: the stack, @pointers; each mode
   those it had last) and the address views, shared by both modes (they stay as they are when the mode
   changes); test runs: the built-in ones; the worker reads them at once */
static void dbg_vload(void)
{
    SDL_LockMutex(W.mu);
    int live = W.dbg.live, md = W.dbg.rmode != 0, start = live && !dw.vlive;
    dw.vlive = live;
    SDL_UnlockMutex(W.mu);
    if (!live) {
        dw.vmode = -1;
        return;
    }
    if (dw.vmode == md && !start)
        return;
    dw.eid = -1;
    if (start || dw.vmode < 0) {
        for (int k = 0; k < 3; k++)
            snprintf(dw.vs[k], sizeof dw.vs[k], "%s", test_run ? dbgviews_def[k] : dbgviews[k]);
        dw.vmode = md;
        dw.nv = 0;
        dbg_vparse_list(dw.vs[md]);
        dbg_vparse_list(dw.vs[2]);
    } else {                            /* the mode changed: its own views, the address views kept */
        static __typeof__(dw.vw) kept;
        int nk = 0;
        for (int i = 0; i < dw.nv; i++)
            if (dbg_vshared(i))
                kept[nk++] = dw.vw[i];
        dw.vmode = md;
        dw.nv = 0;
        dbg_vparse_list(dw.vs[md]);
        for (int i = 0; i < nk && dw.nv < WDBG_NV; i++)
            dw.vw[dw.nv++] = kept[i];
    }
    dbg_vsend();
}

/* a target: D0, D1, PC, an address, an entry name (as Break), @NAME or @address = the 5 nibbles
   there are the address; 0 = ok */
static int dbg_vparse(const char *t, wview_t *q)
{
    char x[24];
    int n = 0;
    while (*t == ' ')
        t++;
    for (; *t && n < 23; t++)
        x[n++] = *t;
    while (n && x[n - 1] == ' ')
        n--;
    x[n] = 0;
    if (!n)
        return -1;
    q->ptr = 0, q->a = 0;
    if (!strcasecmp(x, "D0"))
        q->kind = WV_D0;
    else if (!strcasecmp(x, "D1"))
        q->kind = WV_D1;
    else if (!strcasecmp(x, "PC"))
        q->kind = WV_PC;
    else {
        int p = x[0] == '@';
        long a = bp_parse(x + p);
        if (a < 0 || (a & WDBG_ROMP))
            return -1;
        q->kind = WV_ADDR, q->ptr = p, q->a = (unsigned long)a & 0xFFFFF;
    }
    return 0;
}

/* the text of view i's target is entered (Enter, a menu item, an op) */
static void dbg_vapply(int i, const char *text)
{
    wview_t q = dw.vw[i].q;
    snprintf(dw.vw[i].tgt, sizeof dw.vw[i].tgt, "%s", text);
    if (dbg_vparse(dw.vw[i].tgt, &q)) {
        dw.vw[i].bad = 1;
        return;
    }
    dw.vw[i].q = q;
    dw.vw[i].bad = 0;
    if (q.kind != WV_ADDR)
        snprintf(dw.vw[i].tgt, sizeof dw.vw[i].tgt, "%s", q.kind == WV_D0 ? "D0" : q.kind == WV_D1 ? "D1" : "PC");
    else if (!q.ptr && strspn(dw.vw[i].tgt, "0123456789abcdefABCDEF") == strlen(dw.vw[i].tgt))
        snprintf(dw.vw[i].tgt, sizeof dw.vw[i].tgt, "%05lX", q.a);
    memcpy(dw.vw[i].cmt, dw.vw[i].tgt, sizeof dw.vw[i].cmt);
    dw.vw[i].curn = dw.vw[i].oldn = 0;      /* (nothing of the old target to compare with) */
    dbg_vsend();
}

/* a new view (at the end), 8 at most: its index, -1 = full */
static int dbg_vadd(const char *target, int rpl, int lines)
{
    if (dw.nv >= WDBG_NV)
        return -1;
    int i = dw.nv++;
    memset(&dw.vw[i], 0, sizeof dw.vw[i]);
    dw.vw[i].q = (wview_t){ WV_ADDR, 0, rpl, lines, 0 };
    dbg_vapply(i, target);
    if (dw.vw[i].bad)
        dbg_vapply(i, "PC");
    return i;
}

static void dbg_vdel(int i)
{
    memmove(&dw.vw[i], &dw.vw[i + 1], (size_t)(dw.nv - i - 1) * sizeof dw.vw[0]);
    dw.nv--;
    dw.eid = -1;
    dbg_vsend();
}

/* an address to look at (a double click on an RPL stream line, a stack level, an RSTK level; a test):
   a new view of it, Hex or RPL (8 views: the last one gives way) */
static void dbg_goto(unsigned long a, int rpl)
{
    char t[16];
    dbg_vload();
    snprintf(t, sizeof t, "%05lX", a & 0xFFFFF);
    if (dbg_vadd(t, rpl, memlines) >= 0)
        return;
    int i = dw.nv - 1;
    dw.vw[i].q.rpl = rpl;
    dbg_vapply(i, t);
}

/* a double click in r (the second click's press) */
static int dbl_in(struct nk_rect r)
{
    const struct nk_mouse_button *d = &ctx->input.mouse.buttons[NK_BUTTON_DOUBLE];
    return d->down && d->clicked && NK_INBOX(d->clicked_pos.x, d->clicked_pos.y, r.x, r.y, r.w, r.h);
}

static int wv_eq(const wview_t *a, const wview_t *b)
{
    return a->kind == b->kind && a->ptr == b->ptr && a->rpl == b->rpl && a->lines == b->lines &&
           (a->kind != WV_ADDR || a->a == b->a);
}

/* the worker's result for view vi, NULL while it is not for the view as it is now */
static const wvres_t *dbg_vres(const wdbg_t *v, int vi)
{
    if (!v->live || !v->ok || vi >= dw.nv || vi >= v->nvw)
        return NULL;
    return wv_eq(&dw.vw[vi].q, &v->vw[vi].q) ? &v->vw[vi] : NULL;
}

static int bp_is(unsigned long a);

/* a lies in a covered command's copy (W.dbg.cp): its command and offset */
static int cp_find(unsigned long a, unsigned long *rc, unsigned long *off)
{
    int f = 0;
    SDL_LockMutex(W.mu);
    for (int j = 0; j < W.dbg.ncp && !f; j++)
        if (a >= W.dbg.cp[j].a && a < W.dbg.cp[j].a + W.dbg.cp[j].n)
            *rc = W.dbg.cp[j].rc, *off = a - W.dbg.cp[j].a, f = 1;
    SDL_UnlockMutex(W.mu);
    return f;
}

static int ro_at(unsigned long rc, unsigned long off)     /* index in dw.ro, -1 */
{
    for (int i = 0; i < dw.nro; i++)
        if (dw.ro[2 * i] == rc && dw.ro[2 * i + 1] == off)
            return i;
    return -1;
}

/* toggle a breakpoint; 0 = out of memory */
/* a breakpoint in a covered command (its copy rc, offset off): ro with its stop and hit counts */
static int ro_add(unsigned long rc, unsigned long off)
{
    if (dw.nro == dw.rocap) {
        int c = dw.rocap ? 2 * dw.rocap : 8;
        unsigned long *p = realloc(dw.ro, (size_t)c * 2 * sizeof *p);
        if (p)
            dw.ro = p;
        long *s = realloc(dw.rostop, (size_t)c * sizeof *s), *h = s ? realloc(dw.rohit, (size_t)c * sizeof *h) : NULL;
        if (s)
            dw.rostop = s;
        if (h)
            dw.rohit = h;
        if (!p || !s || !h)
            return 0;
        dw.rocap = c;
    }
    dw.rostop[dw.nro] = dw.rohit[dw.nro] = 0;
    dw.ro[2 * dw.nro] = rc, dw.ro[2 * dw.nro++ + 1] = off;
    return 1;
}

static int bp_toggle(unsigned long a)
{
    unsigned long rc, off;
    if (!(a & WDBG_ROMP) && cp_find(a, &rc, &off)) {     /* in a covered command: by its offset */
        int i = ro_at(rc, off);
        if (i >= 0) {
            dw.nro--;
            dw.ro[2 * i] = dw.ro[2 * dw.nro], dw.ro[2 * i + 1] = dw.ro[2 * dw.nro + 1];
            dw.rostop[i] = dw.rostop[dw.nro], dw.rohit[i] = dw.rohit[dw.nro];
            return 1;
        }
        return ro_add(rc, off);
    }
    for (int i = 0; i < dw.nbp; i++)
        if (dw.bp[i] == a) {
            dw.bp[i] = dw.bp[--dw.nbp];
            dw.bpstop[i] = dw.bpstop[dw.nbp], dw.bphit[i] = dw.bphit[dw.nbp];
            return 1;
        }
    if (dw.nbp == dw.bpcap) {
        int c = dw.bpcap ? 2 * dw.bpcap : 16;
        unsigned long *p = realloc(dw.bp, (size_t)c * sizeof *p);
        if (p)
            dw.bp = p;
        long *s = realloc(dw.bpstop, (size_t)c * sizeof *s), *h = s ? realloc(dw.bphit, (size_t)c * sizeof *h) : NULL;
        if (s)
            dw.bpstop = s;
        if (h)
            dw.bphit = h;
        if (!p || !s || !h)
            return 0;
        dw.bpcap = c;
    }
    dw.bpstop[dw.nbp] = dw.bphit[dw.nbp] = 0;
    dw.bp[dw.nbp++] = a & WDBG_ROMP ? a : a & 0xFFFFF;
    return 1;
}

/* breakpoint a's stop-at-hit (stop) or hit count; NULL: no breakpoint there */
static long *bp_cnt(unsigned long a, int stop)
{
    unsigned long rc, off;
    for (int i = 0; i < dw.nbp; i++)
        if (dw.bp[i] == a)
            return stop ? &dw.bpstop[i] : &dw.bphit[i];
    int i = !(a & WDBG_ROMP) && cp_find(a, &rc, &off) ? ro_at(rc, off) : -1;
    return i < 0 ? NULL : stop ? &dw.rostop[i] : &dw.rohit[i];
}

static long bp_skip(long stop, long hit)    /* hits a Run lets pass before one stops it */
{
    return stop > 1 && stop - 1 > hit ? stop - 1 - hit : 0;
}

/* the request's own copy of the breakpoints, plus a (Run to; 0: none) */
static void bp_req(wreq_t *r, unsigned long a)
{
    r->nbp = 0;
    if (!(r->bp = malloc(((size_t)dw.nbp + 1) * sizeof *r->bp)))
        return;
    if (dw.nbp)
        memcpy(r->bp, dw.bp, (size_t)dw.nbp * sizeof *r->bp);
    r->nbp = dw.nbp;
    unsigned long rc, off;
    int ext = a && !bp_is(a) && !(a & WDBG_ROMP) && cp_find(a, &rc, &off);   /* Run to in a copy */
    r->nro = 0;
    if ((dw.nro || ext) && (r->ro = malloc(((size_t)dw.nro + 1) * 2 * sizeof *r->ro))) {
        if (dw.nro)
            memcpy(r->ro, dw.ro, (size_t)dw.nro * 2 * sizeof *r->ro);
        r->nro = dw.nro;
        if (ext)
            r->ro[2 * r->nro] = rc, r->ro[2 * r->nro++ + 1] = off;
    }
    if (a && !bp_is(a) && !ext)
        r->bp[r->nbp++] = a & WDBG_ROMP ? a : a & 0xFFFFF;
    if ((dw.nbp || dw.nro) && (r->skip = malloc(((size_t)dw.nbp + (size_t)dw.nro) * sizeof *r->skip))) {
        for (int i = 0; i < dw.nbp; i++)
            r->skip[i] = bp_skip(dw.bpstop[i], dw.bphit[i]);
        for (int i = 0; i < dw.nro; i++)
            r->skip[dw.nbp + i] = bp_skip(dw.rostop[i], dw.rohit[i]);
        r->nsb = dw.nbp, r->nsr = dw.nro;
    }
}

static int hook_is(unsigned long a)    /* 1 set by the PC, 2 compiled, 0 none */
{
    for (int i = 0; i < dw.nhk; i++)
        if (dw.hka[i] == a)
            return dw.hkc[i] ? 2 : 1;
    return 0;
}

static void dbg_hook(unsigned long a, int on)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_DBG;
    r.sub = DBG_HOOK;
    r.addr = a & 0xFFFFF;
    r.level = on;
    submit(&r);
}

static int bp_is(unsigned long a)
{
    unsigned long rc, off;
    for (int i = 0; i < dw.nbp; i++)
        if (dw.bp[i] == a)
            return 1;
    return dw.nro && !(a & WDBG_ROMP) && cp_find(a, &rc, &off) && ro_at(rc, off) >= 0;
}

static void dbg_lreq(int sub, long level)      /* a debugger request with wreq.level */
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_DBG;
    r.sub = sub;
    r.level = level;
    submit(&r);
}
static void dbg_mode(int rpl)
{
    dbg_lreq(DBG_MODE, rpl);
}

static void dbg_req(int sub)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_DBG;
    r.sub = sub;
    bp_req(&r, 0);
    submit(&r);
    SDL_LockMutex(W.mu);
    int nhk = W.dbg.nhk;
    SDL_UnlockMutex(W.mu);
    if (sub == DBG_ABORT || sub == DBG_RELEASE || (sub == DBG_GO && !nhk))  /* gone, or runs on: nothing left
                                                       to show (Go with hooks stops at one, or the end) */
        dw.open = 0;
}

/* Go at full speed with a hook at a for this Go only (the code line's menu) */
static void dbg_gohere(unsigned long a)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_DBG;
    r.sub = DBG_GO;
    r.addr = a & 0xFFFFF;               /* (a hook for this Go: refused where none can go) */
    submit(&r);
}

/* Run with one more breakpoint at a, for this Run only (a code line's right-click menu) */
static void dbg_runto(unsigned long a)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_DBG;
    r.sub = DBG_RUN;
    bp_req(&r, a);
    submit(&r);
}

/* the Break field's text as a breakpoint (run 0) or a Run to it (run 1); a name that is no entry:
   looked up among the attached libraries' commands on the HP (DBG_FIND, a session only) */
static int dbg_findwait;                /* Break: DBG_FIND sent, W.dbg.foundseq not yet past this */
static void dbg_target(const char *text, int run)
{
    const char *pl = strchr(text, '+');
    if (pl) {                           /* ROMPTR lib cmd +offset: in a covered command, every copy */
        char h[40];
        char *e;
        snprintf(h, sizeof h, "%.*s", (int)(pl - text), text);
        long c = bp_parse(h);
        unsigned long off = strtoul(pl + 1, &e, 16);
        while (*e == ' ')
            e++;
        if (c < 0 || !((unsigned long)c & WDBG_ROMP) || *e || e == pl + 1) {
            SDL_LockMutex(W.mu);
            snprintf(W.status, sizeof W.status, "%s: ROMPTR lib cmd +offset (hex)", text);
            W.status_err = 1;
            SDL_UnlockMutex(W.mu);
            return;
        }
        unsigned long rc = (unsigned long)c & 0xFFFFFF;
        if (run) {
            wreq_t r;
            memset(&r, 0, sizeof r);
            r.op = OP_DBG;
            r.sub = DBG_RUN;
            bp_req(&r, 0);
            unsigned long *p = realloc(r.ro, ((size_t)r.nro + 1) * 2 * sizeof *p);
            if (p) {
                r.ro = p;
                p[2 * r.nro] = rc, p[2 * r.nro++ + 1] = off;
            }
            submit(&r);
        } else if (ro_at(rc, off) < 0)
            ro_add(rc, off);
        dw.bpbuf[0] = 0;
        return;
    }
    long a = bp_parse(text);
    const char *bad = NULL;
    SDL_LockMutex(W.mu);
    int fs = W.dbg.foundseq;
    SDL_UnlockMutex(W.mu);
    if (a >= 0 && run)
        dbg_runto((unsigned long)a);
    else if (a >= 0 && !bp_is((unsigned long)a) && !bp_toggle((unsigned long)a))
        bad = "out of memory";
    else if (a < 0) {                   /* (the worker refuses it without a session) */
        wreq_t r;
        memset(&r, 0, sizeof r);
        r.op = OP_DBG;
        r.sub = DBG_FIND;
        r.level = run;
        snprintf(r.label, sizeof r.label, "%s", text);
        bp_req(&r, 0);
        submit(&r);
        if (!run)
            dbg_findwait = fs + 1;
    }
    SDL_LockMutex(W.mu);
    if (bad)
        snprintf(W.status, sizeof W.status, "%s: %s", text, bad);
    W.status_err = bad != NULL;
    SDL_UnlockMutex(W.mu);
    if (!bad)
        dw.bpbuf[0] = 0;
}

/* a code line's right-click menu: Run to here, the breakpoint on/off */
static void dbg_linemenu(unsigned long a, struct nk_rect lb)
{
    long *stop = bp_cnt(a, 1), *hit = bp_cnt(a, 0);
    if (!ctx_menu(nk_vec2(220, stop ? 178 : 116), lb))
        return;
    nk_layout_row_dynamic(ctx, 22, 1);
    if (mitem("Run to here", 1))
        dbg_runto(a);
    if (mitem(stop ? "Remove the breakpoint" : "Set a breakpoint", 1))
        bp_toggle(a);
    if (stop) {                         /* Run passes the hits before the n-th, then stops at each */
        int n = *stop > 1 ? (int)*stop : 1;
        struct nk_rect pb = nk_widget_bounds(ctx);
        nk_property_int(ctx, "#Stop at hit", 1, &n, 999999, 1, 1);
        tip(pb, "Run counts this breakpoint's hits and stops from hit n on (1: every hit)");
        *stop = n;
        char t[40];
        snprintf(t, sizeof t, "Reset the hits (%ld)", *hit);
        if (mitem(t, *hit > 0))
            *hit = 0;
    }
    struct nk_rect gb = nk_widget_bounds(ctx);
    if (mitem("Go to here", 1))
        dbg_gohere(a);
    tip(gb, "at full speed (a hook here for this Go; the other hooks stop it too); only ON on the HP stops it");
    int hk = hook_is(a);
    struct nk_rect hb = nk_widget_bounds(ctx);
    if (mitem(hk == 2 ? "Hook (compiled in)" : hk ? "Remove the hook" : "Set a hook", hk != 2))
        dbg_hook(a, !hk);
    tip(hb, "a hook: Go stops here at full speed (the PC writes it into the code for each Go); "
        "breakpoints stop only Run");
    nk_contextual_end(ctx);
}

/* start on stack level 1 (id NULL) or on a variable of the current directory, in place */
/* the object on level 1 (id NULL, lib < 0), a variable (id), or library command lib/cmd (in port) */
static void dbg_start(const unsigned char *id, int idlen, int lib, int cmd, int port)
{
    wreq_t r;
    for (int i = 0; i < dw.nbp; i++)    /* a new session counts hits anew (stop at hit n stays) */
        dw.bphit[i] = 0;
    for (int i = 0; i < dw.nro; i++)
        dw.rohit[i] = 0;
    memset(&r, 0, sizeof r);
    r.op = OP_DBG;
    r.sub = DBG_START;
    r.libnum = lib;
    r.level = cmd;
    r.to = port;
    if (id && idlen > 0 && idlen < (int)sizeof r.id) {
        memcpy(r.id, id, (size_t)idlen);
        r.idlen = idlen;
    }
    submit(&r);
    dw.open = 1;
    dw.eid = -1;
}

static void dbg_start_rom(unsigned long a)     /* a ROM object (its address): ' <a> */
{
    wreq_t r;
    for (int i = 0; i < dw.nbp; i++)
        dw.bphit[i] = 0;
    for (int i = 0; i < dw.nro; i++)
        dw.rohit[i] = 0;
    memset(&r, 0, sizeof r);
    r.op = OP_DBG;
    r.sub = DBG_START;
    r.libnum = -1;
    r.addr = a;
    submit(&r);
    dw.open = 1;
    dw.eid = -1;
}

/* ---- a library's commands (port pane: Debug a command ...): pick one, it runs in the debugger ---- */
static struct {
    int open, seen, port, lib, sel, n;
    char title[100], err[200];
    char (*name)[48];
    Uint64 click;                       /* time of the last click (double click = Debug) */
} lc = { .seen = -1, .lib = -1 };

static void lc_open(int port, int lib)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_LIBCMDS;
    r.level = port;
    r.libnum = lib;
    free(lc.name);
    lc.name = NULL;
    lc.n = 0;
    lc.err[0] = 0;
    lc.port = port, lc.lib = lib, lc.sel = -1, lc.open = 1;
    snprintf(lc.title, sizeof lc.title, "reading ...");
    submit(&r);
}

static void lc_window(int w, int h)
{
    SDL_LockMutex(W.mu);
    int ok = W.connected && !W.busy && !W.dbg.live;
    if (W.lc.seq != lc.seen && W.lc.libnum == lc.lib && W.lc.port == lc.port) {
        lc.seen = W.lc.seq;
        free(lc.name);
        lc.name = NULL;
        lc.n = 0;
        if (W.lc.name && W.lc.n > 0 && (lc.name = malloc((size_t)W.lc.n * sizeof *lc.name))) {
            memcpy(lc.name, W.lc.name, (size_t)W.lc.n * sizeof *lc.name);
            lc.n = W.lc.n;
        }
        snprintf(lc.title, sizeof lc.title, "%s", W.lc.title);
        snprintf(lc.err, sizeof lc.err, "%s", W.lc.err);
        if (pv_log)
            fprintf(stderr, "libcmds: %03X %d \"%s\" %s%s%s\n", lc.lib, lc.n, lc.title, lc.err,
                    lc.n ? " first=" : "", lc.n ? lc.name[0] : "");
    }
    SDL_UnlockMutex(W.mu);
    char t[200];
    if (nk_begin(ctx, "lcwin", nk_rect(0, 0, (float)w, (float)h), NK_WINDOW_NO_SCROLLBAR)) {
        struct nk_rect cr = nk_window_get_content_region(ctx);
        int go = 0;
        nk_layout_row_begin(ctx, NK_DYNAMIC, 24, 2);
        nk_layout_row_push(ctx, 0.7f);
        if (lc.err[0])
            nk_label_colored(ctx, lc.err, NK_TEXT_LEFT, pal[C_ERRTEXT]);
        else {
            snprintf(t, sizeof t, "%s%s%d commands", lc.title, lc.title[0] ? "  " : "", lc.n);
            nk_label(ctx, t, NK_TEXT_LEFT);
        }
        nk_layout_row_push(ctx, 0.28f);
        if (btn("Debug", ok && lc.sel >= 0 && lc.sel < lc.n))
            go = 1;
        nk_layout_row_end(ctx);
        float rest = cr.h - 24 - 2 * ctx->style.window.spacing.y;
        if (rest > 20 && lc.n) {
            struct nk_list_view lv;
            nk_layout_row_dynamic(ctx, rest, 1);
            nk_style_push_font(ctx, &mfont);
            if (nk_list_view_begin(ctx, &lv, "lclines", NK_WINDOW_BORDER, 18, lc.n)) {
                nk_layout_row_dynamic(ctx, 18, 1);
                for (int i = lv.begin; i < lv.end && i < lc.n; i++) {
                    nk_bool sel = i == lc.sel;
                    snprintf(t, sizeof t, "%4d  %s", i, lc.name[i][0] ? lc.name[i] : "(no name)");
                    if (nk_selectable_label(ctx, t, NK_TEXT_LEFT, &sel)) {
                        Uint64 now = SDL_GetTicks();
                        if (lc.sel == i && now - lc.click < 400)
                            go = ok;
                        lc.sel = i, lc.click = now;
                    }
                }
                nk_list_view_end(&lv);
            }
            nk_style_pop_font(ctx);
        }
        if (go && lc.sel >= 0) {
            dbg_start(NULL, 0, lc.lib, lc.sel, lc.port);
            lc.open = 0;
        }
    }
    nk_end(ctx);
}

static void dbg_show(void)
{
    dw.open = 1;
}

static void dbg_regset(nl_regs_t *g, int i, uint64_t v)
{
    switch (i) {
    case 0: g->a = v; break;
    case 1: g->b = v; break;
    case 2: g->c = v; break;
    case 3: g->d = v; break;
    case 4: case 5: case 6: case 7: case 8: g->r[i - 4] = v; break;
    case 9: g->d0 = (unsigned long)(v & 0xFFFFF); break;
    case 10: g->d1 = (unsigned long)(v & 0xFFFFF); break;
    case 11: g->pc = (unsigned long)(v & 0xFFFFF); break;
    case 12: g->p = (int)(v & 15); break;
    case 13: g->st = (unsigned)(v & 0xFFFF); break;
    case 14: g->cy = (int)(v & 1); break;
    default: g->dec = (int)(v & 1); break;
    }
}

#define DBG_MB 4                        /* a hex view: bytes a row */
#define DBG_RH 19                       /* line height of the debugger's lists */
#define DBG_CHG pal[C_CHG]   /* changed since the view before */
#define DBG_DIM pal[C_DIM]
#define DBG_NAME pal[C_LINK]

static float dbg_cw(void)               /* width of a character of the monospaced font */
{
    return mfont.width(mfont.userdata, mfont.height, "0", 1);
}

static float dbg_wcell(int nib)         /* a value cell: as wide as its edit field */
{
    return (float)nib * dbg_cw() + 2 * (ctx->style.edit.padding.x + ctx->style.edit.border) + 4;   /* (+ the cursor) */
}

/* the part of b inside the current panel's visible area: lines scrolled out of a group still
   have bounds (under the panes below), raw mouse tests on them would hit there */
static struct nk_rect dbg_vis(struct nk_rect b)
{
    struct nk_rect c = ctx->current->layout->clip;
    float x0 = b.x > c.x ? b.x : c.x, y0 = b.y > c.y ? b.y : c.y;
    float x1 = b.x + b.w < c.x + c.w ? b.x + b.w : c.x + c.w, y1 = b.y + b.h < c.y + c.h ? b.y + b.h : c.y + c.h;
    return x1 > x0 && y1 > y0 ? nk_rect(x0, y0, x1 - x0, y1 - y0) : nk_rect(-1, -1, 0, 0);
}

/* txt at the edit field's offset; the characters whose bit is set in chg (bit i = txt[i]) in
   DBG_CHG: runs of one color, the font is monospaced */
static void dbg_text_in(struct nk_rect b, const char *txt, struct nk_color col, uint32_t chg)
{
    float px = ctx->style.edit.padding.x + ctx->style.edit.border, cw = dbg_cw();
    float y = b.y + (b.h - mfont.height) / 2;
    int n = (int)strlen(txt);
    for (int i = 0, j; i < n; i = j) {
        int c = i < 32 && chg >> i & 1;
        for (j = i + 1; j < n && (j < 32 && chg >> j & 1) == c; j++)
            ;
        float x = px + (float)i * cw;
        nk_draw_text(nk_window_get_canvas(ctx), nk_rect(b.x + x, y, b.w - x, mfont.height), txt + i, j - i,
                     &mfont, nk_rgba(0, 0, 0, 0), c ? DBG_CHG : col);
    }
}

static void dbg_textm(const char *txt, struct nk_color col, uint32_t chg)
{
    struct nk_rect b;
    if (nk_widget(&b, ctx))
        dbg_text_in(b, txt, col, chg);
}

static void dbg_text(const char *txt, struct nk_color col)
{
    dbg_textm(txt, col, 0);
}

/* bit j set: nibble j of the nib digits shown (most significant first) differs in d = new ^ old */
static uint32_t dbg_nibmask(uint64_t d, int nib)
{
    uint32_t m = 0;
    for (int j = 0; j < nib; j++)
        if (d >> 4 * (nib - 1 - j) & 15)
            m |= 1u << j;
    return m;
}

/* the nibble at a in the view before (any view's), -1: not shown then */
static int dbg_oldnib(unsigned long a)
{
    if (dw.views < 2)
        return -1;
    for (int i = 0; i < dw.nv; i++) {
        unsigned long o = (a - dw.vw[i].olda) & 0xFFFFF;
        if ((long)o < dw.vw[i].oldn)
            return dw.vw[i].old[o];
    }
    return -1;
}

/* bit j set: the nibble m[j] at a + j differs from the view before */
static uint32_t dbg_memmask(const uint8_t *m, unsigned long a, int k)
{
    uint32_t r = 0;
    for (int j = 0; j < k; j++) {
        int o = dbg_oldnib((a + (unsigned long)j) & 0xFFFFF);
        if (o >= 0 && o != (m[j] & 15))
            r |= 1u << j;
    }
    return r;
}

/* a clickable value cell: the next widget's real bounds (nk_widget_bounds, a peek, is off in
   the static rows), its text (chg: dbg_text_in), hover shade; 1 = clicked (en) */
static int dbg_click_textm(const char *txt, struct nk_color col, uint32_t chg, int en)
{
    struct nk_rect b;
    if (!nk_widget(&b, ctx))
        return 0;
    struct nk_rect vb = dbg_vis(b);
    if (en && nk_input_is_mouse_hovering_rect(&ctx->input, vb))
        nk_fill_rect(nk_window_get_canvas(ctx), b, 3, pal[C_BOX]);
    dbg_text_in(b, txt, col, chg);
    return en && nk_input_mouse_clicked(&ctx->input, NK_BUTTON_LEFT, vb);
}

static int dbg_click_text(const char *txt, struct nk_color col, int en)
{
    return dbg_click_textm(txt, col, 0, en);
}

/* a hex value: its text (en: a click edits it), or the edit field of nib digits while it is
   edited (overwrite from the first digit, as Emu48; Enter writes, Esc or a click elsewhere
   cancels); chg: the changed digits (dbg_text_in); 1 = Enter with a value in dw.ebuf */
static int dbg_cell(int id, const char *txt, int nib, uint32_t chg, int en)
{
    if (dw.eid == id && dw.efocus == 2)
        dw.efocus = 1;                  /* text this frame: Nuklear numbers the fields by order */
    else if (dw.eid == id) {
        if (dw.efocus) {                /* a new edit: the focus here, none of another field's state */
            struct nk_window *wn = ctx->current;
            nk_edit_focus(ctx, 0);
            wn->edit.cursor = wn->edit.sel_start = wn->edit.sel_end = 0;
            wn->edit.scrollbar.x = wn->edit.scrollbar.y = 0;
            wn->edit.mode = NK_TEXT_EDIT_MODE_REPLACE;
            dw.efocus = 0;
        }
        nk_flags f = nk_edit_string_zero_terminated(ctx, NK_EDIT_SELECTABLE | NK_EDIT_CLIPBOARD | NK_EDIT_SIG_ENTER,
                                                    dw.ebuf, nib + 1, nk_filter_hex);
        dw.efield = 0;
        if (f & NK_EDIT_COMMITED) {
            nk_edit_unfocus(ctx);       /* Enter keeps Nuklear's focus: it would go to the next field */
            dw.eid = -1;
            return dw.ebuf[0] != 0;
        }
        if (!(f & NK_EDIT_ACTIVE))      /* the focus went elsewhere */
            dw.eid = -1;
        else
            dw.efield = 1;
        return 0;
    }
    if (dbg_click_textm(txt, ctx->style.text.color, chg, en)) {
        dw.eid = id;
        dw.efocus = 1;
        snprintf(dw.ebuf, sizeof dw.ebuf, "%s", txt);
    }
    return 0;
}

static void dbg_setregs(const nl_regs_t *g)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_DBG;
    r.sub = DBG_SET;
    r.regs = *g;
    submit(&r);
}

/* hex digits (at most 2) to memory at a, one nibble each */
static void dbg_write(unsigned long a, const char *hex)
{
    wreq_t r;
    memset(&r, 0, sizeof r);
    r.op = OP_DBG;
    r.sub = DBG_WRITE;
    r.level = (long)a;
    for (; *hex && r.nprog < 2; hex++)
        r.prog[r.nprog++] = (uint8_t)(*hex <= '9' ? *hex - '0' : (*hex | 32) - 'a' + 10);
    submit(&r);
}

/* "A=" and the value of register i (dbg_regname), a 16 nibble one as two cells: the upper 11
   nibbles and [A]; Enter writes the edited cell to the HP */
static void dbg_regline(const wdbg_t *v, int i, int ok)
{
    int nib;
    char val[24], lab[8];
    uint64_t was = dbg_regval(&dw.old, i, &nib), x = dbg_regval(&v->r, i, &nib), d = x ^ was;
    int seen = dw.views > 1;
    snprintf(lab, sizeof lab, "%s=", dbg_regname[i]);
    nk_layout_row_push(ctx, (float)strlen(lab) * dbg_cw() + 2);
    nk_label(ctx, lab, NK_TEXT_LEFT);
    nl_regs_t g = v->r;
    if (nib == 16) {
        const uint64_t am = 0xFFFFF;
        snprintf(val, sizeof val, "%011llX", (unsigned long long)(x >> 20));
        nk_layout_row_push(ctx, dbg_wcell(11));
        if (dbg_cell(DE_REG + i, val, 11, seen ? dbg_nibmask(d >> 20, 11) : 0, ok)) {
            dbg_regset(&g, i, strtoull(dw.ebuf, NULL, 16) << 20 | (x & am));
            dbg_setregs(&g);
        }
        snprintf(val, sizeof val, "%05llX", (unsigned long long)(x & am));
        nk_layout_row_push(ctx, dbg_wcell(5));
        if (dbg_cell(DE_REGA + i, val, 5, seen ? dbg_nibmask(d & am, 5) : 0, ok)) {
            dbg_regset(&g, i, (x & ~am) | strtoull(dw.ebuf, NULL, 16));
            dbg_setregs(&g);
        }
        return;
    }
    snprintf(val, sizeof val, "%0*llX", nib, (unsigned long long)x);
    nk_layout_row_push(ctx, dbg_wcell(nib));
    if (dbg_cell(DE_REG + i, val, nib, seen ? dbg_nibmask(d, nib) : 0, ok)) {
        dbg_regset(&g, i, strtoull(dw.ebuf, NULL, 16));
        dbg_setregs(&g);
    }
}

/* the Break field's completions, one row under it (no popup: a Nuklear popup makes the whole
   window read only while it is open): the names starting with what is typed; a click sets one */
static void dbg_bpcomplete(float width)
{
    const nl_sym_t *m[12];
    int n = dw.bpbuf[0] ? nl_syms_prefix(&syms, dw.bpbuf, m, 12) : 0;
    if (n == 1 && !strcmp(m[0]->name, dw.bpbuf))
        n = 0;
    if (!n)
        return;
    float cw = dbg_cw(), x = 0;
    nk_style_push_font(ctx, &mfont);
    nk_layout_row_begin(ctx, NK_STATIC, DBG_RH + 2, n + 1);
    for (int i = 0; i < n; i++) {
        float bw = (float)strlen(m[i]->name) * cw + 14;
        if (x + bw > width - 4 * cw)
            break;
        x += bw + ctx->style.window.spacing.x;
        nk_layout_row_push(ctx, bw);
        if (nk_button_label(ctx, m[i]->name)) {
            if (!bp_is(m[i]->addr))
                bp_toggle(m[i]->addr);
            dw.bpbuf[0] = 0;
        }
    }
    nk_layout_row_end(ctx);
    nk_style_pop_font(ctx);
}

/* a decoded code line: remembered (newest wins), or looked up (NULL: never shown) */
static void dbg_line_put(unsigned long a, const char *hx, const char *mn)
{
    int i = 0, n = (int)(sizeof dw.lines / sizeof *dw.lines);
    while (i < dw.nlines && dw.lines[i].a != a)
        i++;
    if (i == dw.nlines)
        i = dw.nlines < n ? dw.nlines++ : (int)(a % (unsigned long)n);   /* full: any old one goes */
    dw.lines[i].a = a;
    snprintf(dw.lines[i].hx, sizeof dw.lines[i].hx, "%s", hx);
    snprintf(dw.lines[i].mn, sizeof dw.lines[i].mn, "%s", mn);
}

static int dbg_line_get(unsigned long a)
{
    for (int i = 0; i < dw.nlines; i++)
        if (dw.lines[i].a == a)
            return i;
    return -1;
}

/* Hex | RPL, the active one highlighted: the new mode when clicked, else -1 (en 0: both grayed, tip: why) */
static int dbg_modesel(int rpl, int en, const char *thex, const char *trpl)
{
    int r = -1;
    for (int k = 0; k < 2; k++) {
        int act = k == rpl;
        if (act) {
            nk_style_push_style_item(ctx, &ctx->style.button.normal, nk_style_item_color(pal[C_CURBG]));
            nk_style_push_color(ctx, &ctx->style.button.text_normal, pal[C_CUR]);
        }
        nk_layout_row_push(ctx, 34);
        if (btnt(k ? "RPL" : "Hex", en, k ? trpl : thex) && !act)
            r = k;
        if (act) {
            nk_style_pop_color(ctx);
            nk_style_pop_style_item(ctx);
        }
    }
    return r;
}

/* RPL stream lines from m[0..n) at a (one token each, indented by nesting) into the current
   group; cur: the first line is the next object (D0); a double click on a line: a new view of it there
   (cur 2, the Code pane in RPL mode: a breakpoint there, toggled; breakpoints in red); cur: the
   lines end at a ; that closes no object shown (what follows it in memory is not run next) */
static const char *dbg_nktag;           /* the Code pane's current line: RPL / ML (nk_desc) */

static void dbg_stream(const uint8_t *m, long n, unsigned long a, int lines, int cur, int ok)
{
    long i = 0;
    int depth = 0;
    char t[240], tok[200];
    for (int line = 0; line < lines; line++) {
        int ne;
        long sz = ov_rpl_token(m, n, i, dbg_name, NULL, tok, sizeof tok, &ne);
        if (!sz)
            break;
        int top = ne < 0 && !depth;     /* a ; that closes no object shown here */
        if (ne < 0 && depth > 0)
            depth--;
        unsigned long ta = (a + (unsigned long)i) & 0xFFFFF;
        dbg_streamline(cur, ta, line == 0 && dbg_nktag ? dbg_nktag : "", depth, tok, t, sizeof t);
        if (ne > 0)
            depth++;
        nk_layout_row_dynamic(ctx, DBG_RH, 1);
        struct nk_rect lb = nk_widget_bounds(ctx);
        if (cur && line == 0)
            nk_fill_rect(nk_window_get_canvas(ctx), lb, 0, pal[C_CURBG]);
        dbg_text(t, cur && line == 0 ? pal[C_CUR] : cur == 2 && bp_is(ta) ? pal[C_ERRTEXT]
                    : cur == 2 && hook_is(ta) ? pal[C_WARN] : ctx->style.text.color);
        if (ok && cur == 2 && nk_input_mouse_clicked(&ctx->input, NK_BUTTON_LEFT, dbg_vis(lb)) &&
            !on_menu(ctx->input.mouse.buttons[NK_BUTTON_LEFT].clicked_pos.x, ctx->input.mouse.buttons[NK_BUTTON_LEFT].clicked_pos.y))
            bp_toggle(ta);
        else if (ok && cur != 2 && dbl_in(dbg_vis(lb)) &&
                 !on_menu(ctx->input.mouse.buttons[NK_BUTTON_DOUBLE].clicked_pos.x, ctx->input.mouse.buttons[NK_BUTTON_DOUBLE].clicked_pos.y))
            dbg_goto(ta, 1);
        if (ok && cur == 2)
            dbg_linemenu(ta, dbg_vis(lb));
        i += sz;
        if (cur && top)
            break;                      /* the Code pane: a ; at the top ends the stream (the return stack goes on) */
    }
}

/* a square drop-down: only Nuklear's arrow, centered. Its button: header.h - 2 button_padding.y wide at
   header.x + header.w - header.h - button_padding.y (left of center in a square); padding.y 0: the
   whole square, the arrow inset by the button's padding + the old padding.y (its size as before);
   NK_SYMBOL_NONE: no second symbol on the left */
static int combo_arrow(struct nk_vec2 size)
{
    struct nk_vec2 bp = ctx->style.combo.button_padding, p = ctx->style.combo.button.padding;
    nk_style_push_vec2(ctx, &ctx->style.combo.button_padding, nk_vec2(bp.x, 0));
    nk_style_push_vec2(ctx, &ctx->style.combo.button.padding, nk_vec2(p.x + bp.y, p.y + bp.y));
    int r = nk_combo_begin_symbol(ctx, NK_SYMBOL_NONE, size);
    nk_style_pop_vec2(ctx);
    nk_style_pop_vec2(ctx);
    return r;
}

/* a view's target: presets for the menu beside the field */
static const char *const dbg_vpre[] = { "D0", "D1", "PC", "@TEMPTOP", "@DSKTOP", "@RSKTOP", "@TEMPOB" };

/* one view of the list: its row (target, Hex | RPL, lines, close), then its lines: hex rows of 4 bytes
   with their characters (a click edits a byte), the object stream (RPL), or the stack's levels (RPL, D1);
   gw: the width of the list; *del: this view's [x] */
static void dbg_vdraw(int vi, const wdbg_t *v, int ok, float gw, int *del)
{
    float cw = dbg_cw(), tw = dbg_wcell(10), lw = 8 * cw;
    int d1 = dw.vw[vi].q.kind == WV_D1;
    wview_t e = dw.vw[vi].q;
    char t[240];
    nk_layout_row_begin(ctx, NK_STATIC, 22, 10);
    nk_layout_row_push(ctx, tw);
    struct nk_rect fb = nk_widget_bounds(ctx);
    int bad = dw.vw[vi].bad;
    if (bad) {
        nk_style_push_color(ctx, &ctx->style.edit.text_normal, pal[C_ERRTEXT]);
        nk_style_push_color(ctx, &ctx->style.edit.text_hover, pal[C_ERRTEXT]);
        nk_style_push_color(ctx, &ctx->style.edit.text_active, pal[C_ERRTEXT]);
    }
    nk_flags f = nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, dw.vw[vi].tgt,
                                                sizeof dw.vw[vi].tgt, nk_filter_default);
    if (bad)
        nk_style_pop_color(ctx), nk_style_pop_color(ctx), nk_style_pop_color(ctx);
    tip(fb, bad ? "not a target: D0, D1, PC, an address, an entry name, or @name / @address (the 5 nibbles there)"
                : "where: D0, D1, PC, an address, an entry name, or @name / @address (the address stored "
                  "there, e.g. @TEMPTOP); Enter applies");
    if (f & NK_EDIT_COMMITED) {
        char tx[24];
        nk_edit_unfocus(ctx);           /* (Enter keeps Nuklear's focus: it would go to the next field) */
        snprintf(tx, sizeof tx, "%s", dw.vw[vi].tgt);
        dbg_vapply(vi, tx);
    } else if (f & NK_EDIT_ACTIVE)
        dw.typing = 1;
    else if (!bad && strcmp(dw.vw[vi].tgt, dw.vw[vi].cmt))      /* left without Enter: the target as it is */
        memcpy(dw.vw[vi].tgt, dw.vw[vi].cmt, sizeof dw.vw[vi].tgt);
    nk_layout_row_push(ctx, 22);
    struct nk_rect cb = nk_widget_bounds(ctx);
    int pick = -1;
    if (combo_arrow(nk_vec2(130, 26.0f * 7 + 8))) {
        mfill();
        nk_layout_row_dynamic(ctx, 22, 1);
        for (int i = 0; i < 7; i++)
            if (nk_combo_item_label(ctx, dbg_vpre[i], NK_TEXT_LEFT))
                pick = i;
        nk_combo_end(ctx);
    }
    tip(cb, "pick a target: D0, D1, PC, or a RAM pointer: @TEMPTOP, @DSKTOP, @RSKTOP, @TEMPOB");
    if (pick >= 0)
        dbg_vapply(vi, dbg_vpre[pick]);
    int md = dbg_modesel(e.rpl, 1, "the memory as bytes with their characters (a click edits a byte)",
                         d1 ? "the data stack's levels with their objects" : "the object stream from there");
    if (md >= 0) {
        dw.vw[vi].q.rpl = md;
        dw.vw[vi].curn = dw.vw[vi].oldn = 0;
        dbg_vsend();
    }
    nk_layout_row_push(ctx, lw);
    snprintf(t, sizeof t, "%d line%s", e.lines, e.lines == 1 ? "" : "s");
    dbg_text(t, DBG_DIM);
    nk_layout_row_push(ctx, 22);
    if (btnt("-", dw.vw[vi].q.lines > 1, "one line less")) {
        dw.vw[vi].q.lines--;
        dbg_vsend();
    }
    nk_layout_row_push(ctx, 22);
    if (btnt("+", e.lines < WDBG_VL, "one line more (32 at most)")) {
        dw.vw[vi].q.lines = e.lines + 1;
        dbg_vsend();
    }
    float used = tw + 22 + 68 + lw + 44 + 22 + 9 * 4 + 4;
    nk_layout_row_push(ctx, gw > used + 2 ? gw - used : 2);
    nk_spacing(ctx, 1);
    nk_layout_row_push(ctx, 22);
    if (btnt("x", 1, "close this view"))
        *del = vi;
    nk_layout_row_end(ctx);

    const wvres_t *x = dbg_vres(v, vi);
    if (!x)
        return;
    const uint8_t *m = x->m;
    unsigned long a = x->ra;
    if (x->hasso) {                     /* the stack: pointer and object, a double click: the object in a new view */
        unsigned long pp = 1;
        for (int i = 0; i < e.lines && pp; i++) {
            unsigned long p = 0;
            for (int k = 0; k < 5; k++)
                p |= (unsigned long)(m[5 * i + k] & 15) << 4 * k;
            pp = p;
            const char *nm = p ? dbg_obname(p, x->so[i]) : NULL;
            char o[200];
            if (!p)
                snprintf(o, sizeof o, "(end of the stack)");
            else if (nm)
                snprintf(o, sizeof o, "%s", nm);
            else if (p < 0x200 || !ov_rpl_line(x->so[i], WDBG_SO, dbg_name, NULL, o, sizeof o))
                snprintf(o, sizeof o, "?");
            snprintf(t, sizeof t, "%d: %05lX  %s", i + 1, p, o);
            nk_layout_row_dynamic(ctx, DBG_RH, 1);
            struct nk_rect lb = nk_widget_bounds(ctx);
            uint32_t pm = dbg_memmask(m + 5 * i, (a + 5UL * (unsigned long)i) & 0xFFFFF, 5), chg = 0;
            int at = (int)(strchr(t, ':') - t) + 2;     /* the pointer's digits: high nibble first */
            for (int j = 0; j < 5; j++)
                if (pm >> j & 1)
                    chg |= 1u << (at + 4 - j);
            dbg_textm(t, ctx->style.text.color, chg);
            if (ok && p >= 0x200 && dbl_in(dbg_vis(lb)))
                dbg_goto(p, 1);
        }
        return;
    }
    if (e.rpl) {
        dbg_stream(m, x->n, a, e.lines, e.kind == WV_D0, ok);
        return;
    }
    for (int row = 0; row < e.lines && 8 * row + 8 <= x->n; row++) {
        const uint8_t *mr = m + 2 * DBG_MB * row;
        unsigned long ra = (a + 2UL * DBG_MB * (unsigned long)row) & 0xFFFFF;
        char as[12];
        for (int j = 0; j < DBG_MB; j++) {
            int ch = mr[2 * j] | mr[2 * j + 1] << 4;
            as[j] = ch >= 32 && ch < 127 ? (char)ch : '.';
        }
        as[DBG_MB] = 0;
        nk_layout_row_begin(ctx, NK_STATIC, DBG_RH, DBG_MB + 2);
        nk_layout_row_push(ctx, 6 * cw);
        snprintf(t, sizeof t, "%05lX", ra);
        dbg_text(t, DBG_DIM);
        for (int j = 0; j < DBG_MB; j++) {
            int id = DE_MEM + 128 * vi + row * DBG_MB + j;
            char by[4];
            dbg_hex(mr + 2 * j, 2, by);
            uint32_t chg = dbg_memmask(mr + 2 * j, (ra + 2UL * (unsigned long)j) & 0xFFFFF, 2);
            nk_layout_row_push(ctx, dbg_wcell(2));
            unsigned long ba = (ra + 2UL * (unsigned long)j) & 0xFFFFF;
            int typed = ctx->input.keyboard.text_len > 0;  /* (the field uses the text up) */
            if (dbg_cell(id, by, 2, chg, ok))   /* Enter: this byte's nibbles to the HP */
                dbg_write(ba, dw.ebuf);
            else if (dw.eid == id && ctx->current->edit.cursor >= 2 && typed && strlen(dw.ebuf) == 2) {
                /* the second digit typed: written, on to the next byte (none after the view's last) */
                dbg_write(ba, dw.ebuf);
                nk_edit_unfocus(ctx);   /* the next field opens in the next frame */
                dw.efield = 0;
                if (id + 1 < DE_MEM + 128 * vi + x->n / 2) {
                    dw.eid = id + 1, dw.efocus = 2;
                    dbg_hex(m + 2 * (id + 1 - DE_MEM - 128 * vi), 2, dw.ebuf);
                } else
                    dw.eid = -1;
            }
        }
        nk_layout_row_push(ctx, (DBG_MB + 1) * cw);
        dbg_text(as, DBG_DIM);
        nk_layout_row_end(ctx);
    }
}

/* the window closed: a live session is aborted (as Abort; Go runs into the bug being debugged,
   unstoppable) */
static void dbg_close(void)
{
    dw.open = 0;
    SDL_LockMutex(W.mu);
    int live = W.dbg.live;
    SDL_UnlockMutex(W.mu);
    if (live) {
        if (w_busy())
            w_cancel();                 /* a Run (or step) stops first: Abort waits for it */
        dbg_req(DBG_ABORT);
    }
}

static void debugger_in(int w, int h)
{
    wdbg_t v;
    int hk_copied = 0;
    int ok, idle;
    SDL_LockMutex(W.mu);
    v = W.dbg;
    if (!hk_copied) {                   /* (the hooks for the code lines and the menu) */
        dw.nhk = v.live ? v.nhk : 0;
        for (int i = 0; i < dw.nhk; i++)
            dw.hka[i] = v.hk[i].a, dw.hkc[i] = (unsigned char)v.hk[i].comp, dw.hkh[i] = v.hk[i].hits;
        hk_copied = 1;
    }
    ok = W.connected && !W.busy && v.live;
    idle = W.connected && !W.busy;
    SDL_UnlockMutex(W.mu);
    syms.bank = v.live ? v.bank : 0;    /* (HP49G: view 2's names by its flash bank) */
    dbg_vload();
    if (v.seq != dw.seen) {             /* a new view: edits of old values end, changes are marked */
        int keep = 0;
        if (dw.eid >= DE_MEM && v.ok && (dw.eid - DE_MEM) / 128 < dw.nv) {   /* a memory edit goes on over its own writes (next byte) */
            const wvres_t *x = dbg_vres(&v, (dw.eid - DE_MEM) / 128);
            keep = x && x->ra == dw.vw[(dw.eid - DE_MEM) / 128].cura;
        }
        dw.seen = v.seq;
        if (!keep)
            dw.eid = -1;
        dw.old = dw.views ? dw.cur : v.r;
        dw.cur = v.r;
        for (int i = 0; v.ok && i < dw.nv; i++) {
            const wvres_t *x = dbg_vres(&v, i);
            if (!x)
                continue;
            memcpy(dw.vw[i].old, dw.vw[i].cur, sizeof dw.vw[i].old);
            dw.vw[i].olda = dw.vw[i].cura, dw.vw[i].oldn = dw.vw[i].curn;
            memcpy(dw.vw[i].cur, x->m, (size_t)x->n);
            dw.vw[i].cura = x->ra, dw.vw[i].curn = x->n;
        }
        dw.views = v.live ? dw.views + 1 : 0;
    }
    if (dw.xtest && ok) {               /* (once the queued steps are done) */
        dw.xtest = 0;
        dbg_close();
        return;
    }
    if (nk_begin(ctx, "Debugger", nk_rect(0, 0, (float)w, (float)h), NK_WINDOW_NO_SCROLLBAR)) {
        struct nk_rect cr = nk_window_get_content_region(ctx);
        char t[200];
        if (dw.efield && dw.eid < 0)    /* an edit ended outside its field (new view, Esc): drop its focus */
            nk_edit_unfocus(ctx);
        dw.efield = 0;
        static const struct { const char *lab; int sub; float w; } tb[] = {
            { "Into  F7", DBG_INTO, 90 }, { "Next  F8", DBG_OVER, 90 }, { "Out  F9", DBG_OUT, 85 },
            { "Run  F6", DBG_RUN, 85 }, { "Go  F5", DBG_GO, 80 }, { "Release", DBG_RELEASE, 75 },
            { "Abort", DBG_ABORT, 65 } };
        int rm = v.live && v.rmode, rstop = rm && (v.rfin || v.rerr);   /* RPL: finished or an error */
        static const char *tbtip[7][2] = {     /* ML, RPL */
            { "one instruction; a GOSUB is entered  (I)",
              "one object; secondaries, ids, ROMPTRs and EVAL are entered  (I)" },
            { "one instruction; a GOSUB runs as a whole  (N)", "one object, run as a whole  (N)" },
            { "on until this subroutine returns (RSTK level 1)  (O)", "the rest of this secondary  (O)" },
            { "on to the next breakpoint  (R)",
              "Into steps until a breakpoint (a code line or an object) or the end  (R)" },
            { "on at full speed until a hook; no hooks: the session ends, the program runs on  (G)",
              "on at full speed until a hook; no hooks: the session ends, the program runs on  (G)" },
            { "end the session: the hooks back as no-ops, the program runs on at full speed",
              "end the session: the hooks back as no-ops, the program runs on at full speed" },
            { "end the session: the program is dropped, back in the server",
              "end the session: the program is dropped, back in the server" } };
        /* why a button is grayed out (NULL: the button's own reason) */
        const char *why = !v.live ? "no session: right-click level 1, a variable or a library > Debug"
                        : !ok ? "the HP is busy" : rm && v.rbad ? "the RPL state is lost: only Abort"
                        : rm && v.rfin ? "finished: only Go or Abort"
                        : rm && v.rerr ? "an error: Go raises it, Abort drops it" : NULL;
        nk_layout_row_begin(ctx, NK_STATIC, 26, 12);
        for (int k = 0; k < 7; k++) {
            int sub = tb[k].sub;
            nk_layout_row_push(ctx, tb[k].w);
            int en = ok && (sub != DBG_OUT || rm || v.r.rstk[0]) && (sub != DBG_RUN || dw.nbp || dw.nro || rm) &&
                     (!rm || !v.rbad || sub == DBG_ABORT) &&
                     (!rstop || sub == DBG_GO || sub == DBG_ABORT);   /* Release: not at an error or the end */
            const char *tt = en ? tbtip[k][rm] : why ? why
                           : sub == DBG_OUT ? "no return address (RSTK level 1 empty)"
                           : "set a breakpoint first: click a code line, or a name + Break";
            if (btnt(tb[k].lab, en, tt))
                dbg_req(sub);
        }
        const char *rwhy = !v.live || !ok || rm ? why : "RPL mode only";
        int ren = ok && rm && !v.rbad && !rstop;
        nk_layout_row_push(ctx, 50);    /* RPL: past the next object; right click: the rest (SDB's right shift) */
        struct nk_rect sb = nk_widget_bounds(ctx);
        if (btnt("Skip", ren, ren ? "past the next object, not run  (S);  right click: the rest  (Shift+S)" : rwhy))
            dbg_req(DBG_SKIP);
        if (ren && ctx_menu(nk_vec2(230, 36), sb)) {
            nk_layout_row_dynamic(ctx, 22, 1);
            if (mitem("Skip the rest (SEMI)", 1))
                dbg_req(DBG_SEMI);
            nk_contextual_end(ctx);
        }
        nk_layout_row_push(ctx, 50);    /* RPL: level 1 run as the next object */
        if (btnt("Exec", ren, ren ? "level 1 popped and run as the next object  (E)" : rwhy))
            dbg_req(DBG_EXEC);
        nk_layout_row_push(ctx, 42);    /* RPL: Into never enters a secondary */
        if (v.rnoin) {
            nk_style_push_style_item(ctx, &ctx->style.button.normal, nk_style_item_color(pal[C_CURBG]));
            nk_style_push_color(ctx, &ctx->style.button.text_normal, pal[C_CUR]);
        }
        if (btnt("IN?", ok && rm, !(ok && rm) ? rwhy : v.rnoin ? "on: Into runs secondaries as a whole"
                                                               : "off: Into enters secondaries"))
            dbg_lreq(DBG_NOIN, !v.rnoin);
        if (v.rnoin) {
            nk_style_pop_color(ctx);
            nk_style_pop_style_item(ctx);
        }
        nk_layout_row_push(ctx, 50);    /* the mode: RPL steps objects, ML instructions */
        int men = ok && (rm ? !v.rbad && !v.rerr && !v.rfin : 1);
        if (btnt(rm ? "ML" : "RPL", men, !men ? why : rm && (v.nk == NL_NK_PRIM || v.nk == NL_NK_CODE) ?
                 "to ML: at the first instruction of the next object's machine code"
                 : rm && v.nk == NL_NK_ROMP ? "to ML: straight to the ROMPTR's command (code: its first "
                 "instruction; a program: its DOCOL)"
                 : rm ? "to ML: instruction steps from the next object's LOOP"
                 : "to RPL: on until the inner loop takes the next object (Cancel stops)")) {
            if (rm)
                dbg_mode(0);
            else
                dbg_req(DBG_CONT);      /* on until the inner loop takes the next object */
        }
        nk_layout_row_push(ctx, 60);    /* ML cycles: Next/Out/Run step every instruction while on */
        struct nk_rect cb = nk_widget_bounds(ctx);
        if (v.cycon) {
            nk_style_push_style_item(ctx, &ctx->style.button.normal, nk_style_item_color(pal[C_CURBG]));
            nk_style_push_color(ctx, &ctx->style.button.text_normal, pal[C_CUR]);
        }
        if (btnt("Cycles", ok, !ok ? (why ? why : "the HP is busy") : v.cycon ?
                 "on: machine code cycles counted; Next, Out and Run step every instruction (slower)  "
                 "right click: total to 0" : "off: count machine code cycles (Next, Out and Run then step "
                 "every instruction)"))
            dbg_lreq(DBG_CYC, !v.cycon);
        if (v.cycon) {
            nk_style_pop_color(ctx);
            nk_style_pop_style_item(ctx);
        }
        if (ok && v.cycon && ctx_menu(nk_vec2(200, 36), cb)) {
            nk_layout_row_dynamic(ctx, 22, 1);
            if (mitem("Total cycles to 0", 1))
                dbg_lreq(DBG_CYC, 2);
            nk_contextual_end(ctx);
        }
        nk_layout_row_end(ctx);
        nk_layout_row_dynamic(ctx, 18, 1);  /* the state: its own line (after the buttons it was cut) */
        if (v.live && rm)
            snprintf(t, sizeof t, " RPL  %ld steps  %s", v.steps, v.rbad ? "the RPL state is lost: only Abort" :
                     v.rfin ? "finished: Go or Abort" :
                     v.rerr ? "the last step raised an error: Go raises it, Abort drops it" : "");
        else if (v.live)
            snprintf(t, sizeof t, " %ld steps   nlDBG %05lX   %d names (%d own)", v.steps, v.base, syms.n,
                     nsyms_user);
        else
            snprintf(t, sizeof t, " no session: right-click level 1, a variable or a library > Debug");
        nk_label_colored(ctx, t, NK_TEXT_LEFT, rm && (v.rerr || v.rbad) ? pal[C_ERRTEXT] : DBG_DIM);
        if (!v.live) {                  /* no session: a ROM object by name (xSIN, SIN, =NAME, #addr) */
            static char rname[48], rerr[80];
            nk_layout_row_begin(ctx, NK_STATIC, 26, 4);
            nk_layout_row_push(ctx, 130);
            nk_label(ctx, " Debug a ROM word:", NK_TEXT_LEFT);
            nk_layout_row_push(ctx, 180);
            nk_flags ev = edit_field(NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, rname, sizeof rname, nk_filter_default);
            nk_layout_row_push(ctx, 60);
            int go = btnt("Debug", idle && rname[0], "starts on that ROM object: an entry (xSIN), a User "
                          "command (SIN), =NAME or #addr; RPL mode for a secondary  (Enter)");
            if ((go || (ev & NK_EDIT_COMMITED)) && idle && rname[0]) {
                long a = bp_parse(rname);
                rerr[0] = 0;
                if (a <= 0 || (a & WDBG_ROMP))
                    snprintf(rerr, sizeof rerr, "unknown: %s", rname);
                for (int i = 0; !rerr[0] && i < syms.n; i++)
                    if (syms.a[i].addr == (unsigned long)a && syms.a[i].kind == 'm')
                        snprintf(rerr, sizeof rerr, "ML code, not an object: Break + Run");
                if (!rerr[0])
                    dbg_start_rom((unsigned long)a);
            }
            nk_layout_row_push(ctx, 300);
            nk_label_colored(ctx, rerr, NK_TEXT_LEFT, pal[C_ERR]);
            nk_layout_row_end(ctx);
        }

        /* breakpoints: Break at (hex, entry, command name or ROMPTR; completions below it), Run to,
           Clear, the list */
        {                               /* a Run's GC moved TEMPOB breakpoints: the list follows */
            static int mapseen;
            SDL_LockMutex(W.mu);
            if (W.dbg.bpmapseq != mapseen) {
                mapseen = W.dbg.bpmapseq;
                for (int j = 0; j < W.dbg.nbpmap; j++)
                    for (int i = 0; i < dw.nbp; i++)
                        if (dw.bp[i] == W.dbg.bpmap[2 * j]) {
                            dw.bp[i] = W.dbg.bpmap[2 * j + 1];
                            break;
                        }
            }
            static int hitseen;         /* a Run's hits (after the moves above: at the new addresses) */
            if (W.dbg.hitseq != hitseen) {
                hitseen = W.dbg.hitseq;
                for (int j = 0; j < W.dbg.nhits; j++) {
                    unsigned long a = W.dbg.hits[j].a, off = W.dbg.hits[j].off;
                    if (off == (unsigned long)-1) {
                        for (int i = 0; i < dw.nbp; i++)
                            if (dw.bp[i] == a)
                                dw.bphit[i] += W.dbg.hits[j].n;
                    } else {
                        int i = ro_at(a, off);
                        if (i >= 0)
                            dw.rohit[i] += W.dbg.hits[j].n;
                    }
                }
            }
            SDL_UnlockMutex(W.mu);
        }
        if (dbg_findwait) {             /* Break on a library command: the HP's answer */
            SDL_LockMutex(W.mu);
            int fs = W.dbg.foundseq;
            unsigned long fv = W.dbg.found;
            SDL_UnlockMutex(W.mu);
            if (fs >= dbg_findwait) {
                dbg_findwait = 0;
                if (fv && !bp_is(fv))
                    bp_toggle(fv);
            }
        }
        nk_layout_row_begin(ctx, NK_STATIC, 24, 5);
        nk_layout_row_push(ctx, 160);
        nk_flags bf = nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, dw.bpbuf,
                                                     sizeof dw.bpbuf, nk_filter_default);
        dw.bptyping = (bf & NK_EDIT_ACTIVE) != 0;
        nk_layout_row_push(ctx, 60);
        if (btnt("Break", dw.bpbuf[0] != 0, "a breakpoint at the address, entry name, command name or "
                 "ROMPTR lib cmd typed beside it") || ((bf & NK_EDIT_COMMITED) && dw.bpbuf[0]))
            dbg_target(dw.bpbuf, 0);
        nk_layout_row_push(ctx, 65);
        int rten = v.live && ok && !(v.rmode && (v.rbad || v.rfin || v.rerr));
        if (btnt("Run to", dw.bpbuf[0] && rten, !dw.bpbuf[0] ? "type an address, entry name, command name or "
                 "ROMPTR lib cmd beside Break first" : !rten ? (why ? why : "not now")
                 : "Run until there (a breakpoint for this Run only)"))
            dbg_target(dw.bpbuf, 1);
        nk_layout_row_push(ctx, 55);
        if (btnt("Clear", dw.nbp > 0 || dw.nro > 0, "remove all breakpoints"))
            dw.nbp = dw.nro = 0;        /* (their counts go with them) */
        nk_layout_row_push(ctx, cr.w - 370);
        {
            int n = 0;
            char bt[48];
            t[0] = 0;
            for (int i = 0; i < dw.nbp && n < (int)sizeof t - 60; i++) {
                bp_text(dw.bp[i], bt, sizeof bt);
                n += snprintf(t + n, sizeof t - (size_t)n, "%s%s", i ? "   " : "", bt);
                n += bp_cnttext(dw.bpstop[i], dw.bphit[i], t + n, sizeof t - (size_t)n);
            }
            for (int i = 0; i < dw.nro && n < (int)sizeof t - 60; i++) {    /* covered: command + offset */
                n += snprintf(t + n, sizeof t - (size_t)n, "%sROMPTR %03lX %03lX +%lX", n ? "   " : "",
                              dw.ro[2 * i] >> 12, dw.ro[2 * i] & 0xFFF, dw.ro[2 * i + 1]);
                n += bp_cnttext(dw.rostop[i], dw.rohit[i], t + n, sizeof t - (size_t)n);
            }
            for (int i = 0; i < dw.nhk && n < (int)sizeof t - 60; i++)      /* the hooks (Go) */
            {
                n += snprintf(t + n, sizeof t - (size_t)n, "%shook %05lX%s", n ? "   " : "", dw.hka[i],
                              dw.hkc[i] ? " (compiled)" : "");
                if (dw.hkh[i])
                    n += snprintf(t + n, sizeof t - (size_t)n, " (%ld hit%s)", dw.hkh[i], dw.hkh[i] > 1 ? "s" : "");
            }
            nk_label_colored(ctx, dw.nbp || dw.nro || dw.nhk ? t : "breakpoints: click a code line, or a name + Break",
                             NK_TEXT_LEFT, dw.nbp || dw.nro || dw.nhk ? pal[C_ERRTEXT] : DBG_DIM);
        }
        nk_layout_row_end(ctx);
        dbg_bpcomplete(cr.w);
        /* what is left below the rows above (buttons, state, ROM word, breakpoints, completions) */
        float sp = ctx->style.window.spacing.y;
        float rest = cr.h - (nk_widget_bounds(ctx).y - cr.y) - 4 - (22 + sp), cw = dbg_cw();   /* - status line */
        float rw = 22 * cw + 40;                           /* registers: "R0=" + 16 digits */
        if (rw < 270)
            rw = 270;
        float lw = cr.w - rw - ctx->style.window.spacing.x - 2;
        float rh = (v.live && v.cycon ? 15 : 14) * (DBG_RH + 1) + 3 * 4 + 56;   /* every register line (+ cycles), no scrolling */
        nk_style_push_font(ctx, &mfont);
        nk_style_push_vec2(ctx, &ctx->style.window.spacing, nk_vec2(4, 1));
        /* edit fields in DBG_RH rows: padding 4 would leave 8 pixels for the digits; 1 also keeps
           the gap between a register's two cells (upper nibbles, [A]) at about a character */
        nk_style_push_vec2(ctx, &ctx->style.edit.padding, nk_vec2(1, 1));

        nk_layout_row_begin(ctx, NK_STATIC, rest, 2);
        nk_layout_row_push(ctx, lw);
        if (nk_group_begin(ctx, "LeftCol", NK_WINDOW_NO_SCROLLBAR)) {   /* code, D0 D1, memory */
            struct nk_rect lc = nk_window_get_content_region(ctx);
            float vh = 40;              /* the views' room: all of them, 68% of the column at most */
            for (int i = 0; i < dw.nv; i++) {
                vh += 23 + (float)dw.vw[i].q.lines * (DBG_RH + 1);
            }
            float bh = vh < 0.68f * lc.h ? vh : 0.68f * lc.h;
            float ch = lc.h - bh - sp - 2;
            if (ch < 120)
                ch = 120;
            /* ---- code: the PCs before, entry labels, the current line, breakpoints (a click toggles) */
            nk_layout_row_dynamic(ctx, ch, 1);
            if (nk_group_begin(ctx, "Code", NK_WINDOW_BORDER | NK_WINDOW_TITLE)) {
                nk_layout_row_dynamic(ctx, DBG_RH, 1);
                if (v.live && v.ok && v.rmode) {    /* RPL: the stream at I, the next object first */
                    const char *ds = nk_desc(v.nk, v.rnoin, &dbg_nktag);
                    nk_label_colored(ctx, ds ? ds : "", NK_TEXT_LEFT, v.nk == NL_NK_CODE || v.nk == NL_NK_PRIM ?
                                     pal[C_LINK] : DBG_DIM);
                    dbg_stream(v.code, WDBG_CODE, v.codeaddr, 30, 2, ok);
                    dbg_nktag = NULL;
                }
                for (int i = 2; i >= 0; i--)        /* executed before, gray: as listed then, with its label */
                    if (v.live && v.prev[i] && !v.rmode) {
                        unsigned long o;
                        const char *nm = nl_syms_near(&syms, v.prev[i], 0x400, &o);
                        int k = dbg_line_get(v.prev[i]);
                        if (nm && !o) {
                            dbg_labline(nm, t, sizeof t);
                            nk_label_colored(ctx, t, NK_TEXT_LEFT, pal[C_LINKDIM]);
                        }
                        dbg_prevline(v.prev[i], k >= 0 ? dw.lines[k].hx : NULL, k >= 0 ? dw.lines[k].mn : NULL,
                                     nm, o, t, sizeof t);
                        nk_label_colored(ctx, t, NK_TEXT_LEFT, pal[C_FAINT]);
                    }
                long off = 0;
                for (int line = 0; v.live && v.ok && !v.rmode && line < 40; line++) {
                    uint8_t z[24] = { 0 };
                    nl_ins_t in;
                    long k = WDBG_CODE - off;
                    if (k <= 0)
                        break;
                    memcpy(z, v.code + off, (size_t)(k < 22 ? k : 22));
                    unsigned long ia = (v.codeaddr + (unsigned long)off) & 0xFFFFF;
                    nl_sat_decode(z, ia, &in);
                    if (off + in.len > WDBG_CODE)
                        break;
                    nl_syms_ins(&syms, &in);
                    const char *lab = nl_syms_name(&syms, ia);
                    if (lab) {
                        dbg_labline(lab, t, sizeof t);
                        nk_label_colored(ctx, t, NK_TEXT_LEFT, DBG_NAME);
                        line++;
                    }
                    char hx[24], mn[64];
                    int nh = in.len < 10 ? in.len : 10;
                    dbg_hex(v.code + off, nh, hx);
                    if (in.len > 10)
                        strcat(hx, "+");
                    dbg_mnem(&in, mn, sizeof mn);
                    dbg_line_put(ia, hx, mn);
                    int isbp = bp_is(ia);
                    dbg_codeline(off == 0, isbp, ia, hx, mn, t, sizeof t);
                    struct nk_rect lb = nk_widget_bounds(ctx);
                    if (off == 0)
                        nk_fill_rect(nk_window_get_canvas(ctx), lb, 0, pal[C_CURBG]);
                    nk_label_colored(ctx, t, NK_TEXT_LEFT, off == 0 ? pal[C_CUR] : isbp ? pal[C_ERRTEXT] :
                                     hook_is(ia) ? pal[C_WARN] : ctx->style.text.color);
                    if (nk_input_mouse_clicked(&ctx->input, NK_BUTTON_LEFT, dbg_vis(lb)) &&   /* a click: break here */
                        !on_menu(ctx->input.mouse.buttons[NK_BUTTON_LEFT].clicked_pos.x,
                                 ctx->input.mouse.buttons[NK_BUTTON_LEFT].clicked_pos.y))
                        bp_toggle(ia);
                    if (ok)
                        dbg_linemenu(ia, dbg_vis(lb));
                    off += in.len;
                }
                nk_group_end(ctx);
            }

            /* ---- the views: D0, D1, PC, an address or a RAM pointer each, as hex rows of 4 bytes (changed
               nibbles in color, a click on a byte edits it), the object stream or the stack */
            nk_layout_row_dynamic(ctx, bh, 1);
            if (nk_group_begin(ctx, "Views", NK_WINDOW_BORDER)) {
                float gw = nk_window_get_content_region(ctx).w - 16;
                int del = -1;
                dw.typing = 0;
                nk_layout_row_begin(ctx, NK_STATIC, 22, 3);
                nk_layout_row_push(ctx, 8 * cw);
                dbg_text("Views", DBG_DIM);
                nk_layout_row_push(ctx, gw - 8 * cw - 22 - 8 > 2 ? gw - 8 * cw - 22 - 8 : 2);
                nk_spacing(ctx, 1);
                nk_layout_row_push(ctx, 22);
                if (btnt("+", v.live && dw.nv < WDBG_NV, !v.live ? "no session" : dw.nv >= WDBG_NV
                         ? "8 views at most" : "a new view: at PC, change the target beside it")) {
                    snprintf(t, sizeof t, "%05lX", v.r.pc);
                    dbg_vadd(t, 0, memlines);
                }
                nk_layout_row_end(ctx);
                for (int i = 0; v.live && i < dw.nv; i++)
                    dbg_vdraw(i, &v, ok, gw, &del);
                if (del >= 0)
                    dbg_vdel(del);
                nk_group_end(ctx);
            }
            nk_group_end(ctx);
        }
        nk_layout_row_push(ctx, rw);
        if (nk_group_begin(ctx, "RightCol", NK_WINDOW_NO_SCROLLBAR)) {  /* registers, RSTK */
            struct nk_rect rc = nk_window_get_content_region(ctx);
            /* ---- registers, all on one screen (Emu48), with the nibbles at D0 D1 PC (Jazz) */
            nk_layout_row_dynamic(ctx, rh, 1);
            if (nk_group_begin(ctx, "Registers", NK_WINDOW_BORDER | NK_WINDOW_TITLE | NK_WINDOW_NO_SCROLLBAR)) {
                const nl_regs_t *g = &v.r;
                int on = ok && v.live;
                for (int i = 0; v.live && i < 9; i++) {           /* A B C D, R0-R4 */
                    if (i == 4) {
                        nk_layout_row_dynamic(ctx, 3, 1);
                        nk_spacing(ctx, 1);
                    }
                    nk_layout_row_begin(ctx, NK_STATIC, DBG_RH, 3);
                    dbg_regline(&v, i, on);
                    nk_layout_row_end(ctx);
                }
                if (v.live) {
                    nk_layout_row_dynamic(ctx, 3, 1);
                    nk_spacing(ctx, 1);
                    for (int k = 0; k < 3; k++) {                 /* D0 D1 PC, then 8 nibbles there */
                        char at[12];
                        dbg_hex(k == 0 ? v.rm[0] : k == 1 ? v.rm[1] : v.code, 8, at);
                        nk_layout_row_begin(ctx, NK_STATIC, DBG_RH, 3);
                        dbg_regline(&v, 9 + k, on);
                        nk_layout_row_push(ctx, 11 * cw);
                        dbg_text(v.ok ? at : "", DBG_DIM);
                        nk_layout_row_end(ctx);
                    }
                    nk_layout_row_dynamic(ctx, 3, 1);
                    nk_spacing(ctx, 1);
                    nk_layout_row_begin(ctx, NK_STATIC, DBG_RH, 8);   /* P ST, then CY Mode: a click toggles */
                    dbg_regline(&v, 12, on);
                    dbg_regline(&v, 13, on);
                    for (int k = 0; k < 2; k++) {
                        int is = k ? g->dec : g->cy, was = k ? dw.old.dec : dw.old.cy;
                        nk_layout_row_push(ctx, (k ? 5 : 3) * cw + 2);
                        nk_label(ctx, k ? "Mode=" : "CY=", NK_TEXT_LEFT);
                        nk_layout_row_push(ctx, dbg_wcell(1));
                        if (dbg_click_text(k ? (is ? "D" : "H") : (is ? "1" : "0"),
                                           dw.views > 1 && is != was ? DBG_CHG : ctx->style.text.color, on)) {
                            nl_regs_t n = *g;
                            if (k)
                                n.dec = !n.dec;
                            else
                                n.cy = !n.cy;
                            dbg_setregs(&n);
                        }
                    }
                    nk_layout_row_end(ctx);
                    /* MP SR shown (code can't set them), SB XM: a click toggles (the engine loads both) */
                    unsigned hd = dw.views > 1 ? (g->hst ^ dw.old.hst) & 15 : 0;
                    snprintf(t, sizeof t, "MP=%d SR=%d", g->hst >> 3 & 1, g->hst >> 2 & 1);
                    nk_layout_row_begin(ctx, NK_STATIC, DBG_RH, 5);
                    nk_layout_row_push(ctx, 12 * cw);
                    dbg_textm(t, ctx->style.text.color, (hd >> 3 & 1) << 3 | (hd >> 2 & 1) << 8);
                    for (int k = 0; k < 2; k++) {
                        unsigned bit = k ? 1 : 2;   /* SB, XM */
                        nk_layout_row_push(ctx, 3 * cw + 2);
                        nk_label(ctx, k ? "XM=" : "SB=", NK_TEXT_LEFT);
                        nk_layout_row_push(ctx, dbg_wcell(1));
                        if (dbg_click_text(g->hst & bit ? "1" : "0", hd & bit ? DBG_CHG : ctx->style.text.color, on)) {
                            nl_regs_t n = *g;
                            n.hst ^= bit;
                            dbg_setregs(&n);
                        }
                    }
                    nk_layout_row_end(ctx);
                    if (v.cycon) {          /* Cycles on: the last operation's and the total (quarter cycles counted) */
                        dbg_cycline(v.cyclast, v.cyc, v.cycpart, t, sizeof t);
                        nk_layout_row_begin(ctx, NK_STATIC, DBG_RH, 1);
                        nk_layout_row_push(ctx, rw - 20);
                        dbg_text(t, ctx->style.text.color);     /* (always grows: never red) */
                        nk_layout_row_end(ctx);
                    }
                }
                nk_group_end(ctx);
            }

            /* ---- RSTK: names; a click edits a level, right click: push / pop there */
            nk_layout_row_dynamic(ctx, rc.h - rh - sp, 1);
            if (nk_group_begin(ctx, v.live && v.rmode ? "Return stack (RPL)" : "Stack (RSTK)",
                               NK_WINDOW_BORDER | NK_WINDOW_TITLE)) {
                float half = (rw - 40) / 2, nw = half - 2 * cw - 2 - dbg_wcell(5) - 16;
                if (v.live && v.rmode) {    /* RPL: RSTK | LAMS | LOOPS (the worker reads what is shown) */
                    static const char *tn[3] = { "RSTK", "LAMS", "LOOPS" };
                    nk_layout_row_begin(ctx, NK_STATIC, 20, 4);
                    for (int k = 0; k < 3; k++) {
                        int act = v.env == k;
                        if (act) {
                            nk_style_push_style_item(ctx, &ctx->style.button.normal,
                                                     nk_style_item_color(pal[C_CURBG]));
                            nk_style_push_color(ctx, &ctx->style.button.text_normal, pal[C_CUR]);
                        }
                        nk_layout_row_push(ctx, 50);
                        static const char *tt[3] = { "the RPL return stack", "the local variables (1GETLAM first)",
                                                     "the running DO loops" };
                        if (btnt(tn[k], 1, tt[k]) && !act && ok)
                            dbg_lreq(DBG_ENV, k);           /* the worker reads it with a new view */
                        if (act) {
                            nk_style_pop_color(ctx);
                            nk_style_pop_style_item(ctx);
                        }
                    }
                    nk_layout_row_push(ctx, 70);    /* SDB's shifted LAMS / LOOPS: the first one */
                    if (v.env && btn("To stack", ok && v.ok && !v.rbad && !v.rfin && !v.rerr &&
                                     (v.env == 1 ? v.nlam : v.nloop) > 0))
                        dbg_lreq(DBG_DUMP, v.env);
                    nk_layout_row_end(ctx);
                }
                if (v.live && v.ok && v.rmode && v.env == 1) {     /* LAMS: frame.n name = value */
                    int fr = 0, n = 0, hid, mine = dbg_lams_mine(&v, &hid);
                    if (!mine) {
                        nk_layout_row_dynamic(ctx, DBG_RH, 1);
                        dbg_text("(no local variables)", DBG_DIM);
                    }
                    for (int i = 0; i < mine; i++) {
                        if (v.lam[i].frame != fr) {
                            fr = v.lam[i].frame, n = 0;
                            dbg_framline(fr, v.lam[i].prot, t, sizeof t);
                            nk_layout_row_dynamic(ctx, DBG_RH, 1);
                            dbg_text(t, DBG_DIM);
                        }
                        n++;
                        dbg_lamline(&v, i, n, t, sizeof t);
                        nk_layout_row_dynamic(ctx, DBG_RH, 1);
                        dbg_text(t, ctx->style.text.color);
                    }
                    if (hid) {                  /* (the debugger's and the caller's frames) */
                        snprintf(t, sizeof t, "(+%d frame%s from before the session)", hid, hid == 1 ? "" : "s");
                        nk_layout_row_dynamic(ctx, DBG_RH, 1);
                        dbg_text(t, DBG_DIM);
                    }
                }
                if (v.live && v.ok && v.rmode && v.env == 2) {     /* LOOPS: index, stop, protection */
                    nk_layout_row_dynamic(ctx, DBG_RH, 1);
                    dbg_text(v.nloop ? "   index   stop   (protection)" : "(no loops)", DBG_DIM);
                    for (int i = 0; i < v.nloop; i++) {
                        dbg_loopline(i + 1, v.loop[i][1], v.loop[i][2], v.loop[i][0], t, sizeof t);
                        nk_layout_row_dynamic(ctx, DBG_RH, 1);
                        dbg_text(t, ctx->style.text.color);
                    }
                }
                for (int i = 0; v.live && v.ok && v.rmode && v.env == 0 && i < 8; i++) {   /* RPL: the streams to go on with */
                    dbg_rsline(i + 1, v.rs[i], t, sizeof t);
                    nk_layout_row_dynamic(ctx, DBG_RH, 1);
                    struct nk_rect lb = nk_widget_bounds(ctx);
                    dbg_text(t, ctx->style.text.color);
                    if (ok && dbl_in(dbg_vis(lb)))
                        dbg_goto(v.rs[i], 1);       /* a double click: that stream in a new view */
                }
                for (int r = 0; v.live && !v.rmode && r < 4; r++) {      /* two columns: 1-4 | 5-8 */
                    struct nk_rect rb[2];
                    nk_layout_row_begin(ctx, NK_STATIC, DBG_RH, 6);
                    for (int c = 0; c < 2; c++) {
                        int i = r + 4 * c;
                        unsigned long o = 0;
                        const char *nm = nl_syms_near(&syms, v.r.rstk[i], 0x400, &o);
                        char val[8];
                        snprintf(val, sizeof val, "%05lX", v.r.rstk[i]);
                        nk_layout_row_push(ctx, 2 * cw + 2);
                        rb[c] = nk_widget_bounds(ctx);
                        rb[c].w = half;
                        rb[c] = dbg_vis(rb[c]);     /* (levels scrolled out: no menu) */
                        snprintf(t, sizeof t, "%d:", i + 1);
                        nk_label_colored(ctx, t, NK_TEXT_LEFT, DBG_DIM);
                        nk_layout_row_push(ctx, dbg_wcell(5));
                        if (dbg_cell(DE_RSTK + i, val, 5, dw.views > 1 ? dbg_nibmask(v.r.rstk[i] ^ dw.old.rstk[i], 5) : 0, ok)) {
                            nl_regs_t g = v.r;
                            g.rstk[i] = strtoul(dw.ebuf, NULL, 16) & 0xFFFFF;
                            dbg_setregs(&g);
                        }
                        nk_layout_row_push(ctx, nw);
                        if (nm)
                            dbg_nameoff(nm, o, t, sizeof t);
                        nk_label_colored(ctx, nm ? t : "", NK_TEXT_LEFT, DBG_NAME);
                    }
                    nk_layout_row_end(ctx);
                    for (int c = 0; c < 2; c++) {
                        int i = r + 4 * c;
                        if (ok && dbl_in(rb[c])) {      /* a double click: the code there in a new view */
                            if (dw.eid == DE_RSTK + i)
                                dw.eid = -1, nk_edit_unfocus(ctx);
                            dbg_goto(v.r.rstk[i], 0);
                        }
                        if (ok && ctx_menu(nk_vec2(170, 64), rb[c])) {
                            nl_regs_t g = v.r;
                            nk_layout_row_dynamic(ctx, 22, 1);
                            if (mitem("Push 00000 here", 1)) {
                                memmove(g.rstk + i + 1, g.rstk + i, (size_t)(7 - i) * sizeof *g.rstk);
                                g.rstk[i] = 0;
                                dbg_setregs(&g);
                            }
                            if (mitem("Pop this level", 1)) {
                                memmove(g.rstk + i, g.rstk + i + 1, (size_t)(7 - i) * sizeof *g.rstk);
                                g.rstk[7] = 0;
                                dbg_setregs(&g);
                            }
                            nk_contextual_end(ctx);
                        }
                    }
                }
                nk_group_end(ctx);
            }
            nk_group_end(ctx);
        }
        nk_layout_row_end(ctx);
        nk_style_pop_vec2(ctx);
        nk_style_pop_vec2(ctx);
        nk_style_pop_font(ctx);
        status_bar(w_busy());           /* the main window's status line: errors seen where one works */
    }
    nk_end(ctx);
}

/* the debugger window with its own right-click menu state (on_menu: a click on a menu item is not
   also one on the code line under it) */
static void debugger_window(int w, int h)
{
    static struct nk_rect mlast;
    struct nk_rect save_now = menu_now, save_last = menu_last;
    menu_now = nk_rect(0, 0, 0, 0), menu_last = mlast;
    debugger_in(w, h);
    mlast = menu_now, menu_now = save_now, menu_last = save_last;
}

/* F7 F8 F9 F5 F6 with the debugger window open; i n o g r s e, Shift+S when it is the active window
   and no field of it is being typed in; 1 = taken */
static int dbg_key(const SDL_Event *e)
{
    if (dw.open && e->type == SDL_EVENT_KEY_DOWN && e->key.key == SDLK_ESCAPE && dw.eid >= 0) {
        dw.eid = -1;                    /* Esc: the edit ends, nothing written */
        return 1;
    }
    if (!dw.open || e->type != SDL_EVENT_KEY_DOWN || (SDL_TextInputActive(win) && dw.eid >= 0))
        return 0;
    SDL_Keycode k = e->key.key;
    SDL_LockMutex(W.mu);
    int rm = W.dbg.live && W.dbg.rmode;
    SDL_UnlockMutex(W.mu);
    int sub = k == SDLK_F7 ? DBG_INTO : k == SDLK_F8 ? DBG_OVER : k == SDLK_F9 ? DBG_OUT :
              k == SDLK_F5 ? DBG_GO : k == SDLK_F6 && (dw.nbp || dw.nro || rm) ? DBG_RUN : 0;
    if (!sub && rm && k == SDLK_S && (e->key.mod & SDL_KMOD_SHIFT) &&
        !(e->key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) &&
        dw.eid < 0 && !dw.typing && !dw.bptyping && gcur == &gw[GW_DBG])
        sub = DBG_SEMI;
    if (!sub && !(e->key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI | SDL_KMOD_SHIFT)) &&
        dw.eid < 0 && !dw.typing && !dw.bptyping && gcur == &gw[GW_DBG])
        sub = k == SDLK_I ? DBG_INTO : k == SDLK_N ? DBG_OVER : k == SDLK_O ? DBG_OUT :
              k == SDLK_G ? DBG_GO : k == SDLK_S && rm ? DBG_SKIP : k == SDLK_E && rm ? DBG_EXEC :
              k == SDLK_R && (dw.nbp || dw.nro || rm) ? DBG_RUN : 0;
    if (!sub)
        return 0;
    SDL_LockMutex(W.mu);
    int ok = W.connected && !W.busy && W.dbg.live;
    SDL_UnlockMutex(W.mu);
    if (ok)
        dbg_req(sub);
    return 1;
}

/* ---- reorder (Hack's ORD as nlord): the visible variables of the current directory ---- */
static struct {
    int open, n, sel;
    hpent_t *e;                 /* a copy of the rows (newest first), in the new order */
    unsigned char *mark;
    const hpent_t *from;        /* the listing it was made from: a new listing closes it */
    char path[64];
} ro;

static void ro_close(void)
{
    free(ro.e);
    free(ro.mark);
    memset(&ro, 0, sizeof ro);
}

/* W.mu held */
static void ro_open(const char *path)
{
    ro_close();
    int n = W.dir_valid ? W.dir.n : 0;
    ro.e = calloc((size_t)n + 1, sizeof *ro.e);
    ro.mark = calloc((size_t)n + 1, 1);
    if (!ro.e || !ro.mark) {
        ro_close();
        return;
    }
    for (int i = 0; i < n; i++)
        if (!W.dir.e[i].hidden && !W.dir.e[i].depth && W.dir.e[i].idlen)
            ro.e[ro.n++] = W.dir.e[i];
    ro.from = W.dir.e;
    ro.sel = -1;
    snprintf(ro.path, sizeof ro.path, "%s", path);
    ro.open = 1;
}

static void ro_swap(int i, int j)
{
    hpent_t t = ro.e[i];
    unsigned char m = ro.mark[i];
    ro.e[i] = ro.e[j];
    ro.e[j] = t;
    ro.mark[i] = ro.mark[j];
    ro.mark[j] = m;
}

/* the selected rows one up (-1) / down (+1), or to the top (-2) / bottom (+2), kept in order */
static void ro_move(int how)
{
    if (how == -1)
        for (int i = 1; i < ro.n; i++) {
            if (ro.mark[i] && !ro.mark[i - 1])
                ro_swap(i, i - 1);
        }
    else if (how == 1)
        for (int i = ro.n - 2; i >= 0; i--) {
            if (ro.mark[i] && !ro.mark[i + 1])
                ro_swap(i, i + 1);
        }
    else
        for (int pass = 0; pass < ro.n; pass++)    /* bubble: stable, n is small */
            ro_move(how / 2);
}

static int ro_cmp(const void *a, const void *b)
{
    return strcasecmp(((const hpent_t *)a)->name, ((const hpent_t *)b)->name);
}

static int ord_movable(const hpent_t *e)    /* VARS shows it, ORDER takes it */
{
    return !e->hidden && !e->depth && e->idlen;
}

/* the current directory's movable rows, in their order (malloc'ed, NULL: no listing); W.mu held */
static hpent_t *ord_now(int *m)
{
    hpent_t *o = W.dir_valid && W.port < 0 ? malloc(sizeof *o * (size_t)(W.dir.n + 1)) : NULL;
    *m = 0;
    for (int i = 0; o && i < W.dir.n; i++)
        if (ord_movable(&W.dir.e[i]))
            o[(*m)++] = W.dir.e[i];
    return o;
}

/* Undo: the orders before the last reorders, each with its directory */
#define UNDMAX 16
static struct { char path[64]; hpent_t *e; int n; } und[UNDMAX];
static int nund;

static void und_clear(void)
{
    while (nund > 0)
        free(und[--nund].e);
}

/* the names to send for order nw (nn rows, a permutation of the movable rows of the current
   listing): the shortest head k with nw[k..] = the old order without nw[0..k-1] (ORDER puts the
   given names first, the others stay in their order). push: the old order onto Undo. 1 = sent */
static int ord_send(const hpent_t *nw, int nn, int push)
{
    int m = 0, k = nn;
    char path[64];
    SDL_LockMutex(W.mu);
    hpent_t *o = ord_now(&m);
    hp_path(path, sizeof path);
    SDL_UnlockMutex(W.mu);
    if (!o)
        return 0;
    int same = m == nn;                 /* the same names (the listing may be newer) */
    for (int i = 0; same && i < m; i++) {
        int f = 0;
        for (int j = 0; j < nn && !f; j++)
            f = !strcmp(nw[j].name, o[i].name);
        same = f;
    }
    if (!same) {
        free(o);
        return 0;
    }
    for (; k > 0; k--) {               /* can nw[k-1..] be the old order's tail? */
        int j = 0, ok = 1;
        for (int i = 0; i < m && ok; i++) {
            int head = 0;
            for (int h = 0; h < k - 1; h++)
                head |= !strcmp(nw[h].name, o[i].name);
            if (head)
                continue;
            ok = j < nn - (k - 1) && !strcmp(nw[k - 1 + j].name, o[i].name);
            j++;
        }
        if (!ok)
            break;
    }
    wreq_t r;
    memset(&r, 0, sizeof r);
    long nd = 0;
    for (int i = 0; i < k; i++)
        nd += 1 + nw[i].idlen;
    if (k == 0 || !(r.data = malloc((size_t)nd))) {    /* k 0: nothing changed */
        free(o);
        return 0;
    }
    r.op = OP_ORD;
    r.flags = dirflags();
    for (int i = 0; i < k; i++) {
        r.data[r.ndata++] = (unsigned char)nw[i].idlen;
        memcpy(r.data + r.ndata, nw[i].id, (size_t)nw[i].idlen);
        r.ndata += nw[i].idlen;
    }
    if (push) {
        if (nund == UNDMAX) {           /* full: the oldest goes */
            free(und[0].e);
            memmove(und, und + 1, sizeof und[0] * (UNDMAX - 1));
            nund--;
        }
        snprintf(und[nund].path, sizeof und[0].path, "%s", path);
        und[nund].e = o, und[nund++].n = m;
    } else
        free(o);
    submit(&r);
    return 1;
}

static void ro_apply(void)
{
    ord_send(ro.e, ro.n, 1);
    ro_close();
}

/* the moved rows, selected again in the listing after the reorder */
static char *resel;
static int nresel;

static void dir_resel(int n)            /* W.mu held */
{
    for (int i = 0; i < n && resel; i++)
        for (int j = 0, p = 0; j < nresel; p += (int)strlen(resel + p) + 1, j++)
            if (ord_movable(&W.dir.e[i]) && !strcmp(W.dir.e[i].name, resel + p)) {
                dirmark[i] = 1;
                if (dirsel < 0)
                    dirsel = i;
            }
    free(resel);
    resel = NULL;
    nresel = 0;
}

/* a drag of row idx (and the other selected ones) dropped before row at (n: at the end) */
static void dir_drop(int idx, int at)
{
    SDL_LockMutex(W.mu);
    int n = W.dir_valid ? (W.dir.n < DIRMAX ? W.dir.n : DIRMAX) : 0, m = 0, k = 0;
    if (idx < 0 || idx >= n || W.port >= 0) {
        SDL_UnlockMutex(W.mu);
        return;
    }
    if (!dirmark[idx]) {                /* dragged an unselected one: only that one */
        memset(dirmark, 0, sizeof dirmark);
        dirmark[idx] = 1;
    }
    hpent_t *o = ord_now(&m), *nw = o ? malloc(sizeof *nw * (size_t)(m + 1)) : NULL;
    int *mv = o ? calloc((size_t)m + 1, sizeof *mv) : NULL, t = -1;
    for (int i = 0, j = 0; nw && mv && i < W.dir.n; i++) {     /* j: movable index of row i */
        if (!ord_movable(&W.dir.e[i]))
            continue;
        mv[j] = i < n && dirmark[i];
        if (t < 0 && i >= at && !mv[j])
            t = j;                      /* the first unmoved movable row at or after the drop */
        j++;
    }
    size_t rl = 0;
    for (int j = 0; nw && mv && j <= m; j++) {
        if (j == (t < 0 ? m : t))      /* the moved ones, in their order, before row t */
            for (int h = 0; h < m; h++)
                if (mv[h])
                    nw[k++] = o[h], rl += strlen(o[h].name) + 1;
        if (j < m && !mv[j])
            nw[k++] = o[j];
    }
    char *rs = nw && mv ? malloc(rl + 1) : NULL;
    int nr = 0;
    for (int h = 0, p = 0; rs && h < m; h++)
        if (mv[h]) {
            strcpy(rs + p, o[h].name);
            p += (int)strlen(o[h].name) + 1;
            nr++;
        }
    SDL_UnlockMutex(W.mu);
    if (nw && mv && ord_send(nw, k, 1)) {
        free(resel);
        resel = rs, nresel = nr, rs = NULL;
    }
    free(rs);
    free(mv);
    free(nw);
    free(o);
}

static int und_ok(void)                 /* W.mu held */
{
    char p[64];
    hp_path(p, sizeof p);
    return nund > 0 && W.connected && !W.busy && W.dir_valid && W.port < 0 && !strcmp(p, und[nund - 1].path);
}

/* the order before the last reorder (rows made since: first, as the newest) */
static void und_run(void)
{
    int m = 0, k = 0;
    SDL_LockMutex(W.mu);
    if (!und_ok()) {
        SDL_UnlockMutex(W.mu);
        return;
    }
    hpent_t *o = ord_now(&m), *nw = o ? malloc(sizeof *nw * (size_t)(m + 1)) : NULL;
    SDL_UnlockMutex(W.mu);
    if (!nw) {
        free(o);
        return;
    }
    const hpent_t *u = und[nund - 1].e;
    int un = und[nund - 1].n;
    for (int i = 0; i < m; i++) {       /* new since the reorder */
        int f = 0;
        for (int j = 0; j < un && !f; j++)
            f = !strcmp(u[j].name, o[i].name);
        if (!f)
            nw[k++] = o[i];
    }
    for (int j = 0; j < un; j++)        /* then the old order of those still there */
        for (int i = 0; i < m; i++)
            if (!strcmp(u[j].name, o[i].name)) {
                nw[k++] = o[i];
                break;
            }
    free(und[--nund].e);
    if (!ord_send(nw, k, 0)) {
        SDL_LockMutex(W.mu);
        snprintf(W.status, sizeof W.status, "Undo reorder: the order is as it was");
        W.status_err = 0;
        SDL_UnlockMutex(W.mu);
    }
    free(nw);
    free(o);
}

static void reorder_window(int w, int h)
{
    SDL_LockMutex(W.mu);
    int stale = !W.dir_valid || W.dir.e != ro.from, ok = W.connected && !W.busy;
    SDL_UnlockMutex(W.mu);
    if (stale && ok) {                  /* a new listing: the rows may be old */
        ro_close();
        return;
    }
    if (nk_begin(ctx, "Reorder", nk_rect(0, 0, (float)w, (float)h), NK_WINDOW_NO_SCROLLBAR)) {
        char t[128], lab[256];
        struct nk_rect cr = nk_window_get_content_region(ctx);
        nk_layout_row_dynamic(ctx, 18, 1);
        snprintf(t, sizeof t, "HOME%s: newest first, as VARS shows it", strcmp(ro.path, "/") ? ro.path : "");
        nk_label(ctx, t, NK_TEXT_LEFT);
        nk_layout_row_dynamic(ctx, cr.h - 18 - 2 * 26 - 5 * ctx->style.window.spacing.y, 1);
        struct nk_rect rgb = nk_widget_bounds(ctx);
        if (nk_group_begin(ctx, "rolist", NK_WINDOW_BORDER)) {
            int hit = 0;
            for (int i = 0; i < ro.n; i++) {
                const hpent_t *e = &ro.e[i];
                nk_bool sel = ro.mark[i];
                snprintf(lab, sizeof lab, "%s%s", e->name, e->prolog == 0x02A96 ? "/" : "");
                nk_layout_row_begin(ctx, NK_DYNAMIC, 20, 2);
                nk_layout_row_push(ctx, 0.6f);
                if (nk_widget_is_mouse_clicked(ctx, NK_BUTTON_LEFT))
                    sel_click(ro.mark, ro.n, i, &ro.sel), hit = 1;
                nk_selectable_label(ctx, lab, NK_TEXT_LEFT, &sel);
                nk_layout_row_push(ctx, 0.38f);
                nk_label_colored(ctx, hp_typename(e->prolog), NK_TEXT_LEFT, pal[C_DIM]);
                nk_layout_row_end(ctx);
            }
            const struct nk_mouse_button *mb = &ctx->input.mouse.buttons[NK_BUTTON_LEFT];
            if (!hit && mb->clicked && !mb->down &&         /* a click on the empty part: none */
                NK_INBOX(mb->clicked_pos.x, mb->clicked_pos.y, rgb.x, rgb.y, rgb.w - 16, rgb.h) &&
                !(SDL_GetModState() & (SDL_KMOD_GUI | SDL_KMOD_CTRL | SDL_KMOD_SHIFT)))
                memset(ro.mark, 0, (size_t)ro.n), ro.sel = -1;
            nk_group_end(ctx);
        }
        int any = 0;
        for (int i = 0; i < ro.n; i++)
            any |= ro.mark[i];
        nk_layout_row_dynamic(ctx, 26, 5);
        if (btn("Top", any))
            ro_move(-2);
        if (btn("Up", any))
            ro_move(-1);
        if (btn("Down", any))
            ro_move(1);
        if (btn("Bottom", any))
            ro_move(2);
        if (btn("Sort A-Z", ro.n > 1)) {
            qsort(ro.e, (size_t)ro.n, sizeof *ro.e, ro_cmp);
            memset(ro.mark, 0, (size_t)ro.n);
        }
        nk_layout_row_dynamic(ctx, 26, 2);
        if (btn("Apply", ok))
            ro_apply();
        else if (nk_button_label(ctx, "Cancel"))
            ro_close();
    }
    nk_end(ctx);
}

/* test op reorder:N1,N2,..: those first (in the window, as by Top), then Apply; in frame */
static char ro_test[512];

static void ro_testrun(void)
{
    SDL_LockMutex(W.mu);
    int ready = !W.busy && W.dir_valid && W.port < 0;
    if (ready)
        ro_open("test");
    SDL_UnlockMutex(W.mu);
    if (!ready || !ro.open)
        return;
    if (ro_test[0] == '!') {            /* reorder:! only opens it (screenshots) */
        ro.mark[1] = ro.mark[2] = 1;
        ro_test[0] = 0;
        return;
    }
    char *save, *list = strdup(ro_test);
    int at = 0;
    for (char *nm = strtok_r(list, ",", &save); nm; nm = strtok_r(NULL, ",", &save))
        for (int i = at; i < ro.n; i++)
            if (!strcmp(ro.e[i].name, nm)) {
                for (int j = i; j > at; j--)
                    ro_swap(j, j - 1);
                at++;
                break;
            }
    free(list);
    ro_test[0] = 0;
    ro_apply();
}

/* the arrow keys in the reorder window: the selection moves; with Alt/Option the rows move */
static void ro_key(int up, int alt)
{
    if (alt) {
        ro_move(up ? -1 : 1);
        return;
    }
    int k = ro.sel < 0 ? 0 : ro.sel + (up ? -1 : 1);
    if (k >= 0 && k < ro.n) {
        memset(ro.mark, 0, (size_t)ro.n);
        ro.mark[k] = 1;
        ro.sel = k;
    }
}

static void frame(int w, int h)
{
    int connected, busy;
    if (syms_pending)
        syms_reload();
    SDL_LockMutex(W.mu);
    connected = W.connected;
    busy = W.busy;
    int wm = W.hp.wmodel;
    SDL_UnlockMutex(W.mu);
    if (connected && wm && wm != syms_model) {      /* another model: its entry names */
        syms_model = wm;
        syms_reload();
    }
    if (rs.open && rs.quiet && rs.auto_go && rs.ask < 0) {   /* a restore from the Backups window */
        SDL_LockMutex(W.mu);
        int ready = W.tree_valid && W.ports_valid;
        SDL_UnlockMutex(W.mu);
        if (!connected)
            restore_close();
        else if (ready && !busy && !w_busy())
            restore_plan();
    }
    {                                   /* Back up again took another calculator (its contents): remembered */
        static int seen;
        char used[64] = "";
        SDL_LockMutex(W.mu);
        if (W.bk_used_seq != seen)
            seen = W.bk_used_seq, snprintf(used, sizeof used, "%s", W.bk_used);
        SDL_UnlockMutex(W.mu);
        if (used[0])
            calc_set(used);
    }
    {                                   /* Settings: ask for a backup at connect, once the first listing is in */
        static int was, due;
        if (connected && !was && bkask)
            due = 1;
        if (!connected)
            due = 0, und_clear();       /* another HP may come: no Undo */
        was = connected;
        if (due && !busy && !bk.open && !w_busy()) {
            due = 0;
            backup_open(-1, 1);         /* the choice of last time */
        }
    }
    if (!arm_menu)                      /* menu closed: armed items disarm */
        trash_arm = purge_arm = 0;
    arm_menu = 0;
    menu_last = menu_now;
    menu_now = nk_rect(0, 0, 0, 0);
    /* BACKGROUND: stays interactive under the preview window (which follows its selection) */
    if (nk_begin(ctx, "main", nk_rect(0, 0, (float)w, (float)h), NK_WINDOW_NO_SCROLLBAR | NK_WINDOW_BACKGROUND)) {
        nk_menubar_begin(ctx);              /* the menu bar: its own window on top (menu_window) */
        nk_layout_row_dynamic(ctx, 24, 1);
        menu_rect = nk_widget_bounds(ctx);  /* (no nk_spacing: on a 1-column row it adds a row) */
        nk_menubar_end(ctx);
        float ph = (float)h - 24 - 22 - 8 * 2 - 4;
        nk_layout_row_dynamic(ctx, ph, 2);
        rect_pc = nk_widget_bounds(ctx);
        pc_pane(ph);
        rect_hp = nk_widget_bounds(ctx);
        hp_pane(ph);
        status_bar(busy);
    }
    nk_end(ctx);
    menu_window(connected);
    pc_crumb_window();
    crumb_window(connected, busy);      /* under the pill: its drop-down and tooltips cover the crumbs */
    conn_window(connected, busy);
    dl_pump();
    if (pv_test_level || pv_test_var[0] || pv_test_port >= 0)
        pv_test();
    if (ro_test[0])
        ro_testrun();
    drag_update();
    nk_sdl_update_TextInput(ctx);
    SDL_LockMutex(W.mu);                /* copy: the worker's text to the clipboard (UI thread) */
    if (W.clip) {
        SDL_SetClipboardText(W.clip);
        free(W.clip);
        W.clip = NULL;
    }
    SDL_UnlockMutex(W.mu);
}


/* a file without an HP header (askstr): upload it as a string? Its own window (closing it = Cancel) */
static void ask_window(int w, int h)
{
    const char *b = strrchr(askstr, '/');
    char q[400];
    if (!askstr[0])
        return;
    snprintf(q, sizeof q, "%s has no HP header.", b ? b + 1 : askstr);
    if (!nk_begin(ctx, "ask", nk_rect(0, 0, (float)w, (float)h), NK_WINDOW_NO_SCROLLBAR)) {
        nk_end(ctx);
        return;
    }
    nk_layout_row_dynamic(ctx, 22, 1);
    nk_label(ctx, q, NK_TEXT_LEFT);
    nk_label(ctx, "Upload it as a string?", NK_TEXT_LEFT);
    nk_layout_row_dynamic(ctx, 26, 2);
    if (nk_button_label(ctx, "As string")) {
        upload_as(askstr, 1);
        askstr[0] = 0;
    }
    if (nk_button_label(ctx, "Cancel"))
        askstr[0] = 0;
    nk_end(ctx);
}

/* ---- Settings (File > Settings, Cmd+,): tabs; the values are applied and saved by OK ---- */

static struct {                         /* the values being edited: applied by OK only */
    char dir[sizeof bkdir], ent[sizeof entfile];
    int ask, keep, theme, stk, copied, tab;
    int srvquit, pchidden, upstr, dlnoext, memlines;
} setv;
static char setchosen[PATH_MAX];        /* Choose ...: the dialog's answer (any thread) */
static SDL_AtomicInt setchose;          /* 1 backup folder, 2 entries file chosen */

static void SDLCALL set_chose(void *u, const char *const *fl, int filter)
{
    (void)filter;
    if (fl && fl[0]) {
        snprintf(setchosen, sizeof setchosen, "%s", fl[0]);
        SDL_SetAtomicInt(&setchose, (int)(intptr_t)u);
    }
}

/* a label, then the rest of the row: n option buttons; returns the chosen one */
static int set_opts(const char *lab, const char *const *o, int n, int cur)
{
    nk_layout_row_begin(ctx, NK_DYNAMIC, 22, n + 1);
    nk_layout_row_push(ctx, 0.34f);
    nk_label(ctx, lab, NK_TEXT_LEFT);
    for (int i = 0; i < n; i++) {
        nk_layout_row_push(ctx, 0.66f / (float)n);
        if (nk_option_label(ctx, o[i], cur == i))
            cur = i;
    }
    nk_layout_row_end(ctx);
    return cur;
}

static int set_check(const char *lab, int v)
{
    nk_layout_row_dynamic(ctx, 22, 1);
    nk_bool b = v != 0;
    nk_checkbox_label(ctx, lab, &b);
    return b;
}

static void set_note(const char *t)
{
    nk_layout_row_dynamic(ctx, 20, 1);
    nk_label_colored(ctx, t, NK_TEXT_LEFT, pal[C_DIM]);
}

static void set_window(int w, int h)
{
    if (!setv.copied) {                 /* opened: edit a copy */
        snprintf(setv.dir, sizeof setv.dir, "%s", bkdir);
        snprintf(setv.ent, sizeof setv.ent, "%s", entfile);
        setv.ask = bkask;
        setv.keep = bkkeep;
        setv.theme = theme_mode;
        setv.stk = stkstart;
        setv.srvquit = srvquit;
        setv.pchidden = pchidden;
        setv.upstr = upstr;
        setv.dlnoext = dlnoext;
        setv.memlines = memlines;
        setv.copied = 1;
    }
    int ch = SDL_GetAtomicInt(&setchose);
    if (ch) {
        SDL_SetAtomicInt(&setchose, 0);
        snprintf(ch == 1 ? setv.dir : setv.ent, sizeof setv.dir, "%s", setchosen);
    }
    if (!nk_begin(ctx, "settings", nk_rect(0, 0, (float)w, (float)h), NK_WINDOW_NO_SCROLLBAR)) {
        nk_end(ctx);
        return;
    }
    static const char *const tabn[] = { "Appearance", "Connection", "Backup", "Files", "Debugger" };
    nk_layout_row_dynamic(ctx, 24, 5);
    for (int i = 0; i < 5; i++) {
        nk_bool sel = setv.tab == i;
        if (nk_selectable_label(ctx, tabn[i], NK_TEXT_CENTERED, &sel))
            setv.tab = i;
    }
    nk_layout_row_dynamic(ctx, 1, 1);
    nk_rule_horizontal(ctx, pal[C_DIM], nk_false);
    nk_flags ev = 0;
    float bh = 28 + ctx->style.window.padding.y * 2 + ctx->style.window.spacing.y;
    nk_layout_row_dynamic(ctx, (float)h - bh - nk_widget_bounds(ctx).y - 4, 1);
    if (nk_group_begin(ctx, "settab", NK_WINDOW_NO_SCROLLBAR)) {
        switch (setv.tab) {
        case 0: {
            static const char *const thn[] = { "Auto", "Light", "Dark" };
            setv.theme = set_opts("Theme", thn, 3, setv.theme);
            set_note("Auto follows the system's light or dark mode.");
            setv.stk = set_check("Open the stack window at start", setv.stk);
            break;
        }
        case 1: {
            static const char *const qn[] = { "Leave it running", "Quit it" };
            setv.srvquit = set_opts("When NibLink quits", qn, 2, setv.srvquit);
            set_note(setv.srvquit ? "NIBLINK on the HP ends (Q): the HP is back at its stack."
                                  : "NIBLINK stays in server mode: the next Connect is at once.");
            break;
        }
        case 2:
            nk_layout_row_dynamic(ctx, 22, 1);
            nk_label(ctx, "Backup folder (any disk; made at the first backup):", NK_TEXT_LEFT);
            nk_layout_row_begin(ctx, NK_DYNAMIC, 26, 2);
            nk_layout_row_push(ctx, 0.78f);
            {                           /* not in use: the path's end shown (~, "..."); a click edits the whole */
                static int dired;
                if (dired) {
                    ev = nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, setv.dir,
                                                        sizeof setv.dir, nk_filter_default);
                    if (ev & NK_EDIT_DEACTIVATED)
                        dired = 0;
                } else {
                    char sh[PATH_MAX + 8];
                    const struct nk_user_font *f = ctx->style.font;
                    float fw = nk_widget_width(ctx) - 2 * ctx->style.edit.padding.x - 2 * ctx->style.edit.border - 4;
                    snprintf(sh, sizeof sh, "%s", path_fit(setv.dir, fw, f));
                    if (nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD, sh, sizeof sh, nk_filter_default) &
                        NK_EDIT_ACTIVATED) {
                        dired = 1;
                        ctx->current->edit.cursor = (int)strlen(setv.dir);   /* typing goes on at the end */
                    }
                }
            }
            nk_layout_row_push(ctx, 0.22f);
            if (nk_button_label(ctx, "Choose ..."))
                SDL_ShowOpenFolderDialog(set_chose, (void *)(intptr_t)1, gw[GW_SET].win, setv.dir, false);
            nk_layout_row_end(ctx);
            setv.ask = set_check("Ask for a backup at every connect", setv.ask);
            nk_layout_row_begin(ctx, NK_DYNAMIC, 24, 2);
            nk_layout_row_push(ctx, 0.62f);
            nk_label(ctx, setv.keep ? "Keep the newest backups per calculator:" : "Keep every backup (0) or the newest:",
                     NK_TEXT_LEFT);
            nk_layout_row_push(ctx, 0.38f);
            nk_property_int(ctx, "#", 0, &setv.keep, 999, 1, 1);
            nk_layout_row_end(ctx);
            break;
        case 3: {
            setv.pchidden = set_check("Show hidden PC files (names starting with a dot)", setv.pchidden);
            static const char *const un[] = { "Ask", "As a string" };
            setv.upstr = set_opts("A file without HP header", un, 2, setv.upstr);
            static const char *const dn[] = { "NAME.hp", "NAME" };
            setv.dlnoext = set_opts("Downloads are saved as", dn, 2, setv.dlnoext);
            set_note("(Download as text: always NAME.txt)");
            break;
        }
        default: {
            static const char *const mn[] = { "4", "8", "16", "32" };
            int mi = setv.memlines == 32 ? 3 : setv.memlines == 16 ? 2 : setv.memlines == 8 ? 1 : 0;
            mi = set_opts("Lines of a new memory view", mn, 4, mi);
            setv.memlines = 4 << mi;
            set_note("The Views list's + adds a view with that many lines (each can be changed there).");
            nk_layout_row_dynamic(ctx, 22, 1);
            nk_label(ctx, "Own entries file (names for addresses; empty = none):", NK_TEXT_LEFT);
            nk_layout_row_begin(ctx, NK_DYNAMIC, 26, 2);
            nk_layout_row_push(ctx, 0.78f);
            ev = nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, setv.ent, sizeof setv.ent,
                                                nk_filter_default);
            nk_layout_row_push(ctx, 0.22f);
            if (nk_button_label(ctx, "Choose ..."))
                SDL_ShowOpenFileDialog(set_chose, (void *)(intptr_t)2, gw[GW_SET].win, NULL, 0,
                                       setv.ent[0] ? setv.ent : NULL, false);
            nk_layout_row_end(ctx);
            char t[64];
            snprintf(t, sizeof t, "%d names loaded, %d of them own", syms.n, nsyms_user);
            set_note(t);
            break;
        }
        }
        nk_group_end(ctx);
    }
    nk_layout_row_dynamic(ctx, 28, 2);
    int okb = btn("OK", setv.dir[0] != 0) || ((ev & NK_EDIT_COMMITED) && setv.dir[0]);
    if (nk_button_label(ctx, "Cancel"))
        set_open = setv.copied = 0;
    if (okb) {
        snprintf(bkdir, sizeof bkdir, "%s", setv.dir);
        bkask = setv.ask;
        bkkeep = setv.keep;
        stkstart = setv.stk;
        srvquit = setv.srvquit;
        upstr = setv.upstr;
        dlnoext = setv.dlnoext;
        if (pchidden != setv.pchidden) {
            pchidden = setv.pchidden;
            pc_scan(pcdir);
        }
        memlines = setv.memlines;
        if (strcmp(entfile, setv.ent)) {
            snprintf(entfile, sizeof entfile, "%s", setv.ent);
            syms_reload();
        }
        if (theme_mode != setv.theme) {
            theme_mode = setv.theme;
            theme_apply();
        }
        if (!prefs_frozen)
            prefs_save();
        set_open = setv.copied = 0;
    }
    nk_end(ctx);
}

/* ---- Backups (HP > Backups ...): the backup folder's backups, a state or one entry back ---- */
static struct {
    int open;
    bsman_t *m;             /* every manifest, bs_list order (names sorted, newest first) */
    int nm, sel, ent;       /* selected backup, entry (-1 none) */
    int ver[512][2];        /* versions of the selected entry: (manifest, entry), newest first */
    int nver;
    int del;                /* Delete pressed: asking (1 this backup, 2 all of its calculator) */
    int sel2;               /* Cmd/Ctrl-click: the backup compared with sel (-1 none) */
    struct hsd { int man, ent, st; } *d;    /* the comparison: rows (st 0 same, 1 changed, 2 new, 3 gone) */
    int nd, donly;          /* donly: only the differences */
    unsigned char *tick;    /* the entries of backup tick_of ticked for Restore */
    int tick_of, keepold;   /* keepold: what is on the HP stays (else replaced) */
} hs;

static void hist_free(void)
{
    free(hs.tick);
    hs.tick = NULL;
    hs.tick_of = -1;
    free(hs.d);
    hs.d = NULL;
    hs.nd = 0;
    hs.sel2 = -1;
    for (int i = 0; i < hs.nm; i++)
        bs_free(&hs.m[i]);
    free(hs.m);
    hs.m = NULL;
    hs.nm = hs.nver = 0;
    hs.sel = 0;
    hs.ent = -1;
}

static void hist_load(void)
{
    bslist_t l;
    char msg[NL_MSGLEN];
    hist_free();
    if (bs_list(bkdir, &l, msg)) {
        snprintf(W.status, sizeof W.status, "backups: %s", msg);
        W.status_err = 1;
        return;
    }
    if (l.n && (hs.m = calloc((size_t)l.n, sizeof *hs.m)))
        for (int i = 0; i < l.n; i++)
            if (!bs_read(l.b[i].path, &hs.m[hs.nm], msg))
                hs.nm++;
    bs_list_free(&l);
}

/* the versions of entry hs.ent of backup hs.sel: the backups of that calculator holding it, one
   row per change (content key; a directory: size + CRC) */
static void hist_versions(void)
{
    char p[4096], q[4096];
    const bsman_t *m = &hs.m[hs.sel];
    hs.nver = 0;
    if (hs.ent < 0)
        return;
    bs_path(m, hs.ent, p, sizeof p);
    int found[512][2], nf = 0;
    for (int j = 0; j < hs.nm && nf < 512; j++) {           /* newest first */
        if (strcmp(hs.m[j].name, m->name))
            continue;
        for (int i = 0; i < hs.m[j].n; i++) {
            bs_path(&hs.m[j], i, q, sizeof q);
            if (!strcmp(p, q)) {
                found[nf][0] = j, found[nf++][1] = i;
                break;
            }
        }
    }
    for (int k = nf - 1; k >= 0; k--) {                     /* oldest first: keep the first of each content */
        const bsent_t *e = &hs.m[found[k][0]].e[found[k][1]];
        if (hs.nver) {
            const bsent_t *f = &hs.m[hs.ver[hs.nver - 1][0]].e[hs.ver[hs.nver - 1][1]];
            if (e->kind == BS_DIR ? e->size == f->size && e->crc == f->crc : !strcmp(e->key, f->key))
                continue;
        }
        hs.ver[hs.nver][0] = found[k][0], hs.ver[hs.nver++][1] = found[k][1];
    }
    for (int a = 0, b = hs.nver - 1; a < b; a++, b--) {     /* newest first */
        int t0 = hs.ver[a][0], t1 = hs.ver[a][1];
        hs.ver[a][0] = hs.ver[b][0], hs.ver[a][1] = hs.ver[b][1];
        hs.ver[b][0] = t0, hs.ver[b][1] = t1;
    }
}

/* the comparison of backups hs.sel and hs.sel2: the newer one's entries in order (changed, new),
   then those only the older one has (gone); same path = same entry, same content key (a
   directory: size and CRC) = unchanged */
typedef struct { char *p; int i; } hsp_t;
static int hsp_cmp(const void *a, const void *b)
{
    return strcmp(((const hsp_t *)a)->p, ((const hsp_t *)b)->p);
}

static void hist_diff(void)
{
    free(hs.d);
    hs.d = NULL;
    hs.nd = 0;
    if (hs.sel2 < 0 || hs.sel2 >= hs.nm || hs.sel >= hs.nm)
        return;
    int a = hs.sel, b = hs.sel2;
    if (strcmp(hs.m[a].date, hs.m[b].date) > 0)
        a = hs.sel2, b = hs.sel;        /* a = older, b = newer */
    const bsman_t *o = &hs.m[a], *n = &hs.m[b];
    hsp_t *po = calloc((size_t)o->n + 1, sizeof *po), *pn = calloc((size_t)n->n + 1, sizeof *pn);
    char *seen = calloc((size_t)o->n + 1, 1);
    hs.d = calloc((size_t)(o->n + n->n) + 1, sizeof *hs.d);
    if (!po || !pn || !seen || !hs.d)
        goto out;
    char p[4096];
    for (int i = 0; i < o->n; i++) {
        bs_path(o, i, p, sizeof p);
        po[i].p = strdup(p), po[i].i = i;
    }
    qsort(po, (size_t)o->n, sizeof *po, hsp_cmp);
    for (int i = 0; i < n->n; i++) {
        const bsent_t *e = &n->e[i];
        bs_path(n, i, p, sizeof p);
        hsp_t k = { p, 0 }, *f = o->n ? bsearch(&k, po, (size_t)o->n, sizeof *po, hsp_cmp) : NULL;
        int st = 2;
        if (f) {
            const bsent_t *x = &o->e[f->i];
            seen[f->i] = 1;
            st = (e->kind == BS_DIR ? e->size == x->size && e->crc == x->crc : !strcmp(e->key, x->key)) ? 0 : 1;
        }
        hs.d[hs.nd].man = b, hs.d[hs.nd].ent = i, hs.d[hs.nd++].st = st;
    }
    for (int i = 0; i < o->n; i++)
        if (!seen[i])
            hs.d[hs.nd].man = a, hs.d[hs.nd].ent = i, hs.d[hs.nd++].st = 3;
out:
    for (int i = 0; po && i < o->n; i++)
        free(po[i].p);
    free(po);
    free(pn);
    free(seen);
}

static void hist_open(void)
{
    hs.keepold = 1;                     /* keep what is on the HP: the quick default (user) */
    hist_load();
    hs.open = 1;
}

/* the selected backup as a .zip: tmp 1 = for Restore (a fixed file in the temp folder) */
static int hist_zip(int tmp, char *path, size_t max)
{
    char msg[NL_MSGLEN];
    const bsman_t *m = &hs.m[hs.sel];
    if (tmp) {
        const char *t = getenv("TMPDIR");
#ifdef _WIN32
        if (!t)
            t = getenv("TEMP");
#endif
        snprintf(path, max, "%s/niblink-restore.zip", t && *t ? t : "/tmp");
        remove(path);
    } else {
        char d[20];
        snprintf(d, sizeof d, "%s", m->date);
        for (char *c = d; *c; c++)
            if (*c == ':' || *c == ' ')
                *c = *c == ':' ? '-' : '_';
        snprintf(path, max, "%s/%s_%s.zip", pcdir, m->name, d);
        for (char *c = path + strlen(pcdir) + 1; *c; c++)
            if (strchr("/\\:*?\"<>| ", *c))
                *c = '_';
    }
    if (bs_export(bkdir, m, path, msg)) {
        snprintf(W.status, sizeof W.status, "backup %s %s: %s", m->name, m->date, msg);
        W.status_err = 1;
        return -1;
    }
    return 0;
}

/* entry hs.ent of backup hs.sel as an HP file in the PC folder (NAME.hp, a port object by its file) */
static void hist_save(void)
{
    char msg[NL_MSGLEN], nm[300], path[PATH_MAX + 320];
    const bsman_t *m = &hs.m[hs.sel];
    const bsent_t *e = &m->e[hs.ent];
    uint8_t *o;
    long n;
    struct stat st;
    if (e->kind == BS_LIB || e->kind == BS_BAK) {
        const char *f = strchr(e->file, '/');
        snprintf(nm, sizeof nm, "%s", f ? f + 1 : e->file);
    } else
        snprintf(nm, sizeof nm, "%s%s", e->idlen ? e->name : "hidden", dlnoext ? "" : ".hp");
    for (char *c = nm; *c; c++)
        if (*c == '/' || *c == '\\' || (*c == '.' && c == nm))
            *c = '_';
    snprintf(path, sizeof path, "%s/%s", pcdir, nm);
    if (!stat(path, &st)) {
        snprintf(W.status, sizeof W.status, "%s exists in the PC folder: rename or move it first", nm);
        W.status_err = 1;
        return;
    }
    if (bs_object(bkdir, m, hs.ent, &o, &n, msg) || nl_write_hpfile(path, o, n, bs_modelc(m), msg)) {
        snprintf(W.status, sizeof W.status, "%s: %s", nm, msg);
        W.status_err = 1;
        return;
    }
    free(o);
    snprintf(W.status, sizeof W.status, "%s saved from the backup of %s", nm, m->date);
    W.status_err = 0;
    pc_scan(pcdir);
}

/* tick / untick entry i of the selected backup: a directory with what is in it; ticking an
   entry ticks its directories (they are needed to hold it) */
static void hist_tick(int i, int on)
{
    const bsman_t *m = &hs.m[hs.sel];
    hs.tick[i] = (unsigned char)on;
    if (m->e[i].kind == BS_VAR || m->e[i].kind == BS_DIR) {
        for (int j = i + 1; j < m->n && (m->e[j].kind == BS_VAR || m->e[j].kind == BS_DIR) &&
                            m->e[j].depth > m->e[i].depth; j++)
            hs.tick[j] = (unsigned char)on;
        for (int p = m->e[i].parent; on && p >= 0; p = m->e[p].parent)
            hs.tick[p] = 1;
        int pa = m->e[i].parent;
        if (pa >= 0 && !m->e[pa].idlen && m->e[i].idlen == 8 && !memcmp(m->e[i].id, "UserKeys", 8))
            for (int j = 0; j < m->n; j++)
                if (m->e[j].parent == pa && m->e[j].idlen == 12 && !memcmp(m->e[j].id, "UserKeys.CRC", 12))
                    hs.tick[j] = (unsigned char)on;
    }
}

/* rsvar i is the same entry as bsent k of m (same names from HOME down) */
static int hist_same(const bsman_t *m, int k, int i)
{
    while (k >= 0 && i >= 0) {
        const bsent_t *e = &m->e[k];
        const rsvar_t *v = &rs.s.v[i];
        if (e->idlen != v->idlen || memcmp(e->id, v->id, (size_t)v->idlen) || (e->kind == BS_DIR) != (v->isdir != 0))
            return 0;
        k = e->parent, i = v->parent;
    }
    return k < 0 && i < 0;
}

/* the ticked entries of the selected backup onto the HP: through Restore's machinery without its
   dialog (rs.quiet); what is on the HP replaced, or kept (hs.keepold) */
static void hist_restore_ticked(void)
{
    const bsman_t *m = &hs.m[hs.sel];
    char path[PATH_MAX + 64];
    if (hist_zip(1, path, sizeof path))
        return;
    restore_open(path);
    if (!rs.open)
        return;
    rs.quiet = 1;
    snprintf(rs.name, sizeof rs.name, "%s %s", m->name, m->date);
    memset(rs.vtick, 0, (size_t)rs.s.nv + 1);
    memset(rs.ptick, 0, (size_t)rs.s.np + 1);
    rs.flags = 0;
    rs.home = 0;
    rs.hidden = 1;                      /* (the ticks decide) */
    for (int k = 0; k < m->n; k++) {
        const bsent_t *e = &m->e[k];
        if (!hs.tick[k])
            continue;
        if (e->kind == BS_FLAGS)
            rs.flags = 1;
        else if (e->kind == BS_LIB || e->kind == BS_BAK) {
            for (int j = 0; j < rs.s.np; j++)
                if (!strcmp(rs.s.p[j].file, e->file))
                    rs.ptick[j] = 1;
        } else
            for (int i = 0; i < rs.s.nv; i++)
                if (hist_same(m, k, i)) {
                    rs.home = 1;
                    rs.vtick[i] = 1;
                    for (int p = rs.s.v[i].parent; p >= 0; p = rs.s.v[p].parent)
                        rs.vtick[p] = 1;
                    if (rs_hidname(i, "UserKeys"))  /* its CRC with it */
                        for (int j = 0; j < rs.s.nv; j++)
                            if (rs.s.v[j].parent == rs.s.v[i].parent && rs_hidname(j, "UserKeys.CRC"))
                                rs.vtick[j] = 1;
                }
    }
    rs.auto_go = hs.keepold ? 2 : 1;
    snprintf(W.status, sizeof W.status, "restore from %s: reading the HP's tree ...", rs.name);
    W.status_err = 0;
}

static void hist_window(int w, int h)
{
    char t[600], sz[40];
    if (!nk_begin(ctx, "backups", nk_rect(0, 0, (float)w, (float)h), NK_WINDOW_NO_SCROLLBAR)) {
        nk_end(ctx);
        return;
    }
    SDL_LockMutex(W.mu);
    int ok = W.connected && !W.busy;
    SDL_UnlockMutex(W.mu);
    if (hs.sel >= hs.nm)
        hs.sel = 0, hs.ent = -1, hs.nver = 0;
    nk_layout_row_begin(ctx, NK_DYNAMIC, 24, 2);
    nk_layout_row_push(ctx, 0.85f);
    {
        char tail[96];
        const struct nk_user_font *f = ctx->style.font;
        snprintf(tail, sizeof tail, ": %d backup%s (%s-click a second one: compare)", hs.nm, hs.nm == 1 ? "" : "s", MOD);
        float fw = nk_widget_width(ctx) - 2 * ctx->style.text.padding.x -
                   f->width(f->userdata, f->height, tail, (int)strlen(tail));
        snprintf(t, sizeof t, "%s%s", path_fit(bkdir, fw, f), tail);
    }
    nk_label(ctx, t, NK_TEXT_LEFT);
    nk_layout_row_push(ctx, 0.15f);
    if (nk_button_label(ctx, "Reload"))
        hist_load();
    nk_layout_row_end(ctx);
    float bh = (float)h - 24 - 34 - 34 - 12, vh = hs.ent >= 0 ? 130 : 0;
    nk_layout_row_begin(ctx, NK_DYNAMIC, bh, 2);
    nk_layout_row_push(ctx, 0.36f);
    if (nk_group_begin(ctx, "hsback", NK_WINDOW_BORDER)) {   /* the backups, by calculator */
        for (int i = 0; i < hs.nm; i++) {
            if (!i || strcmp(hs.m[i].name, hs.m[i - 1].name)) {
                nk_layout_row_dynamic(ctx, 20, 1);
                nk_label_colored(ctx, hs.m[i].name, NK_TEXT_LEFT, pal[C_NOTE]);
            }
            nk_layout_row_dynamic(ctx, 20, 1);
            snprintf(t, sizeof t, "  %s%s%s", hs.m[i].date, hs.m[i].home ? "" : " (ports)",
                     hs.m[i].home && !hs.m[i].ports ? " (HOME)" : "");
            nk_bool v = hs.sel == i || hs.sel2 == i;
            if (nk_selectable_label(ctx, t, NK_TEXT_LEFT, &v)) {
                if (SDL_GetModState() & (SDL_KMOD_GUI | SDL_KMOD_CTRL)) {   /* a second one: compare */
                    hs.sel2 = i != hs.sel && hs.sel2 != i ? i : -1;
                    hs.ent = -1, hs.nver = 0;
                    hist_diff();
                } else if (hs.sel != i || hs.sel2 >= 0) {
                    hs.sel = i, hs.sel2 = -1, hs.ent = -1, hs.nver = 0;
                    hist_diff();
                }
            }
        }
        if (!hs.nm) {
            nk_layout_row_dynamic(ctx, 20, 1);
            nk_label(ctx, "No backups yet", NK_TEXT_LEFT);
        }
        nk_group_end(ctx);
    }
    nk_layout_row_push(ctx, 0.64f);
    if (nk_group_begin(ctx, "hsright", NK_WINDOW_NO_SCROLLBAR)) {
        nk_layout_row_dynamic(ctx, bh - vh - (vh ? 8 : 4), 1);
        if (hs.sel2 >= 0 && nk_group_begin(ctx, "hsdiff", NK_WINDOW_BORDER)) {   /* two backups compared */
            int a = hs.sel, b = hs.sel2, nch = 0;
            if (strcmp(hs.m[a].date, hs.m[b].date) > 0)
                a = hs.sel2, b = hs.sel;
            for (int k = 0; k < hs.nd; k++)
                nch += hs.d[k].st != 0;
            nk_layout_row_dynamic(ctx, 20, 2);
            snprintf(t, sizeof t, "%s -> %s: %d difference%s", hs.m[a].date, hs.m[b].date, nch, nch == 1 ? "" : "s");
            nk_label(ctx, t, NK_TEXT_LEFT);
            nk_bool only = hs.donly != 0;
            nk_checkbox_label(ctx, "Only differences", &only);
            hs.donly = only;
            for (int k = 0; k < hs.nd; k++) {
                const struct hsd *d = &hs.d[k];
                const bsent_t *e = &hs.m[d->man].e[d->ent];
                if (hs.donly && !d->st)
                    continue;
                const char *mk = d->st == 2 ? "+ " : d->st == 3 ? "- " : "  ";
                if (e->kind == BS_LIB || e->kind == BS_BAK)
                    snprintf(t, sizeof t, "%s%s", mk, e->file);
                else
                    snprintf(t, sizeof t, "%s%*s%s%s", mk, 2 * e->depth, "", e->kind == BS_FLAGS ? "flags" :
                             e->idlen ? e->name : "(hidden)", e->kind == BS_DIR ? "/" : "");
                struct nk_color c = d->st ? pal[C_ERRTEXT] : pal[C_TEXT];
                nk_layout_row_begin(ctx, NK_DYNAMIC, 20, 3);
                nk_layout_row_push(ctx, 0.55f);
                nk_label_colored(ctx, t, NK_TEXT_LEFT, c);
                nk_layout_row_push(ctx, 0.25f);
                nk_label_colored(ctx, d->st == 1 ? "changed" : d->st == 2 ? "new" : d->st == 3 ? "gone" : "",
                                 NK_TEXT_LEFT, c);
                nk_layout_row_push(ctx, 0.20f);
                nk_label_colored(ctx, fmtsize(e->size, sz, sizeof sz), NK_TEXT_RIGHT, c);
                nk_layout_row_end(ctx);
            }
            nk_group_end(ctx);
        } else if (hs.sel2 < 0 && nk_group_begin(ctx, "hsents", NK_WINDOW_BORDER)) {   /* its contents */
            const bsman_t *m = hs.nm ? &hs.m[hs.sel] : NULL;
            if (m && hs.tick_of != hs.sel) {   /* another backup: nothing ticked */
                free(hs.tick);
                hs.tick = calloc((size_t)m->n + 1, 1);
                hs.tick_of = hs.tick ? hs.sel : -1;
            }
            if (m && m->n) {
                nk_layout_row_dynamic(ctx, 22, 3);
                nk_label(ctx, "Tick what to restore:", NK_TEXT_LEFT);
                if (nk_button_label(ctx, "All") && hs.tick)
                    memset(hs.tick, 1, (size_t)m->n);
                if (nk_button_label(ctx, "None") && hs.tick)
                    memset(hs.tick, 0, (size_t)m->n);
            }
            for (int i = 0; m && i < m->n; i++) {
                const bsent_t *e = &m->e[i];
                int lib = e->kind == BS_LIB || e->kind == BS_BAK;
                int inhid = e->parent >= 0 && !m->e[e->parent].idlen;      /* in HOME's hidden directory */
                if (inhid && e->idlen == 12 && !memcmp(e->id, "UserKeys.CRC", 12))
                    continue;           /* (one item with the user keys) */
                if (lib)
                    snprintf(t, sizeof t, "%s", e->file);
                else
                    snprintf(t, sizeof t, "%*s%s%s", 2 * e->depth, "", e->kind == BS_FLAGS ? "Flags (modes)" :
                             !e->idlen ? "(hidden directory)" :
                             inhid && e->idlen == 8 && !memcmp(e->id, "UserKeys", 8) ? "User keys" :
                             inhid && e->idlen == 6 && !memcmp(e->id, "Alarms", 6) ? "Alarms" : e->name,
                             e->kind == BS_DIR && e->idlen ? "/" : "");
                nk_layout_row_begin(ctx, NK_DYNAMIC, 20, 4);
                nk_layout_row_push(ctx, 0.06f);
                if (hs.tick && hs.tick_of == hs.sel) {
                    nk_bool tk = hs.tick[i] != 0;
                    if (nk_checkbox_label(ctx, "", &tk) && (tk != 0) != (hs.tick[i] != 0))
                        hist_tick(i, tk);
                } else
                    nk_spacing(ctx, 1);
                nk_layout_row_push(ctx, 0.49f);
                nk_bool v = hs.ent == i;
                if (nk_selectable_label(ctx, t, NK_TEXT_LEFT, &v)) {
                    hs.ent = v ? i : -1;
                    hist_versions();
                }
                nk_layout_row_push(ctx, 0.25f);
                nk_label_colored(ctx, lib ? (e->kind == BS_LIB ? "Library" : "Backup") : e->kind == BS_FLAGS ? "Flags" :
                                 hp_typename(e->prolog),
                                 NK_TEXT_LEFT, e->hidden ? pal[C_HIDDEN] : pal[C_TEXT]);
                nk_layout_row_push(ctx, 0.20f);
                nk_label(ctx, fmtsize(e->size, sz, sizeof sz), NK_TEXT_RIGHT);
                nk_layout_row_end(ctx);
            }
            nk_group_end(ctx);
        }
        if (vh) {                                   /* the selected entry's versions */
            nk_layout_row_dynamic(ctx, vh, 1);
            if (nk_group_begin(ctx, "hsver", NK_WINDOW_BORDER | NK_WINDOW_TITLE)) {
                for (int k = 0; k < hs.nver; k++) {
                    const bsman_t *vm = &hs.m[hs.ver[k][0]];
                    const bsent_t *e = &vm->e[hs.ver[k][1]];
                    snprintf(t, sizeof t, "%s   %s%s", vm->date, fmtsize(e->size, sz, sizeof sz),
                             k == hs.nver - 1 ? "   (first backed up)" : "");
                    nk_layout_row_dynamic(ctx, 20, 1);
                    nk_bool v = hs.ver[k][0] == hs.sel;
                    if (nk_selectable_label(ctx, t, NK_TEXT_LEFT, &v) && v) {
                        hs.sel = hs.ver[k][0], hs.ent = hs.ver[k][1];   /* that backup, that entry */
                        hist_versions();
                    }
                }
                nk_group_end(ctx);
            }
        }
        nk_group_end(ctx);
    }
    nk_layout_row_end(ctx);
    int have = hs.nm > 0, nt = 0;
    char path[PATH_MAX + 64];
    for (int i = 0; have && hs.tick && hs.tick_of == hs.sel && i < hs.m[hs.sel].n; i++)
        nt += hs.tick[i];
    nk_layout_row_dynamic(ctx, 28, 2);
    snprintf(t, sizeof t, "Restore the %d ticked", nt);
    if (btnt(t, ok && nt && hs.sel2 < 0, "the ticked entries of this backup back onto the HP (directories with what is ticked in them)"))
        hist_restore_ticked();
    nk_bool keep = hs.keepold != 0;
    nk_checkbox_label(ctx, "keep what is on the HP", &keep);
    hs.keepold = keep;
    if (!hs.del || !have) {             /* Delete: asked in this row (its buttons in place of these) */
        hs.del = 0;
        nk_layout_row_dynamic(ctx, 28, 4);
        if (btnt("Export .zip", have, "this backup as one .zip in the PC folder (as Backup makes it)") &&
            !hist_zip(0, path, sizeof path)) {
            snprintf(W.status, sizeof W.status, "%s written", fbase(path));
            W.status_err = 0;
            pc_scan(pcdir);
        }
        if (btnt("Save to the PC", have && hs.ent >= 0, "the selected entry of this backup as a file in the PC folder"))
            hist_save();
        if (btnt("Delete backup ...", have, "the selected backup; objects no other backup uses go too"))
            hs.del = 1;
        snprintf(t, sizeof t, "Delete %.40s ...", have ? hs.m[hs.sel].name : "calculator");
        if (btnt(t, have, "every backup of this calculator; objects no other backup uses go too"))
            hs.del = 2;
    } else {
        const bsman_t *m = &hs.m[hs.sel];
        char name[sizeof m->name], msg[NL_MSGLEN];
        int n = 0;
        snprintf(name, sizeof name, "%s", m->name);
        for (int i = 0; i < hs.nm; i++)
            n += !strcmp(hs.m[i].name, name);
        nk_layout_row_begin(ctx, NK_DYNAMIC, 28, 3);
        nk_layout_row_push(ctx, 0.6f);
        if (hs.del == 1)
            snprintf(t, sizeof t, "Delete the backup of %s, %s?", m->name, m->date);
        else
            snprintf(t, sizeof t, "Delete all %d backup%s of %s?", n, n == 1 ? "" : "s", name);
        nk_label_colored(ctx, t, NK_TEXT_LEFT, pal[C_NOTE]);
        nk_layout_row_push(ctx, 0.2f);
        int go = nk_button_label(ctx, "Delete");
        nk_layout_row_push(ctx, 0.2f);
        if (nk_button_label(ctx, "Cancel"))
            hs.del = 0;
        nk_layout_row_end(ctx);
        if (go) {
            long nr = 0, r1;
            int bad = 0, done = 0, all = hs.del == 2;
            char date[sizeof m->date], path[sizeof m->path];
            snprintf(date, sizeof date, "%s", m->date);
            hs.del = 0;
            for (int i = 0; i < hs.nm && !bad; i++)     /* (hs.m stays as listed until hist_load) */
                if (all ? !strcmp(hs.m[i].name, name) : i == hs.sel) {
                    snprintf(path, sizeof path, "%s", hs.m[i].path);
                    if (bs_delete(bkdir, path, &r1, msg))
                        bad = 1;
                    else
                        nr += r1, done++;
                }
            if (bad) {
                snprintf(W.status, sizeof W.status, "delete: %s", msg);
                W.status_err = 1;
            } else {
                if (all)
                    snprintf(W.status, sizeof W.status, "%d backup%s of %s deleted, %ld object file%s no longer used",
                             done, done == 1 ? "" : "s", name, nr, nr == 1 ? "" : "s");
                else
                    snprintf(W.status, sizeof W.status, "backup %s %s deleted, %ld object file%s no longer used",
                             name, date, nr, nr == 1 ? "" : "s");
                W.status_err = 0;
            }
            hist_load();
        }
    }
    nk_end(ctx);
}

/* ---- own windows: Preview, Library, Reorder, Debugger, the dialogs, Help; open while their state says so ---- */
static int gw_ontop;                    /* --pos (mouse tests): all windows stay on top */

/* the dialogs: modal over the main window, Esc closes them even in a text field */
static int gw_dialog(int k)
{
    return k == GW_PICK || k == GW_NAME || k == GW_BK || k == GW_RS || k == GW_DL || k == GW_ASK || k == GW_SET ||
           k == GW_KPROMPT || k == GW_KPORT || k == GW_BKW;
}

static int gw_want(int k)
{
    if (k == GW_KPROMPT || k == GW_KPORT || k == GW_BKW) {
        SDL_LockMutex(W.mu);
        int on = k == GW_KPROMPT ? W.kprompt : k == GW_KPORT ? W.kask : W.bkwarn;
        SDL_UnlockMutex(W.mu);
        return on;
    }
    return k == GW_PV ? pv.open : k == GW_LC ? lc.open : k == GW_RO ? ro.open : k == GW_DBG ? dw.open : k == GW_CAP ? cp.open :
           k == GW_PROP ? props.open : k == GW_PICK ? pick.open : k == GW_NAME ? nameask.open : k == GW_BK ? bk.open :
           k == GW_RS ? rs.open && !rs.quiet : k == GW_DL ? dlq.asking : k == GW_ASK ? askstr[0] != 0 : k == GW_HELP ? show_help :
           k == GW_SET ? set_open : k == GW_HIST ? hs.open : k == GW_STK ? stw.open : 0;
}

/* closed by the user (its close button, Esc) */
static void gw_closed(int k)
{
    if (k == GW_PV)
        pv.open = 0;
    else if (k == GW_LC)
        lc.open = 0;
    else if (k == GW_RO)
        ro_close();
    else if (k == GW_DBG)
        dbg_close();
    else if (k == GW_CAP) {
        cp.open = 0;
        SDL_LockMutex(W.mu);
        if (W.cap_listen)
            w_cancel();                 /* closing it stops listening */
        SDL_UnlockMutex(W.mu);
    } else if (k == GW_PROP)
        props.open = 0;
    else if (k == GW_KPROMPT)
        w_cancel();
    else if (k == GW_KPORT)
        kport_cancel();
    else if (k == GW_PICK)
        pick.open = 0;
    else if (k == GW_NAME)
        nameask.open = 0;
    else if (k == GW_BK)
        bk.open = 0;
    else if (k == GW_RS)
        restore_close();                /* nothing sent */
    else if (k == GW_DL)
        memset(&dlq, 0, sizeof dlq);    /* nothing downloaded */
    else if (k == GW_ASK)
        askstr[0] = 0;
    else if (k == GW_HELP)
        show_help = 0;
    else if (k == GW_SET)
        set_open = setv.copied = 0;     /* closed = Cancel */
    else if (k == GW_BKW) {
        SDL_LockMutex(W.mu);
        W.bkwarn = 0;                   /* closed = Cancel */
        SDL_UnlockMutex(W.mu);
    }
    else if (k == GW_HIST) {
        hs.open = 0;
        hist_free();
    }
    else if (k == GW_STK)
        stw_show(0);
}

/* the ports the Backup dialog lists (its height follows them) */
static int bk_np(void)
{
    SDL_LockMutex(W.mu);
    int np = W.ports_valid ? W.ports.np : 0;
    SDL_UnlockMutex(W.mu);
    return np;
}

static void gw_title(int k, char *t, size_t n)
{
    if (k == GW_PV) snprintf(t, n, "Preview");
    else if (k == GW_LC) snprintf(t, n, "Library %03X", lc.lib);
    else if (k == GW_RO) snprintf(t, n, "Reorder");
    else if (k == GW_DBG) snprintf(t, n, "Debugger");
    else if (k == GW_CAP) snprintf(t, n, "Capture");
    else if (k == GW_PROP) snprintf(t, n, "Properties");
    else if (k == GW_KPROMPT) snprintf(t, n, "Start the server");
    else if (k == GW_KPORT) snprintf(t, n, "Install NIBLINK");
    else if (k == GW_PICK) snprintf(t, n, "%s", pick.src == XS_PC ? "Upload" : pick.move ? "Move" : "Copy");
    else if (k == GW_NAME) snprintf(t, n, "%s", nameask.kind == NA_RENAME ? "Rename" : nameask.kind == NA_CRDIR ?
                                    "New directory" : nameask.kind == NA_SAVE ? "Save on the PC" : "Store");
    else if (k == GW_BK) snprintf(t, n, "%s", bk.store ? "Back up" : "Save to a file");
    else if (k == GW_RS) snprintf(t, n, "Restore");
    else if (k == GW_DL) snprintf(t, n, "Download");
    else if (k == GW_ASK) snprintf(t, n, "Upload");
    else if (k == GW_SET) snprintf(t, n, "Settings");
    else if (k == GW_HIST) snprintf(t, n, "Backups");
    else if (k == GW_BKW) snprintf(t, n, "Backup: which calculator?");
    else if (k == GW_STK) snprintf(t, n, "Stack");
    else snprintf(t, n, "%s", show_help == 2 ? "About NibLink" : "NibLink Help");
}

static void gw_open(int k)
{
    gwin_t *g = &gw[k], *m = &gw[GW_MAIN];
    int mx = 0, my = 0, mw = WIN_W, mh = WIN_H;
    SDL_GetWindowPosition(m->win, &mx, &my);
    SDL_GetWindowSize(m->win, &mw, &mh);
    int w, h, x, y;                     /* first time: where it was inside the main window */
    if (k == GW_PV) w = mw / 2, h = mh * 72 / 100, x = mx + mw - w - 16, y = my + 64;
    else if (k == GW_LC) w = 380, h = mh * 7 / 10, x = mx + (mw - w) / 2 + 220, y = my + 70;
    else if (k == GW_RO) w = 460, h = mh - 120, x = mx + (mw - w) / 2, y = my + 60;
    else if (k == GW_DBG) w = 900, h = 720, x = mx + (mw - w) / 2, y = my + 30;
    else if (k == GW_CAP) w = 131 * 4 + 40, h = 64 * 4 + 110, x = mx + mw - w - 30, y = my + 80;
    else if (k == GW_PROP) w = 440, h = 180, x = mx + (mw - w) / 2, y = my + (mh - h) / 2;
    else if (k == GW_KPROMPT) w = 400, h = 190, x = mx + (mw - w) / 2, y = my + (mh - h) / 2;
    else if (k == GW_KPORT) {
        SDL_LockMutex(W.mu);
        int n = W.nkports;
        SDL_UnlockMutex(W.mu);
        w = 420, h = 110 + 22 * n, x = mx + (mw - w) / 2, y = my + (mh - h) / 2;
    }
    else if (k == GW_PICK) w = 460, h = mh - 80, x = mx + (mw - w) / 2, y = my + 40;
    else if (k == GW_NAME) w = 380, h = 106, x = mx + (mw - w) / 2, y = my + (mh - h) / 2;
    else if (k == GW_BK) w = 420, h = bk_height(bk_np()), x = mx + (mw - w) / 2, y = my + (mh - h) / 2;
    else if (k == GW_RS) w = 520, h = mh - 80, x = mx + (mw - w) / 2, y = my + 40;
    else if (k == GW_DL) w = 460, h = 126, x = mx + (mw - w) / 2, y = my + 120;
    else if (k == GW_ASK) w = 420, h = 96, x = mx + (mw - w) / 2, y = my + (mh - h) / 2;
    else if (k == GW_SET) w = 520, h = 270, x = mx + (mw - w) / 2, y = my + 80;
    else if (k == GW_HIST) w = 820, h = mh - 80, x = mx + (mw - w) / 2, y = my + 40;
    else if (k == GW_BKW) w = 460, h = 150, x = mx + (mw - w) / 2, y = my + (mh - h) / 2;
    else if (k == GW_STK) {             /* right of the main window if there is room, else over its right edge */
        SDL_Rect db;
        w = 520, h = mh * 7 / 10 > 360 ? mh * 7 / 10 : 360, x = mx + mw + 8, y = my + 40;
        if (SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(m->win), &db) && x + w > db.x + db.w)
            x = mx + mw - w - 16;
    }
    else w = show_help == 2 ? 560 : 820, h = show_help == 2 ? 300 : mh - 80, x = mx + (mw - w) / 2, y = my + (mh - h) / 2;
    SDL_Rect ub;
    if (SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(m->win), &ub)) {
        if (h > ub.h - 40)
            h = ub.h - 40;
        if (w > ub.w - 20)
            w = ub.w - 20;
    }
    int help = k == GW_HELP, fit = help || k == GW_NAME || k == GW_BK || k == GW_DL || k == GW_ASK || k == GW_SET;
    if (g->rem) {                       /* where the user left it (help, small dialogs: its place, the size is the content's) */
        x = g->rx, y = g->ry;
        if (!fit)
            w = g->rw, h = g->rh;
    }
    gw_title(k, g->title, sizeof g->title);
    g->kind = k == GW_BK ? bk_np() : show_help;
    int fixed = (help && show_help == 2) || k == GW_NAME || k == GW_DL || k == GW_ASK || k == GW_SET || k == GW_BKW;
    g->win = SDL_CreateWindow(g->title, w, h, SDL_WINDOW_HIGH_PIXEL_DENSITY | (fixed ? 0 : SDL_WINDOW_RESIZABLE));
    g->ren = g->win ? SDL_CreateRenderer(g->win, NULL) : NULL;
    if (!g->ren) {
        fprintf(stderr, "window: %s\n", SDL_GetError());
        if (g->win)
            SDL_DestroyWindow(g->win);
        g->win = NULL;
        gw_closed(k);
        return;
    }
    SDL_SetWindowPosition(g->win, x, y);
    if (gw_dialog(k) && SDL_SetWindowParent(g->win, m->win))   /* the main window waits for its answer */
        SDL_SetWindowModal(g->win, true);
    if (gw_ontop)
        SDL_SetWindowAlwaysOnTop(g->win, true);
    g->density = SDL_GetWindowPixelDensity(g->win);
    g->ctx = nk_sdl_init(g->win, g->ren, nk_sdl_allocator());
    gwin_t *was = gcur;
    use_win(g);
    setup_fonts();
    theme_style(ctx);
    use_win(was);
}

static void gw_close(int k)
{
    gwin_t *g = &gw[k], *was = gcur == g ? &gw[GW_MAIN] : gcur;
    SDL_GetWindowPosition(g->win, &g->rx, &g->ry);
    SDL_GetWindowSize(g->win, &g->rw, &g->rh);
    g->rem = 1;
    use_win(g);
    nk_sdl_shutdown(g->ctx);
    SDL_DestroyRenderer(g->ren);
    SDL_DestroyWindow(g->win);
    g->win = NULL, g->ren = NULL, g->ctx = NULL, g->icon = NULL;   /* (the renderer took its textures) */
    use_win(was);
}

/* the windows as their state says: opened, closed, help made again for the other page */
static void gw_sync(void)
{
    for (int k = 1; k < GW_N; k++) {
        gwin_t *g = &gw[k];
        int want = gw_want(k);
        if (g->win && (!want || (k == GW_HELP && g->kind != show_help)))
            gw_close(k);
        if (want && !g->win)
            gw_open(k);
        else if (want && (k == GW_LC || k == GW_PICK || k == GW_NAME)) {   /* another library / verb: the title follows */
            char t[64];
            gw_title(k, t, sizeof t);
            if (strcmp(t, g->title)) {
                snprintf(g->title, sizeof g->title, "%s", t);
                SDL_SetWindowTitle(g->win, t);
            }
        } else if (want && k == GW_BK && g->kind != bk_np()) {   /* the ports listed: the height follows */
            int w, h = bk_height(g->kind = bk_np());
            SDL_Rect ub;
            if (SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(g->win), &ub) && h > ub.h - 40)
                h = ub.h - 40;
            SDL_GetWindowSize(g->win, &w, NULL);
            SDL_SetWindowSize(g->win, w, h);
        }
    }
}

static gwin_t *gw_of(const SDL_Event *e)
{
    SDL_Window *w = SDL_GetWindowFromEvent(e);
    for (int k = 1; w && k < GW_N; k++)
        if (gw[k].win == w)
            return &gw[k];
    return &gw[GW_MAIN];
}

static void gw_draw(int k, int w, int h)
{
    if (k == GW_PV) preview_window(w, h);
    else if (k == GW_LC) lc_window(w, h);
    else if (k == GW_RO) reorder_window(w, h);
    else if (k == GW_DBG) debugger_window(w, h);
    else if (k == GW_CAP) capture_window(w, h);
    else if (k == GW_PROP) props_window(w, h);
    else if (k == GW_KPROMPT) kprompt_window(w, h);
    else if (k == GW_SET) set_window(w, h);
    else if (k == GW_HIST) hist_window(w, h);
    else if (k == GW_BKW) bkwarn_window(w, h);
    else if (k == GW_STK) stack_window(w, h);
    else if (k == GW_KPORT) kport_window(w, h);
    else if (k == GW_DL) dl_window(w, h);
    else if (k == GW_ASK) ask_window(w, h);
    else if (k == GW_HELP) help_window(w, h);
    else {                              /* the dialogs that act on the HP: only connected and idle */
        SDL_LockMutex(W.mu);
        int ok = W.connected && !W.busy;
        SDL_UnlockMutex(W.mu);
        if (k == GW_PICK) pick_window(w, h, ok);
        else if (k == GW_NAME) name_window(w, h, ok);
        else if (k == GW_BK) backup_window(w, h, ok);
        else if (k == GW_RS) restore_window(w, h, ok);
    }
}

static void gw_render(void)
{
    SDL_SetRenderDrawColor(ren, pal[C_BG].r, pal[C_BG].g, pal[C_BG].b, 255);
    SDL_RenderClear(ren);
    SDL_SetRenderScale(ren, density, density);
    nk_sdl_render(ctx, NK_ANTI_ALIASING_ON);
}

/* ---- main ---- */
static int evlog;                       /* NL_EVLOG set: mouse events and focus on stderr (tests) */

static void gw_closed(int k);

/* keys of an own window (not the main one); 1 = taken */
static int sub_key(SDL_Event *e)
{
    int k = (int)(gcur - gw);
    if (k == GW_STK && e->type == SDL_EVENT_TEXT_INPUT)
        return stw_key(e);              /* typed text: the command line */
    if (e->type != SDL_EVENT_KEY_DOWN)
        return 0;
    SDL_Keycode key = e->key.key;
    if (k == GW_DBG && dbg_key(e))
        return 1;
    if (ac_key(e, 1))                   /* F1, Settings, Quit, ...: from every window */
        return 1;
    if (k == GW_STK && stw_key(e))
        return 1;
    if (key == SDLK_ESCAPE && gw_dialog(k)) {   /* a dialog: Esc = Cancel, in its name field too */
        gw_closed(k);
        return 1;
    }
    if (k == GW_DBG || SDL_TextInputActive(win))
        return 0;
    if (key == SDLK_ESCAPE) {           /* Esc: the window closes */
        gw_closed(k);
        return 1;
    }
    if (k == GW_RO && (key == SDLK_UP || key == SDLK_DOWN)) {
        ro_key(key == SDLK_UP, (e->key.mod & SDL_KMOD_ALT) != 0);
        return 1;
    }
    if (k == GW_PV && key == SDLK_SPACE && !e->key.repeat) {
        pv_toggle();
        return 1;
    }
    if (k == GW_PV && (key == SDLK_UP || key == SDLK_DOWN)) {
        pv_move(key == SDLK_UP);
        return 1;
    }
    return 0;
}

static void key_event(SDL_Event *e)
{
    if (evlog && (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN || e->type == SDL_EVENT_MOUSE_BUTTON_UP))
        fprintf(stderr, "ev: button %s %.0f,%.0f clicks %d\n", e->button.down ? "down" : "up",
                e->button.x, e->button.y, e->button.clicks);
    else if (evlog && (e->type == SDL_EVENT_WINDOW_FOCUS_GAINED || e->type == SDL_EVENT_WINDOW_FOCUS_LOST ||
                       e->type == SDL_EVENT_WINDOW_MOUSE_ENTER))
        fprintf(stderr, "ev: window %s\n", e->type == SDL_EVENT_WINDOW_FOCUS_GAINED ? "focus gained"
                : e->type == SDL_EVENT_WINDOW_FOCUS_LOST ? "focus lost" : "mouse enter");
    if (gcur != &gw[GW_MAIN]) {
        if (sub_key(e))
            return;
        goto pass;
    }
    if (e->type == SDL_EVENT_KEY_DOWN && e->key.key == SDLK_ESCAPE && pcpath_edit) {
        pcpath_edit = 0;                /* Esc: the PC path field closes (no change) */
        snprintf(pcedit, sizeof pcedit, "%s", pcdir);
        return;
    }
    if (e->type == SDL_EVENT_KEY_DOWN && e->key.key == SDLK_ESCAPE && ro.open) {
        ro_close();                     /* Esc: the reorder window closes (no change) */
        return;
    }
    if (e->type == SDL_EVENT_KEY_DOWN && ro.open && !SDL_TextInputActive(win) &&
        (e->key.key == SDLK_UP || e->key.key == SDLK_DOWN)) {
        ro_key(e->key.key == SDLK_UP, (e->key.mod & SDL_KMOD_ALT) != 0);
        return;
    }
    if (e->type == SDL_EVENT_KEY_DOWN && e->key.key == SDLK_ESCAPE && pv.open) {
        pv.open = 0;                    /* Esc: the preview closes */
        return;
    }
    if (e->type == SDL_EVENT_KEY_DOWN && !SDL_TextInputActive(win) && !nameask.open && !pick.open) {
        if (e->key.key == SDLK_SPACE && !e->key.repeat) {
            pv_toggle();
            return;
        }
        if (pv.open && (e->key.key == SDLK_UP || e->key.key == SDLK_DOWN)) {
            pv_move(e->key.key == SDLK_UP);
            return;
        }
    }
    if (e->type == SDL_EVENT_KEY_DOWN && e->key.key == SDLK_ESCAPE && w_busy()) {
        w_cancel();                     /* Esc: stop the running HP command */
        return;
    }
    if (e->type == SDL_EVENT_KEY_DOWN && e->key.key == SDLK_ESCAPE && show_help) {
        show_help = 0;                  /* Esc: close help/about */
        return;
    }
    if (dbg_key(e))
        return;
    if (e->type == SDL_EVENT_KEY_DOWN && e->key.key == SDLK_ESCAPE && !SDL_TextInputActive(win)) {
        SDL_LockMutex(W.mu);            /* Esc, nothing else open: the pane's selection goes */
        sel_all(2);
        SDL_UnlockMutex(W.mu);
        return;
    }
    if (ac_key(e, 0))                   /* the shortcut table (menus) */
        return;
pass:
    /* letter keys only as shortcut (with Control or Command), else they come as text */
    if ((e->type == SDL_EVENT_KEY_DOWN || e->type == SDL_EVENT_KEY_UP) && e->key.key >= SDLK_A && e->key.key <= SDLK_Z) {
        if ((e->key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) == 0)
            return;
        e->key.mod |= SDL_KMOD_CTRL;    /* text fields: Nuklear's Ctrl keys (copy, paste, select all) */
    }
    if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN || e->type == SDL_EVENT_MOUSE_BUTTON_UP) {
        /* the click that activates the window comes without a motion first: the renderer
           sets only the click position, so the rows' hover tests would miss it */
        ctx->input.mouse.pos.x = e->button.x;
        ctx->input.mouse.pos.y = e->button.y;
    }
    if ((e->type == SDL_EVENT_MOUSE_BUTTON_DOWN || e->type == SDL_EVENT_MOUSE_BUTTON_UP) && e->button.clicks > 1)
        e->button.clicks = e->button.clicks % 2 ? 1 : 2;
    nk_sdl_handle_event(ctx, e);
}

static int save_shot(const char *path)
{
    SDL_Surface *s = SDL_RenderReadPixels(ren, NULL);
    int ok = s && SDL_SavePNG(s, path);
    SDL_DestroySurface(s);
    return ok;
}

/* the main window at path, each own window open at path-NAME.png (path-debugger.png ...) */
static int save_shots(const char *path)
{
    static const char *const nm[GW_N] = { "", "preview", "library", "reorder", "debugger", "capture", "properties",
                                          "kprompt", "kport", "pick", "name", "backup", "restore", "download",
                                          "ask", "help", "settings", "backups", "bkwarn", "stack" };
    int ok = 1;
    struct nk_window *mw = nk_window_find(gw[GW_MAIN].ctx, "main");
    fprintf(stderr, "main window: %s\n", mw && (mw->flags & NK_WINDOW_ROM) ? "read-only (clicks ignored)" : "takes input");
    for (int k = 0; k < GW_N; k++) {
        char p[PATH_MAX];
        const char *dot = strrchr(path, '.');
        if (!gw[k].win)
            continue;
        if (k)
            snprintf(p, sizeof p, "%.*s-%s%s", dot ? (int)(dot - path) : (int)strlen(path), path, nm[k],
                     dot ? dot : ".png");
        else
            snprintf(p, sizeof p, "%s", path);
        use_win(&gw[k]);
        ok &= save_shot(p);
    }
    use_win(&gw[GW_MAIN]);
    return ok;
}

/* test operations ops[k0..], in order; cancel:MS stops there: main() cancels after MS ms and
 * goes on with the rest (as a user pressing Cancel, then doing more). Returns the index after
 * cancel:, or -1 at the end. */
static char *ops[64];
static int nops;
/* test input (click:X,Y type:TEXT key:enter|esc dbgx step): SDL events, one op per few frames, while
   the debugger is live and idle; a session that ends drops the rest (no hang). rclick:X,Y (right
   button) and mclick:X,Y (left) need no session: connected and idle is enough (the main window) */
static const char *inq[32];
static int nin, iin;
static int tinwin = -1;                 /* win:stack / win:main: the window the next input ops go to */

static void test_input(void)
{
    static int gap;
    SDL_LockMutex(W.mu);
    int ok = W.connected && !W.busy && W.dbg.live, gone = !W.busy && !W.dbg.live;
    int nosess = iin < nin && (!strncmp(inq[iin], "rclick:", 7) || !strncmp(inq[iin], "mclick:", 7) ||
                               !strncmp(inq[iin], "hover:", 6) || !strncmp(inq[iin], "uclick:", 7) ||
                               !strncmp(inq[iin], "down:", 5) || !strncmp(inq[iin], "up:", 3) ||
                               !strncmp(inq[iin], "sc:", 3) || !strncmp(inq[iin], "win:", 4) ||
                               !strncmp(inq[iin], "dirdrag:", 8) ||
                               (tinwin == GW_STK && (!strncmp(inq[iin], "type:", 5) || !strncmp(inq[iin], "key:", 4))));
    int offline = iin < nin && (!strncmp(inq[iin], "uclick:", 7) || !strncmp(inq[iin], "down:", 5) ||
                                !strncmp(inq[iin], "up:", 3) || !strncmp(inq[iin], "sc:", 3) ||
                                !strncmp(inq[iin], "hover:", 6) || !strncmp(inq[iin], "win:", 4) ||
                                (tinwin == GW_STK && (!strncmp(inq[iin], "type:", 5) || !strncmp(inq[iin], "key:", 4))));
    if (nosess)                         /* uclick, down, up: no connection needed (screenshots offline) */
        ok = (W.connected || offline) && !W.busy, gone = 0;
    SDL_UnlockMutex(W.mu);
    static int dead;
    if (iin < nin && gone && !w_busy() && ++dead > 50) {
        fprintf(stderr, "test: no debug session: %d input ops dropped\n", nin - iin);
        iin = nin;
    }
    if (ok)
        dead = 0;
    static Uint32 hold;                 /* hover: the mouse rests (a tooltip shows) */
    if (iin >= nin || !ok || w_busy() || ++gap < 4 || SDL_GetTicks() < hold)
        return;
    gap = 0;
    const char *o = inq[iin++];
    SDL_Event e;
    memset(&e, 0, sizeof e);
    SDL_Window *win = tinwin >= 0 && gw[tinwin].win ? gw[tinwin].win :
                      gw[GW_DBG].win && !nosess ? gw[GW_DBG].win : gw[GW_MAIN].win;
    if (!strncmp(o, "dirdrag:", 8)) {   /* dirdrag:FROM[+MORE..],TO: rows of the HP's list (the others selected
                                           first), pressed on FROM, dropped on the top edge of TO (TO =
                                           the row count: below the last; "!" after it: not released) */
        static int step;
        int f = -1, t = 0, n = W.dir_valid ? W.dir.n : 0;
        const char *c = strchr(o + 8, ',');
        t = c ? atoi(c + 1) : -1;
        if (step == 0 && n <= DIRMAX)
            memset(dirmark, 0, sizeof dirmark);
        for (const char *q = o + 8; q && q < c; q = strchr(q, '+'), q = q ? q + 1 : q) {
            int r = atoi(q);
            if (f < 0)
                f = r;
            if (step == 0 && r >= 0 && r < n && n <= DIRMAX)
                dirmark[r] = 1;         /* FROM too: a press on a selected row keeps the others */
        }
        if (f < 0 || f >= n || t < 0 || t > n || n > DIRMAX) {
            fprintf(stderr, "test: %s: no such row\n", o);
            step = 0;
            return;
        }
        float x = rect_dir.x + 40, y = step == 0 ? dir_ry[f] + 10 : step == 1 ? dir_ry[f] + 20 :
                  t < n ? dir_ry[t] + 3 : dir_ry[n - 1] + 26;
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.x = x, e.motion.y = y;
        e.motion.windowID = SDL_GetWindowID(gw[GW_MAIN].win);
        SDL_PushEvent(&e);
        if (step == 0 || step == 3) {
            memset(&e, 0, sizeof e);
            e.type = step ? SDL_EVENT_MOUSE_BUTTON_UP : SDL_EVENT_MOUSE_BUTTON_DOWN;
            e.button.button = SDL_BUTTON_LEFT, e.button.down = !step, e.button.clicks = 1;
            e.button.x = x, e.button.y = y;
            e.button.windowID = SDL_GetWindowID(gw[GW_MAIN].win);
            SDL_PushEvent(&e);
        }
        if (step < 3 - (o[strlen(o) - 1] == '!'))  /* "!" at the end: no release (shots of the drag) */
            iin--, step++;              /* the same op again: the next step */
        else
            step = 0, fprintf(stderr, "test: %s\n", o);
        return;
    }
    if (!strncmp(o, "win:", 4)) {
        tinwin = !strcmp(o + 4, "stack") ? GW_STK : !strcmp(o + 4, "help") ? GW_HELP :
                 !strcmp(o + 4, "dbg") ? GW_DBG : !strcmp(o + 4, "backups") ? GW_HIST :
                 !strcmp(o + 4, "restore") ? GW_RS : -1;
        fprintf(stderr, "test: %s\n", o);
        return;
    }
    if (!strncmp(o, "click:", 6) || !strncmp(o, "rclick:", 7) || !strncmp(o, "mclick:", 7) ||
        !strncmp(o, "uclick:", 7)) {
        float x = 0, y = 0;
        sscanf(strchr(o, ':') + 1, "%f,%f", &x, &y);
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.x = x, e.motion.y = y;
        e.motion.windowID = SDL_GetWindowID(win);
        SDL_PushEvent(&e);
        memset(&e, 0, sizeof e);
        e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        e.button.button = o[0] == 'r' ? SDL_BUTTON_RIGHT : SDL_BUTTON_LEFT, e.button.down = true, e.button.clicks = 1;
        e.button.x = x, e.button.y = y;
        e.button.windowID = SDL_GetWindowID(win);
        SDL_PushEvent(&e);
        e.type = SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.down = false;
        SDL_PushEvent(&e);
    } else if (!strncmp(o, "dclick:", 7)) {    /* a double click: a click, then the second press and its
                                           release in frames of their own (Nuklear sees the press) */
        float x = 0, y = 0;
        static int dstep;
        sscanf(o + 7, "%f,%f", &x, &y);
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.x = x, e.motion.y = y;
        e.motion.windowID = SDL_GetWindowID(win);
        SDL_PushEvent(&e);
        for (int k = dstep ? dstep + 1 : 0; k <= (dstep ? dstep + 1 : 1); k++) {    /* dstep 0: press, release;
                                           1: the second press; 2: its release */
            memset(&e, 0, sizeof e);
            e.type = k % 2 ? SDL_EVENT_MOUSE_BUTTON_UP : SDL_EVENT_MOUSE_BUTTON_DOWN;
            e.button.button = SDL_BUTTON_LEFT, e.button.down = !(k % 2), e.button.clicks = k < 2 ? 1 : 2;
            e.button.x = x, e.button.y = y;
            e.button.windowID = SDL_GetWindowID(win);
            SDL_PushEvent(&e);
        }
        if (dstep < 2) {
            iin--, dstep++;              /* the same op again: the next dstep */
            return;
        }
        dstep = 0;
    } else if (!strncmp(o, "down:", 5) || !strncmp(o, "up:", 3)) {    /* the left button in its own frame
                                           (a menu header opens on the press only) */
        float x = 0, y = 0;
        sscanf(strchr(o, ':') + 1, "%f,%f", &x, &y);
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.x = x, e.motion.y = y;
        e.motion.windowID = SDL_GetWindowID(win);
        SDL_PushEvent(&e);
        memset(&e, 0, sizeof e);
        e.type = o[0] == 'd' ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.button = SDL_BUTTON_LEFT, e.button.down = o[0] == 'd', e.button.clicks = 1;
        e.button.x = x, e.button.y = y;
        e.button.windowID = SDL_GetWindowID(win);
        SDL_PushEvent(&e);
    } else if (!strncmp(o, "hover:", 6)) {     /* hover:X,Y: the mouse there, the op done 0.7 s later */
        float x = 0, y = 0;
        sscanf(o + 6, "%f,%f", &x, &y);
        if (!hold) {
            e.type = SDL_EVENT_MOUSE_MOTION;
            e.motion.x = x, e.motion.y = y;
            e.motion.windowID = SDL_GetWindowID(win);
            SDL_PushEvent(&e);
            hold = SDL_GetTicks() + 700;
            iin--;                      /* (still pending: a shot waits for it) */
            return;
        }
        hold = 0;
    } else if (!strncmp(o, "type:", 5)) {      /* one character per call, as typed */
        static char one[64][2];
        static int k, pos;
        one[k][0] = o[5 + pos];
        e.type = SDL_EVENT_TEXT_INPUT;
        e.text.text = one[k];
        e.text.windowID = SDL_GetWindowID(win);
        k = (k + 1) % 64;
        SDL_PushEvent(&e);
        if (o[5 + ++pos])
            iin--, gap = 3;             /* the next character in the next frame */
        else
            pos = 0;
    } else if (!strcmp(o, "dbgx"))
        dw.xtest = 1;
    else if (!strcmp(o, "step"))                /* Into, in turn with the input */
        dbg_req(DBG_INTO);
    else if (!strncmp(o, "key:", 4) || !strncmp(o, "sc:", 3)) {   /* key:esc|bs|ret (debugger); sc:shift+cmd+n,
                                           sc:f2: a shortcut, offline */
        const char *n = strchr(o, ':') + 1, *p;
        SDL_Keymod m = 0;
        while ((p = strchr(n, '+')) && p[1]) {
#ifdef __APPLE__
            m |= !strncmp(n, "shift", 5) ? SDL_KMOD_LSHIFT : !strncmp(n, "cmd", 3) ? SDL_KMOD_LGUI : 0;
#else
            m |= !strncmp(n, "shift", 5) ? SDL_KMOD_LSHIFT : !strncmp(n, "cmd", 3) ? SDL_KMOD_LCTRL : 0;
#endif
            n = p + 1;
        }
        SDL_Keycode k = !strcmp(n, "esc") ? SDLK_ESCAPE : !strcmp(n, "bs") ? SDLK_BACKSPACE :
                        !strcmp(n, "ret") ? SDLK_RETURN : SDL_GetKeyFromName(n);
        e.type = SDL_EVENT_KEY_DOWN;
        e.key.key = k, e.key.down = true, e.key.mod = m;
        e.key.windowID = SDL_GetWindowID(win);   /* (Nuklear drops events of no window) */
        e.key.scancode = SDL_GetScancodeFromKey(k, NULL);
        SDL_PushEvent(&e);
        e.type = SDL_EVENT_KEY_UP;
        e.key.down = false;
        SDL_PushEvent(&e);
    }
    fprintf(stderr, "test: %s\n", o);
}
static Uint64 shot_at;                  /* test op shotat:MS:FILE: a screenshot while a job runs */
static char shot_at_file[256];

static int ops_wait;                    /* test op wait: the ops from here on once the worker is idle */
static Uint64 ops_wake;                 /* test op sleep:MS: and not before this time */
static int test_ops(int k0, Uint32 *cancel_ms)
{
    for (int k = k0; k < nops; k++) {
        if (!strcmp(ops[k], "wait")) {
            ops_wait = k + 1;
            return -1;
        }
        if (!strncmp(ops[k], "sleep:", 6)) {    /* idle, then MS more (e.g. to look at Emu48) */
            fprintf(stderr, "test: %s\n", ops[k]);
            ops_wake = SDL_GetTicks() + (Uint64)atol(ops[k] + 6);
            ops_wait = k + 1;
            return -1;
        }
        if (!strncmp(ops[k], "shotat:", 7) && strchr(ops[k] + 7, ':')) {
            shot_at = SDL_GetTicks() + (Uint64)atol(ops[k] + 7);
            snprintf(shot_at_file, sizeof shot_at_file, "%s", strchr(ops[k] + 7, ':') + 1);
            continue;
        }
        if (!strncmp(ops[k], "bkkeep:", 7)) {     /* Settings: keep the newest N backups */
            bkkeep = atoi(ops[k] + 7);
            continue;
        }
        if (!strncmp(ops[k], "bkwarn:", 7)) {     /* the "doesn't look like" dialog's answer */
            bkw_auto = strstr(ops[k], "anyway") ? 1 : strstr(ops[k], "other") ? 2 : 3;
            continue;
        }
        if (!strncmp(ops[k], "bkcalc:", 7)) {     /* bkcalc:NAME = this connection's calculator (prefs) */
            calc_set(ops[k] + 7);
            continue;
        }
        if (!strcmp(ops[k], "bkagain")) {          /* Backup > Back up again as "NAME" (HOME + all ports) */
            bksel_home = 1;
            bksel_mask = ~0ULL;
            backup_quick();
            continue;
        }
        if (!strncmp(ops[k], "bkdlg", 5)) {        /* bkdlg[:none|:save] = the Backup dialog open (screenshots) */
            backup_open(-1, !strstr(ops[k], "save"));
            if (strstr(ops[k], "none"))
                bk.mask = 0;
            continue;
        }
        if (!strncmp(ops[k], "dlg:", 4)) {         /* a dialog open (screenshots): dlg:name|pick (PC marks)|ask:FILE|restore:FILE */
            const char *d = ops[k] + 4;
            if (!strcmp(d, "name")) ask_name(NA_STORE, 1);
            else if (!strcmp(d, "pick")) pick_pc();
            else if (!strncmp(d, "ask:", 4)) snprintf(askstr, sizeof askstr, "%s", d + 4);
            else if (!strncmp(d, "restore:", 8)) restore_open(d + 8);
            else if (!strcmp(d, "settings")) set_open = 1;
            else if (!strcmp(d, "backups")) hist_open();
            else if (!strcmp(d, "backupsdel")) hist_open(), hs.del = 1;     /* Delete asked */
            else if (!strcmp(d, "backupsdelc")) hist_open(), hs.del = 2;    /* Delete calculator asked */
            continue;
        }
        if (!strncmp(ops[k], "set:", 4)) {         /* set:srvquit|pchidden|upstr|dlnoext = 1 (not saved) */
            const char *v = ops[k] + 4;
            *(!strcmp(v, "srvquit") ? &srvquit : !strcmp(v, "pchidden") ? &pchidden : !strcmp(v, "upstr") ? &upstr
                                                                                       : &dlnoext) = 1;
            if (!strcmp(v, "pchidden"))
                pc_scan(pcdir);
            continue;
        }
        if (!strncmp(ops[k], "memlines:", 9)) {   /* Settings > Debugger: lines of a new view (not saved) */
            int n = atoi(ops[k] + 9);
            memlines = n == 8 || n == 16 || n == 32 ? n : 4;
            continue;
        }
        if (!strncmp(ops[k], "settab:", 7)) {     /* Settings open at tab N (0 Appearance .. 4 Debugger) */
            set_open = 1;
            setv.tab = atoi(ops[k] + 7);
            continue;
        }
        if (!strncmp(ops[k], "ubtn:", 5) && nubtn < UBMAX) {   /* ubtn:LABEL=COMMAND: an own button (not saved) */
            const char *e = strchr(ops[k] + 5, '=');
            if (e) {
                snprintf(ubtn[nubtn].lab, sizeof ubtn[0].lab, "%.*s", (int)(e - ops[k] - 5), ops[k] + 5);
                snprintf(ubtn[nubtn].cmd, sizeof ubtn[0].cmd, "%s", e + 1);
                nubtn++;
            }
            continue;
        }
        if (!strncmp(ops[k], "ubedit:", 7)) {     /* ubedit:N: edit own button N (nubtn: a new one) */
            ub_edit(atoi(ops[k] + 7));
            continue;
        }
        if (!strncmp(ops[k], "theme:", 6)) {      /* theme:auto|light|dark (not saved) */
            theme_mode = strstr(ops[k], "light") ? TH_LIGHT : strstr(ops[k], "dark") ? TH_DARK : TH_AUTO;
            theme_apply();
            continue;
        }
        if (!strncmp(ops[k], "dlauto:", 7)) {     /* dlauto:over|skip: downloads over existing files */
            dl_auto = strstr(ops[k], "over") ? 1 : 2;
            continue;
        }
        if (!strcmp(ops[k], "kconnect")) {        /* a Connect click (Kermit allowed) */
            req_k(OP_CONNECT, 1);
            continue;
        }
        if (!strncmp(ops[k], "kport:", 6)) {      /* the port dialog's answer */
            kport_auto = atoi(ops[k] + 6);
            continue;
        }
        /* selection tests: focus:pc|dir|stack, pcmark:NAME, trash, selall, invert, props (results on stderr) */
        if (!strncmp(ops[k], "focus:", 6)) {
            pcfocus = !strcmp(ops[k] + 6, "pc");
            hpfocus = !strcmp(ops[k] + 6, "stack") ? DR_STACK : DR_DIR;
            pvfocus = pcfocus ? DR_PC : hpfocus;
            continue;
        }
        if (!strncmp(ops[k], "pcmark:", 7)) {
            for (int i = 0; i < npc; i++)
                if (!strcmp(pcl[i].name, ops[k] + 7))
                    pcmark[i] = 1, pcsel = i;
            continue;
        }
        if (!strcmp(ops[k], "trash")) {           /* Move to Trash of the marked PC entries */
            trash_sel();
            fprintf(stderr, "trash: %s\n", W.status);
            continue;
        }
        if (!strcmp(ops[k], "pv")) {              /* the preview window (Space) */
            pv_open();
            continue;
        }
        if (!strcmp(ops[k], "selall") || !strcmp(ops[k], "invert") || !strcmp(ops[k], "props") ||
            !strcmp(ops[k], "deselect")) {
            int n, first, c = 0;
            SDL_LockMutex(W.mu);
            if (ops[k][0] == 'p')
                props_open(), props_calc();
            else
                sel_all(ops[k][0] == 'i' ? 1 : ops[k][0] == 'd' ? 2 : 0);
            unsigned char *m = focus_marks(&n, &first);
            for (int i = 0; m && i < n; i++)
                c += m[i];
            SDL_UnlockMutex(W.mu);
            if (ops[k][0] == 'p')
                fprintf(stderr, "props: %s; %ld nib, wire %ld, items %d, 15360 %.1f s, 9600 %.1f s; %s\n", props.what,
                        props.nib, props.wire, props.items,
                        xfer_s(props.wire >= 0 ? props.wire : props.nib, props.items, 15360),
                        xfer_s(props.wire >= 0 ? props.wire : props.nib, props.items, 9600), props.note);
            else
                fprintf(stderr, "%s: %d of %d marked\n", ops[k], c, n);
            continue;
        }
        if (!strncmp(ops[k], "find:", 5)) {        /* find:TEXT = the PC pane's Filter field */
            snprintf(pcfind, sizeof pcfind, "%s", ops[k] + 5);
            continue;
        }
        if (!strncmp(ops[k], "cancel:", 7)) {
            *cancel_ms = (Uint32)atoi(ops[k] + 7);
            return k + 1;
        }
        char *a = strchr(ops[k], ':');
        a = a ? a + 1 : "";
        if (!strncmp(ops[k], "drop:", 5)) {
            memset(stkmark, 0, sizeof stkmark);
            stkmark[atoi(a) - 1] = 1;
            drop_marked(WSTK_MAX);
        } else if (!strncmp(ops[k], "copy:", 5)) {
            wreq_t r;
            memset(&r, 0, sizeof r);
            r.op = OP_COPY;
            r.level = atol(a);
            submit(&r);
        } else if (!strncmp(ops[k], "paste:", 6)) {
            wreq_t r;
            memset(&r, 0, sizeof r);
            r.op = OP_PASTE;
            r.data = utf8_to_hp(a, &r.ndata);
            submit(&r);
        } else if (!strncmp(ops[k], "hsrestore:", 10)) {  /* hsrestore:NAME:/A/B,/C,flags[,keep]: the Backups
                                                            window's ticks on NAME's latest backup, Restore */
            char nm[64];
            const char *c = strchr(a, ':');
            snprintf(nm, sizeof nm, "%.*s", c ? (int)(c - a) : (int)strlen(a), a);
            hist_load();
            hs.sel = -1;
            for (int i = 0; i < hs.nm && hs.sel < 0; i++)
                if (!strcmp(hs.m[i].name, nm))
                    hs.sel = i;
            if (hs.sel >= 0 && c && (hs.tick = calloc((size_t)hs.m[hs.sel].n + 1, 1))) {
                const bsman_t *m = &hs.m[hs.sel];
                hs.tick_of = hs.sel;
                hs.keepold = strstr(c, ",keep") != NULL;
                for (const char *w = c + 1; *w; ) {
                    size_t l = strcspn(w, ",");
                    char want[300], p[600];
                    snprintf(want, sizeof want, "%.*s", (int)l, w);
                    for (int i = 0; i < m->n; i++) {
                        const bsent_t *e = &m->e[i];
                        int ch[64], n = 0;
                        size_t pl = 0;
                        p[0] = 0;
                        if (e->kind == BS_FLAGS)
                            snprintf(p, sizeof p, "flags");
                        else if (e->kind == BS_LIB || e->kind == BS_BAK)
                            snprintf(p, sizeof p, "%s", e->file);
                        else {
                            for (int j = i; j >= 0 && n < 64; j = m->e[j].parent)
                                ch[n++] = j;
                            while (n-- > 0 && pl < sizeof p)
                                pl += (size_t)snprintf(p + pl, sizeof p - pl, "/%s", m->e[ch[n]].name);
                        }
                        if (!strcmp(p, want))
                            hist_tick(i, 1);
                    }
                    w += l + (w[l] == ',');
                }
                hist_restore_ticked();
            } else
                fprintf(stderr, "hsrestore %s: no backup\n", nm);
        } else if (!strncmp(ops[k], "bkexport:", 9)) {   /* bkexport:NAME:FILE.zip = its latest backup as a .zip */
            char nm[64], msg[NL_MSGLEN] = "";
            const char *c = strchr(a, ':');
            snprintf(nm, sizeof nm, "%.*s", c ? (int)(c - a) : (int)strlen(a), a);
            hist_load();
            hs.sel = -1;
            for (int i = 0; i < hs.nm && hs.sel < 0; i++)
                if (!strcmp(hs.m[i].name, nm))
                    hs.sel = i;
            if (hs.sel < 0 || !c || bs_export(bkdir, &hs.m[hs.sel], c + 1, msg))
                fprintf(stderr, "bkexport %s: %s\n", nm, hs.sel < 0 ? "no backup" : msg);
            hist_free();
        } else if (!strncmp(ops[k], "backup:", 7) || !strncmp(ops[k], "ibackup:", 8)) {  /* backup:FILE.zip:home,2,7 (all = every port) */
            char f[256];
            const char *c = strchr(a, ':');
            snprintf(f, sizeof f, "%.*s", c ? (int)(c - a) : (int)strlen(a), a);
            snprintf(bk.buf, sizeof bk.buf, "%s", f);
            bk.home = 0;
            bk.mask = 0;
            bk.store = !strncmp(ops[k], "ibackup:", 8);     /* ibackup:NAME:home,all[,full] = the backup folder */
            bk.full = 0;
            if (bk.store)
                snprintf(bk.name, sizeof bk.name, "%s", f);
            for (c = c ? c + 1 : ""; *c; c = *c == ',' ? c + 1 : c) {
                if (!strncmp(c, "home", 4)) bk.home = 1, c += 4;
                else if (!strncmp(c, "full", 4)) bk.full = 1, c += 4;
                else if (!strncmp(c, "all", 3)) bk.mask = ~(uint64_t)0, c += 3;
                else {
                    char *e;
                    long n = strtol(c, &e, 10);
                    if (e == c) break;
                    if (n >= 0 && n < 64) bk.mask |= (uint64_t)1 << n;
                    c = e;
                }
            }
            backup_go(0);
        } else if (!strncmp(ops[k], "restore:", 8)) {   /* restore:FILE.zip:merge|rom|none[,hidden][,over|skip][,noports][,noflags][,only=/DIR/NAME] */
            char f[256];
            const char *c = strchr(a, ':');
            snprintf(f, sizeof f, "%.*s", c ? (int)(c - a) : (int)strlen(a), a);
            restore_open(f);
            c = c ? c + 1 : "";
            rs.home = strstr(c, "rom") ? 2 : strstr(c, "none") ? 0 : 1;
            rs.hidden = strstr(c, "hidden") != NULL;
            rs.auto_go = strstr(c, "skip") ? 2 : 1;
            if (strstr(c, "noports") && rs.ptick)
                memset(rs.ptick, 0, (size_t)rs.s.np);
            if (strstr(c, "noflags"))
                rs.flags = 0;
            const char *on = strstr(c, "only=");        /* only=/DIR/NAME: that HOME entry alone */
            if (on && rs.vtick) {
                char want[300], vp[400];
                snprintf(want, sizeof want, "%.*s", (int)strcspn(on + 5, ","), on + 5);
                memset(rs.vtick, 0, (size_t)rs.s.nv);
                for (int i = 0; i < rs.s.nv; i++) {
                    rs_vpath(i, vp, sizeof vp);
                    if (!strcmp(vp, want))
                        rs_tick(i, 1);
                }
            }
        } else if (!strncmp(ops[k], "store:", 6))
            store1(a);
        else if (!strncmp(ops[k], "capsave:", 8) || !strncmp(ops[k], "pictsave:", 9)) {   /* listen / PICT, save to FILE */
            cp.open = 1;
            cp.test_print = ops[k][0] == 'c';
            snprintf(cp.test_file, sizeof cp.test_file, "%s", a);
            req(cp.test_print ? OP_PRINT : OP_PICT);
        } else if (!strcmp(ops[k], "nlswitch"))     /* HP > NIBLINK: switch to light / full */
            req(OP_NLSWITCH);
        else if (!strcmp(ops[k], "klite:0") || !strcmp(ops[k], "klite:1"))   /* the install dialog's Light */
            kport_lite = ops[k][6] == '1';
        else if (!strcmp(ops[k], "clock")) {
            wreq_t r;
            memset(&r, 0, sizeof r);
            r.op = OP_CLOCK;
            submit(&r);
        } else if (!strncmp(ops[k], "vput:", 5)) {    /* vput:FILE (PC folder): into the directory */
            char p[PATH_MAX + 300];
            snprintf(p, sizeof p, "%s/%s", pcdir, a);
            upload_store(p);
        } else if (!strncmp(ops[k], "crdir:", 6))
            make_dir(a);
        else if (!strncmp(ops[k], "ren:", 4) && strchr(a, ':')) {   /* ren:OLD:NEW */
            char o[256];
            long l;
            snprintf(o, sizeof o, "%.*s", (int)(strchr(a, ':') - a), a);
            unsigned char *id = utf8_to_hp(o, &l);
            nameask.oidl = id && l < 128 ? (int)l : 0;
            memcpy(nameask.oid, id, (size_t)nameask.oidl);
            free(id);
            rename_var(strchr(a, ':') + 1);
        }
        else if (!strcmp(ops[k], "swap"))
            stack_op(A_xSWAP, "swap");
        else if (!strcmp(ops[k], "eval"))
            stack_op(A_xEVAL, "eval level 1");
        else if (!strcmp(ops[k], "tim"))
            tim_level1();
        else if (!strcmp(ops[k], "clear"))
            stack_op(A_xCLEAR, "clear");
        else if (!strcmp(ops[k], "sleep"))
            req(OP_SLEEP);
        else if (!strcmp(ops[k], "dbg"))            /* debugger: level 1 */
            dbg_start(NULL, 0, -1, 0, 0);
        else if (!strncmp(ops[k], "dbgl:", 5)) {    /* debugger: library command PORT:LIB(hex):CMD(hex) */
            char *e, *f;
            long port = strtol(a, &e, 10), lib = *e == ':' ? strtol(e + 1, &f, 16) : -1;
            if (lib >= 0 && *f == ':')
                dbg_start(NULL, 0, (int)lib, (int)strtol(f + 1, NULL, 16), (int)port);
        } else if (!strncmp(ops[k], "cmds:", 5)) {  /* commands of library PORT:LIB(hex) */
            char *e;
            long port = strtol(a, &e, 10);
            if (*e == ':')
                lc_open((int)port, (int)strtol(e + 1, NULL, 16));
        } else if (!strncmp(ops[k], "dbgv:", 5)) {    /* debugger: a variable, in place */
            long l;
            unsigned char *id = utf8_to_hp(a, &l);
            if (id && l > 0 && l < 128)
                dbg_start(id, (int)l, -1, 0, 0);
            free(id);
        } else if ((!strncmp(ops[k], "click:", 6) || !strncmp(ops[k], "rclick:", 7) || !strncmp(ops[k], "dclick:", 7) ||
                    !strncmp(ops[k], "mclick:", 7) || !strncmp(ops[k], "uclick:", 7) || !strncmp(ops[k], "type:", 5) ||
                    !strncmp(ops[k], "key:", 4) || !strncmp(ops[k], "hover:", 6) ||
                    !strncmp(ops[k], "down:", 5) || !strncmp(ops[k], "up:", 3) || !strncmp(ops[k], "sc:", 3) || !strncmp(ops[k], "win:", 4) ||
                    !strncmp(ops[k], "dirdrag:", 8)) &&
                   nin < 32)
            inq[nin++] = ops[k];
        else if ((!strcmp(ops[k], "dbgx") || !strcmp(ops[k], "step")) && nin < 32)   /* after the input: x, Into */
            inq[nin++] = ops[k];
        else if (!strcmp(ops[k], "into") || !strcmp(ops[k], "over") || !strcmp(ops[k], "out") ||
                   !strcmp(ops[k], "go") || !strcmp(ops[k], "abort"))
            dbg_req(!strcmp(ops[k], "into") ? DBG_INTO : !strcmp(ops[k], "over") ? DBG_OVER :
                    !strcmp(ops[k], "out") ? DBG_OUT : !strcmp(ops[k], "go") ? DBG_GO : DBG_ABORT);
        else if (!strcmp(ops[k], "skip"))           /* debugger, RPL mode: past the next object */
            dbg_req(DBG_SKIP);
        else if (!strncmp(ops[k], "env:", 4))       /* debugger, RPL mode: env:0 RSTK, 1 LAMS, 2 LOOPS */
            dbg_lreq(DBG_ENV, a[0] - '0');
        else if (!strcmp(ops[k], "semi"))           /* debugger, RPL mode: the rest of the stream skipped */
            dbg_req(DBG_SEMI);
        else if (!strcmp(ops[k], "cont"))           /* debugger: ML -> RPL at the next object */
            dbg_req(DBG_CONT);
        else if (!strcmp(ops[k], "exec"))           /* debugger, RPL mode: level 1 as the next object */
            dbg_req(DBG_EXEC);
        else if (!strncmp(ops[k], "dump:", 5))      /* debugger, RPL mode: dump:1 frame 1, dump:2 loop 1 */
            dbg_lreq(DBG_DUMP, a[0] - '0');
        else if (!strncmp(ops[k], "cyc:", 4))       /* debugger: cyc:1 count cycles, cyc:0 off, cyc:2 total to 0 */
            dbg_lreq(DBG_CYC, a[0] - '0');
        else if (!strncmp(ops[k], "noin:", 5))      /* debugger, RPL mode: noin:1 Into never enters */
            dbg_lreq(DBG_NOIN, a[0] == '1');
        else if (!strncmp(ops[k], "mode:", 5))      /* debugger: mode:1 RPL, mode:0 ML */
            dbg_mode(a[0] == '1');
        else if (!strncmp(ops[k], "runto:", 6))     /* debugger: Run to as the Break field's text */
            dbg_target(a, 1);
        else if (!strncmp(ops[k], "brk:", 4))       /* debugger: Break as the Break field's text */
            dbg_target(a, 0);
        else if (!strncmp(ops[k], "bp:", 3)) {      /* debugger: breakpoint at hex ADDR or NAME, *N: stop at hit N */
            char bt[48], *st;
            snprintf(bt, sizeof bt, "%s", a);
            if ((st = strrchr(bt, '*')) && st[1] && strspn(st + 1, "0123456789") == strlen(st + 1))
                *st++ = 0;                  /* x* is a name: x**3 */
            else
                st = NULL;
            long ba = bp_parse(bt);
            if (ba >= 0 && !bp_is((unsigned long)ba))
                bp_toggle((unsigned long)ba);
            long *sp = ba >= 0 && st ? bp_cnt((unsigned long)ba, 1) : NULL;
            if (sp)
                *sp = strtol(st, NULL, 10);
        } else if (!strncmp(ops[k], "bptext:", 7))  /* debugger: text in the Break field (completions) */
            snprintf(dw.bpbuf, sizeof dw.bpbuf, "%s", a);
        else if (!strcmp(ops[k], "run"))
            dbg_req(DBG_RUN);
        else if (!strcmp(ops[k], "release"))        /* debugger: the hooks back, the program runs on */
            dbg_req(DBG_RELEASE);
        else if (!strncmp(ops[k], "hook:", 5) || !strncmp(ops[k], "unhook:", 7)) {  /* debugger: a hook at hex ADDR */
            long ha = bp_parse(a);
            if (ha >= 0)
                dbg_hook((unsigned long)ha, ops[k][0] == 'h');
        } else if (!strncmp(ops[k], "goto:", 5)) {  /* debugger: Go to hex ADDR (a hook for this Go) */
            long ha = bp_parse(a);
            if (ha >= 0)
                dbg_gohere((unsigned long)ha);
        }
        else if (!strncmp(ops[k], "view:", 5)) {    /* debugger: view N (= the count: a new one) as TARGET:FMT:LINES,
                                                       e.g. view:3:@TEMPTOP:h:2 (FMT h hex, r RPL; LINES optional) */
            char vt[48], *f1, *f2;
            snprintf(vt, sizeof vt, "%s", a);
            dbg_vload();
            int n = atoi(vt);
            char *tg = strchr(vt, ':');
            if (tg && n >= 0 && n <= dw.nv && n < WDBG_NV) {
                *tg++ = 0;
                f1 = strchr(tg, ':');
                f2 = NULL;
                if (f1 && (*f1++ = 0, (f2 = strchr(f1, ':'))))
                    *f2++ = 0;
                if (n == dw.nv)
                    dbg_vadd("PC", 0, memlines);
                if (f1 && *f1)
                    dw.vw[n].q.rpl = *f1 == 'r';
                if (f2 && atoi(f2) > 0)
                    dw.vw[n].q.lines = atoi(f2) > WDBG_VL ? WDBG_VL : atoi(f2);
                dbg_vapply(n, tg);          /* (sends) */
            }
        } else if (!strncmp(ops[k], "viewx:", 6)) {    /* debugger: close view N */
            dbg_vload();
            int n = atoi(a);
            if (n >= 0 && n < dw.nv)
                dbg_vdel(n);
        }
        else if (!strncmp(ops[k], "dbgw:", 5)) {    /* debugger: write ADDR|PC|ENG:HEX nibbles */
            char *c = strchr(a, ':');
            wreq_t r;
            memset(&r, 0, sizeof r);
            r.op = OP_DBG;
            r.sub = DBG_WRITE;
            r.level = !strncmp(a, "PC:", 3) ? -1 : !strncmp(a, "ENG:", 4) ? -2 : strtol(a, NULL, 16);
            for (c = c ? c + 1 : ""; *c && r.nprog < (long)sizeof r.prog; c++)
                r.prog[r.nprog++] = (uint8_t)(*c <= '9' ? *c - '0' : (*c | 32) - 'a' + 10);
            submit(&r);
        } else if (!strncmp(ops[k], "dbgmem:", 7))
            dbg_goto(strtoul(a, NULL, 16), 0);
        else if (!strcmp(ops[k], "up"))
            cd_req(CD_UP);
        else if (!strcmp(ops[k], "home"))
            cd_req(CD_HOME);
        else if (!strcmp(ops[k], "list"))
            req(OP_LIST);
        else if (!strncmp(ops[k], "peek:", 5))      /* preview of a stack level */
            pv_test_level = atol(a);
        else if (!strncmp(ops[k], "peekp:", 6)) {   /* peekp:PORT:LIBNUM or peekp:PORT:NAME (port open) */
            const char *x = strchr(a, ':');
            x = x ? x + 1 : "";
            pv_test_port = atoi(a);
            pv_test_lib = *x >= '0' && *x <= '9' ? atoi(x) : -1;
            snprintf(pv_test_pname, sizeof pv_test_pname, "%s", x);
        } else if (!strncmp(ops[k], "peekv:", 6))     /* preview of a variable */
            snprintf(pv_test_var, sizeof pv_test_var, "%s", a);
        else if (!strncmp(ops[k], "pvfile:", 7)) {  /* preview of an HP file (renders without an HP) */
            uint8_t *o;
            long n;
            char msg[200];
            if (!nl_read_hpfile(a, &o, &n, msg)) {
                pv.open = 1;
                pv_clear();
                pv.src = -3;
                snprintf(pv.name, sizeof pv.name, "%s", a);
                pv.nibs = o;
                pv.n = pv.size = n;
                pv.have = !ov_decode(o, n, &pv.v);
                pv_lines();
            } else
                fprintf(stderr, "pvfile: %s\n", msg);
        } else if (!strncmp(ops[k], "reorder:", 8))
            snprintf(ro_test, sizeof ro_test, "%s", a);
        else if (!strcmp(ops[k], "hex"))
            pv.hex = 1;
        else if (!strncmp(ops[k], "port:", 5))
            port_req(atoi(a));
        else if (!strncmp(ops[k], "cdto:", 5))    /* a breadcrumb: up to depth N */
            cd_to(atoi(a));
        else if (!strncmp(ops[k], "pget:", 5)) {   /* pget:PORT:LIBNUM or pget:PORT:NAME -> PORT_X.hp */
            const char *x = strchr(a, ':');
            wreq_t r;
            memset(&r, 0, sizeof r);
            r.op = OP_PGET;
            r.level = atol(a);
            x = x ? x + 1 : "";
            r.libnum = -1;
            if (*x >= '0' && *x <= '9')
                r.libnum = atoi(x);
            else {
                long l;
                unsigned char *id = utf8_to_hp(x, &l);
                r.idlen = id && l < (long)sizeof r.id ? (int)l : 0;
                if (r.idlen)
                    memcpy(r.id, id, (size_t)l);
                free(id);
            }
            snprintf(r.path, sizeof r.path, "%s/%ld_%s.hp", pcdir, r.level, x);
            submit(&r);
        } else if (!strncmp(ops[k], "pinst:", 6)) {   /* pinst:PORT:FILE (in the PC folder) */
            const char *x = strchr(a, ':');
            wreq_t r;
            memset(&r, 0, sizeof r);
            r.op = OP_PINST;
            r.level = atol(a);
            snprintf(r.path, sizeof r.path, "%s/%s", pcdir, x ? x + 1 : "");
            submit(&r);
        } else if (!strncmp(ops[k], "pmove:", 6) || !strncmp(ops[k], "pcopy:", 6)) {
            /* pmove:K:LIBNUM:M / pmove:K:NAME:M (pcopy: keep the source) */
            const char *x = strchr(a, ':'), *y = x ? strrchr(x + 1, ':') : NULL;
            wreq_t r;
            memset(&r, 0, sizeof r);
            r.op = OP_PMOVE;
            r.move = ops[k][1] == 'm';
            r.level = atol(a);
            r.to = y ? atoi(y + 1) : -1;
            r.libnum = -1;
            if (x && y) {
                char nm[128];
                snprintf(nm, sizeof nm, "%.*s", (int)(y - x - 1), x + 1);
                if (*nm >= '0' && *nm <= '9')
                    r.libnum = atoi(nm);
                else {
                    long l;
                    unsigned char *id = utf8_to_hp(nm, &l);
                    r.idlen = id && l < (long)sizeof r.id ? (int)l : 0;
                    if (r.idlen)
                        memcpy(r.id, id, (size_t)l);
                    free(id);
                }
            }
            submit(&r);
        } else if (!strncmp(ops[k], "xfer:", 5)) {
            /* xfer:pc|dir|pK:move:over:NAME(file for pc):TARGET (/ /A/B or pN) */
            char kind[8], nm[200], tg[400];
            int mv, ov;
            wreq_t r;
            if (sscanf(a, "%7[^:]:%d:%d:%199[^:]:%399s", kind, &mv, &ov, nm, tg) != 5)
                continue;
            memset(&r, 0, sizeof r);
            r.op = OP_XFER;
            r.move = mv;
            r.over = ov;
            r.flags = dirflags();
            r.src = kind[0] == 'p' && kind[1] == 'c' ? XS_PC : kind[0] == 'p' ? XS_PORT : XS_DIR;
            r.level = r.src == XS_PORT ? atoi(kind + 1) : 0;
            if (r.src == XS_PC)
                snprintf(r.path, sizeof r.path, "%s/%s", pcdir, nm);
            else {
                long l;
                unsigned char *id = utf8_to_hp(nm, &l);
                r.idlen = id && l < 128 ? (int)l : 0;
                memcpy(r.id, id, (size_t)r.idlen);
                free(id);
                r.isdir = ov == 9;      /* test: ov 9 = a directory, no overwrite */
                if (ov == 9)
                    r.over = 0;
            }
            r.tport = -1;
            if (tg[0] == 'p')
                r.tport = atoi(tg + 1);
            else
                for (char *c = strtok(tg, "/"); c && r.tn < WPATH_MAX; c = strtok(NULL, "/")) {
                    long l;
                    unsigned char *id = utf8_to_hp(c, &l);
                    r.tidl[r.tn] = (unsigned char)(id && l < 128 && strcmp(c, "-") ? l : 0);  /* - = /- */
                    memcpy(r.tid[r.tn], id, r.tidl[r.tn]);
                    r.tn++;
                    free(id);
                }
            submit(&r);
        } else {                          /* cd: rcl: purge: vget: NAME */
            static const struct { const char *p; int op; } v[] = {
                { "cd:", OP_CD }, { "rcl:", OP_RCL }, { "purge:", OP_PURGE }, { "vget:", OP_VGET },
                { "tget:", OP_TGET } };
            for (size_t j = 0; j < sizeof v / sizeof *v; j++) {
                if (strncmp(ops[k], v[j].p, strlen(v[j].p)))
                    continue;
                long l;
                unsigned char *id = utf8_to_hp(a, &l);
                wreq_t r;
                memset(&r, 0, sizeof r);
                r.op = v[j].op;
                r.level = CD_ENTER;
                r.flags = dirflags();
                r.idlen = id && l < (long)sizeof r.id ? (int)l : 0;
                if (r.idlen)
                    memcpy(r.id, id, (size_t)l);
                free(id);
                snprintf(r.path, sizeof r.path, "%s/%s%s", pcdir, a, r.op == OP_TGET ? ".txt" : "");
                if (r.op == OP_VGET || r.op == OP_TGET)
                    dl_add(&r);         /* as from the menu: an existing file is asked */
                else
                    submit(&r);
            }
        }
    }
    return -1;
}

int main(int argc, char **argv)
{
    const char *shot = NULL;
    int autoconnect = 0;
    char *dl_arg = NULL, *ul_arg = NULL, *ent_arg = NULL;
    int posx = -1, posy = -1;           /* --pos X,Y: the window there (mouse tests with cliclick) */
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--dev") && i + 1 < argc) snprintf(devedit, sizeof devedit, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--rate") && i + 1 < argc) rate = atoi(argv[++i]) == 15360 ? 15360 : 9600;
        else if (!strcmp(argv[i], "--connect")) autoconnect = 1;
        else if (!strcmp(argv[i], "--upload") && i + 1 < argc) ul_arg = argv[++i];
        else if (!strcmp(argv[i], "--download") && i + 1 < argc) dl_arg = argv[++i];
        else if (!strcmp(argv[i], "--shot") && i + 1 < argc) shot = argv[++i], test_run = 1;
        else if (!strcmp(argv[i], "--entries") && i + 1 < argc) ent_arg = argv[++i];
        else if (!strcmp(argv[i], "--hidden")) show_hidden = 1;
        else if (!strcmp(argv[i], "--pos") && i + 1 < argc) sscanf(argv[++i], "%d,%d", &posx, &posy);
        else if (!strcmp(argv[i], "--show-help")) show_help = 1;
        else if (!strcmp(argv[i], "--help-sec") && i + 1 < argc) show_help = 1, help_sec = atoi(argv[++i]) % HS_N;
        else if (!strcmp(argv[i], "--show-about")) show_help = 2;
        else if (!strcmp(argv[i], "--op") && i + 1 < argc && nops < 64) ops[nops++] = argv[++i];
        else { fprintf(stderr, "usage: niblink-gui [--dev PATH] [--rate 9600|15360] [--connect] [--hidden]\n"
                       "       [--upload FILE] [--download LEVEL:FILE] [--shot FILE.png] [--entries FILE]\n"
                       "       [--op drop:L|copy:L|paste:TEXT|store:NAME|swap|eval|clear|sleep|\n"
                       "             list|up|home|cd:NAME|rcl:NAME|purge:NAME|crdir:NAME|clock|tget:NAME|vput:FILE|capsave:FILE|pictsave:FILE|ren:OLD:NEW|vget:NAME|port:N|pget:N:LIB|pget:N:NAME|pinst:N:FILE|pmove:K:LIB|NAME:M|pcopy:K:NAME:M|cancel:MS]... (tests)\n");
               return 1; }
    }
    /* macOS: Ctrl-click = right click, Cmd-click toggles a row, Shift-click a range (user);
       elsewhere Ctrl-click toggles (sel_click) */
    SDL_SetHint(SDL_HINT_MAC_CTRL_CLICK_EMULATE_RIGHT_CLICK, "1");
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");   /* the click that activates the window counts */
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    win = SDL_CreateWindow("NibLink", WIN_W, WIN_H, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (win && posx >= 0)
        SDL_SetWindowPosition(win, posx, posy), SDL_SetWindowAlwaysOnTop(win, true);
    ren = win ? SDL_CreateRenderer(win, NULL) : NULL;
    if (!ren) {
        fprintf(stderr, "window/renderer: %s\n", SDL_GetError());
        return 1;
    }
    SDL_SetRenderVSync(ren, 1);         /* (the main window only: one wait per frame) */
    gw[GW_MAIN].win = win;
    gw[GW_MAIN].ren = ren;
    gw[GW_MAIN].density = SDL_GetWindowPixelDensity(win);
    gw[GW_MAIN].ctx = nk_sdl_init(win, ren, nk_sdl_allocator());
    use_win(&gw[GW_MAIN]);
    gw_ontop = posx >= 0;
    setup_fonts();
    w_start();
    char cli_dev[512];
    snprintf(cli_dev, sizeof cli_dev, "%s", devedit);  /* --dev wins over the saved one */
    if (!getcwd(pcdir, sizeof pcdir))
        snprintf(pcdir, sizeof pcdir, "/");
    char cwd[sizeof pcdir];
    snprintf(cwd, sizeof cwd, "%s", pcdir);
    evlog = getenv("NL_EVLOG") != NULL;
    bkdir_default();
    prefs_load();
    SDL_LockMutex(W.mu);
    W.stk_text = stw.open;              /* the levels' text only with the stack window */
    SDL_UnlockMutex(W.mu);
    theme_apply();
    syms_load(ent_arg);
    if (shot || posx >= 0) {            /* test runs: files in the current directory, backups below it */
        snprintf(pcdir, sizeof pcdir, "%s", cwd);
        snprintf(bkdir, sizeof bkdir, "%s/backups", cwd);
        bkask = 0;
        bkname[0] = 0;
        nbkconn = 0;
        bksel_store = bksel_home = 1;
        bksel_mask = ~0ULL;
        prefs_frozen = 1;
        srvquit = pchidden = upstr = dlnoext = 0;   /* (the defaults; op set:NAME, memlines:N) */
        memlines = 4;
    }
    if (cli_dev[0])
        snprintf(devedit, sizeof devedit, "%s", cli_dev);
    pc_scan(pcdir);
    scan_devs();
    {                                   /* no device, or the saved one is gone: one USB adapter is it */
        int have = !strcmp(devedit, NL_VPORT);
        for (int i = 0; i < ndev && !have; i++)
            have = !strcmp(devedit, devs[i]);
        if (!have && !cli_dev[0] && (!devedit[0] || usb_dev(devedit)))   /* (a typed device stays) */
            dev_autopick();
    }
    snprintf(W.status, sizeof W.status, "not connected");
    if (!strcmp(devedit, NL_VPORT))     /* the virtual cable last time: open again (a new device) */
        vport_select();
    dev_custom = devedit[0] && strcmp(devedit, NL_VPORT) && strcmp(devedit, W.vname);   /* a device not in the list: custom */
    for (int i = 0; i < ndev && dev_custom; i++)
        if (!strcmp(devedit, devs[i]))
            dev_custom = 0;
    if (autoconnect)
        req(OP_CONNECT);
    if (ul_arg)
        upload(ul_arg);
    if (dl_arg) {
        long lv = strtol(dl_arg, &dl_arg, 10);
        if (*dl_arg == ':') {
            wreq_t r;
            memset(&r, 0, sizeof r);
            r.op = OP_DOWNLOAD;
            r.level = lv;
            snprintf(r.path, sizeof r.path, "%s", dl_arg + 1);
            submit(&r);
        }
    }
    Uint32 cancel_ms = 0;
    int ops_rest = nops ? 0 : -1, ops_started = 0;      /* test ops start after the connect */
    Uint64 cancel_t = 0;
    int idle_frames = 0;
    char last_status[300] = "";
    while (!quit_app) {
        pv_log = shot != NULL;
        if (shot) {                     /* test runs: the status lines on stderr */
            SDL_LockMutex(W.mu);
            if (strcmp(last_status, W.status)) {
                snprintf(last_status, sizeof last_status, "%s", W.status);
                fprintf(stderr, "status: %s\n", last_status);
            }
            if (W.clip)
                fprintf(stderr, "clip: %s\n", W.clip);
            SDL_UnlockMutex(W.mu);
        }
        if (!ops_started && ops_rest == 0 && !w_busy()) {
            ops_started = 1;
            ops_rest = test_ops(0, &cancel_ms);
            cancel_t = SDL_GetTicks() + cancel_ms;
        } else if (ops_started && ops_rest >= 0 && SDL_GetTicks() >= cancel_t) {   /* cancel:MS */
            fprintf(stderr, "test: cancel\n");
            w_cancel();
            ops_rest = test_ops(ops_rest, &cancel_ms);
            cancel_t = SDL_GetTicks() + cancel_ms;
        }
        if (ops_wait && !w_busy() && !rs.open && SDL_GetTicks() >= ops_wake) {   /* (a Restore dialog: its auto run first) */
            int k = ops_wait;
            ops_wait = 0;
            ops_rest = test_ops(k, &cancel_ms);
            cancel_t = SDL_GetTicks() + cancel_ms;
        }
        test_input();
        SDL_Event e;
        static SDL_Event held;          /* a button event kept for the next frame */
        static int have_held;
        int have, buttons = 0;
        if (have_held) {
            e = held;
            have = 1;
            have_held = 0;
        } else
            have = SDL_WaitEventTimeout(&e, w_busy() ? 50 : 200);
        gw_sync();
        for (int k = 0; k < GW_N; k++)
            if (gw[k].win)
                nk_input_begin(gw[k].ctx);
        while (have) {
            /* one mouse button change per frame: a quick tap (down + up in the same frame)
               would leave Nuklear only the release, and the press would be lost */
            if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                if (buttons++) {
                    held = e;
                    have_held = 1;
                    break;
                }
            }
            use_win(gw_of(&e));
            if (e.type == SDL_EVENT_MOUSE_MOTION || e.type == SDL_EVENT_WINDOW_MOUSE_ENTER)
                mouse_win = SDL_GetWindowFromEvent(&e);
            if (e.type == SDL_EVENT_QUIT || (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && gcur == &gw[GW_MAIN]))
                quit_app = 1;
            else if (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
                gw_closed((int)(gcur - gw));
            else if (e.type == SDL_EVENT_SYSTEM_THEME_CHANGED && theme_mode == TH_AUTO)
                theme_apply();
            else if (e.type == SDL_EVENT_DROP_FILE && e.drop.data && W.connected && !w_busy())
                upload(e.drop.data);
            else
                key_event(&e);
            have = SDL_PollEvent(&e);
        }
        for (int k = 0; k < GW_N; k++)
            if (gw[k].win)
                nk_input_end(gw[k].ctx);
        use_win(&gw[GW_MAIN]);
        int w, h;
        SDL_GetWindowSize(win, &w, &h);
        frame(w, h);
        if (pc_dirty && !w_busy()) {    /* downloads done: show the new files */
            pc_dirty = 0;
            pc_scan(pcdir);
        }
        {                               /* wait cursor while the HP works */
            static SDL_Cursor *cw, *cd;
            static int was = -1;
            int b = w_busy();
            if (!cw) {
                cw = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_PROGRESS);
                cd = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
            }
            if (b != was && cw && cd)
                SDL_SetCursor(b ? cw : cd);
            was = b;
        }
        gw_render();
        int drawn[GW_N] = { 1 };
        for (int k = 1; k < GW_N; k++)  /* (a window closed in the main frame is drawn no more) */
            if (gw[k].win && gw_want(k)) {
                drawn[k] = 1;
                int sw, sh;
                use_win(&gw[k]);
                SDL_GetWindowSize(win, &sw, &sh);
                gw_draw(k, sw, sh);
                nk_sdl_update_TextInput(ctx);
                gw_render();
            }
        use_win(&gw[GW_MAIN]);
        if (shot_at && SDL_GetTicks() >= shot_at) {
            shot_at = 0;
            fprintf(stderr, "%s: %s\n", shot_at_file, save_shots(shot_at_file) ? "saved" : SDL_GetError());
        }
        if (shot && !w_busy() && !rs.open && !dlq.n && ops_rest < 0 && !ops_wait && iin >= nin && ++idle_frames > 4) {
            int ok = save_shots(shot);
            fprintf(stderr, "%s: %s\n", shot, ok ? "saved" : SDL_GetError());
            quit_app = 1;
        } else if (w_busy())
            idle_frames = 0;
        for (int k = 0; k < GW_N; k++)
            if (gw[k].win && drawn[k])
                SDL_RenderPresent(gw[k].ren);
    }
    for (int k = 1; k < GW_N; k++)
        if (gw[k].win)
            gw_close(k);
    w_cancel();
    SDL_LockMutex(W.mu);
    int conn = W.connected && !W.dbs.live;
    SDL_UnlockMutex(W.mu);
    if (srvquit && conn) {   /* Settings: the HP's server ends with NibLink (asleep: woken first) */
        wreq_t r;
        memset(&r, 0, sizeof r);
        r.op = OP_QUIT;
        SDL_HideWindow(win);
        w_submit(&r);
        for (Uint64 t = SDL_GetTicks(); w_busy() && SDL_GetTicks() - t < 12000;)
            SDL_Delay(20);
    }
    w_stop();
    if (!shot && posx < 0)              /* test runs keep the user's prefs */
        prefs_save();
    nk_sdl_shutdown(ctx);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    free(pcl);
    return 0;
}
