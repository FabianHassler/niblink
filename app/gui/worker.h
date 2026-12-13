/* worker.h: all HP calls on one thread with a request queue. The UI thread submits, never blocks,
 * and reads the shared state under W.mu. One serial port: the worker runs one request at a time. */
#ifndef WORKER_H
#define WORKER_H
#include <SDL3/SDL.h>
#include "niblink.h"
#include "hpdir.h"

enum { OP_CONNECT, OP_DISCONNECT, OP_SLEEP, OP_QUIT, OP_BAUD, OP_STACK, OP_LIST, OP_UPLOAD, OP_DOWNLOAD, OP_RUN, OP_COPY, OP_PASTE,
       OP_CD, OP_RCL, OP_PURGE, OP_VGET, OP_PORT, OP_PINST, OP_PGET, OP_VPUT, OP_PMOVE,
       OP_TREE, OP_XFER, OP_PEEK, OP_ORD, OP_BACKUP, OP_RESTORE, OP_PLIST, OP_DBG, OP_LIBCMDS, OP_REN, OP_CLOCK, OP_PRINT, OP_PICT, OP_TGET, OP_KINSTALL,
       OP_IBACKUP, OP_VIEWS, OP_TIM, OP_MEM, OP_SCREEN, OP_NLSWITCH };   /* OP_VIEWS: OP_STACK + OP_LIST in one batch; OP_TIM: Hack's TIM on level 1 */
/* OP_IBACKUP: incremental backup into the folder path for calculator label (move HOME, mask ports, to 1 = full;
   over 1 = no "doesn't look like" check; tn > 0: then all but the newest tn backups of it deleted) */
/* OP_CONNECT kermit 1 (a Connect click): no NIBLINK, then the HP's Kermit server (kermit_go);
   OP_KINSTALL: level = the port to install NIBLINK into (W.kask answered), to 1 = the GX light one
   OP_NLSWITCH: a GX's NIBLINK in its port replaced by the other kind (full <-> light) */
/* OP_TGET: a variable (idlen > 0, id) or stack level (level) as an ASCII transfer file (path) */
/* OP_DBG: wreq.sub; DBG_START: the object on stack level 1 (as EVAL), (idlen > 0) the variable id
   of the current directory, in place, or (libnum >= 0) library command libnum/level in port to (ROMPTR@; checked
   against its link table);
   DBG_SET: wreq.regs; DBG_WRITE: wreq.nprog nibbles (wreq.prog) to address wreq.level (-1 PC, -2 the
   block: tests; never into nlDBG); DBG_RUN: Into until PC is one of wreq.bp (checked on the PC,
   ROM too; Cancel stops it); DBG_MEM: the views read
   again (W.dbg.vq: the GUI changed them) */
/* RPL mode (a secondary starts in it): DBG_INTO/OVER/OUT = IN / SST / the rest of the stream, DBG_SKIP
   = past the next object, DBG_SEMI the rest of the stream skipped, DBG_EXEC level 1 run as the next
   object; DBG_MODE: wreq.level 1 = RPL (at =Loop), 0 = ML; DBG_NOIN: wreq.level 1 = Into never
   enters a secondary; DBG_DUMP: wreq.level 1 = the first local frame, 2 = the first loop onto the
   stack (SDB's shifted LAMS / LOOPS). OVER/OUT with breakpoints: Into steps until back (or a hit) */
/* DBG_FIND: wreq.label = a library command's name, looked up in the attached libraries' hash tables
   (ROMPTAB); level 0: the result to W.dbg.found (Break), 1: Run with it as one more breakpoint */
/* DBG_HOOK: a hook at wreq.addr set (level 1) or removed (0); DBG_GO stops at the hooks (none: the
   program runs on, the session ends); DBG_RELEASE: the hooks back, the program runs on (session over) */
enum { DBG_START = 1, DBG_INTO, DBG_OVER, DBG_OUT, DBG_GO, DBG_ABORT, DBG_SET, DBG_MEM, DBG_WRITE, DBG_RUN,
       DBG_SKIP, DBG_MODE, DBG_SEMI, DBG_EXEC, DBG_NOIN, DBG_ENV, DBG_CONT, DBG_DUMP, DBG_FIND, DBG_CYC,
       DBG_HOOK, DBG_RELEASE };   /* DBG_CYC: level 1 count on, 0 off, 2 total to 0 */   /* DBG_CONT: ML -> RPL */   /* DBG_ENV: level 0 RSTK 1 LAMS 2 LOOPS */
/* OP_MEM (outside a debugger session): sub MEM_READ: mask nibbles at level (to: covered port k >= 2,
   address in its window), into W.mem; MEM_WRITE: the ndata nibbles in data to level; MEM_FIND: the
   ndata nibbles of data in level .. level + mask, the addresses into W.mem.found.
   OP_SCREEN: the LCD as the HP shows it (the shown grob's main lines + the menu grob) into W.scr,
   a 131 x 64 grob object */
enum { MEM_READ = 1, MEM_WRITE, MEM_FIND };
#define WMEM_MAX (1L << 20)
#define WMEM_FOUND 64
typedef struct wmem {
    int seq;                    /* bumped with every result */
    long a, n;                  /* read: n nibbles at a in nibs (malloc'ed, the worker's) */
    uint8_t *nibs;
    long found[WMEM_FOUND];     /* find: the first hits */
    int nfound, more;           /* more: hits after WMEM_FOUND */
} wmem_t;
enum { XS_PC = 1, XS_DIR, XS_PORT };                   /* OP_XFER: wreq.src */
enum { CD_ENTER = 1, CD_UP, CD_HOME, CD_TO };            /* CD_TO: up to depth wreq.to (0 = HOME) */
enum { LOCAL_SWAP = 1, LOCAL_CLEAR, LOCAL_DROP };      /* OP_CD: wreq.level */
#define WPATH_MAX 24

#define WDBG_ROMP (1UL << 24)   /* a breakpoint on ROMPTR lib cmd: WDBG_ROMP | lib << 12 | cmd */
enum { IBK_IDENTIFY = 1, IBK_AGAIN = 2 };

typedef struct wreq {
    int op;
    char dev[512];      /* connect */
    int baud;           /* connect, baud */
    int kermit;         /* connect: may try the HP's Kermit server (only a Connect click) */
    char path[1024];    /* upload source, download target (OP_VGET: the PC directory); OP_PGET: "" = to the stack */
    long level;         /* download; OP_CD: CD_*; OP_PORT, OP_PINST, OP_PGET, OP_PMOVE: port number (OP_PORT -1 = /) */
    int libnum;         /* OP_PGET, OP_PMOVE: library number, -1 = the backup object named id */
    int to, move;       /* OP_PMOVE: target port; 1 = move (purge the source), 0 = copy; OP_PEEK: to 1 = all;
                           OP_PASTE: to 1 = the stack window's command line;
                           OP_TREE: to 1 = list the ports again too (with HPDIR_CRC: their objects' CRCs) */
    unsigned char id[128];  /* OP_CD enter, OP_RCL, OP_PURGE, OP_VGET: variable name (HP chars) */
    int idlen;
    int flags;          /* list: HPDIR_* */
    uint8_t prog[512];  /* run: an RPL object (nibbles), pushed with p and EVALed with E */
    long nprog;
    char label[64];     /* run: what it does, for the status line */
    int relist;         /* run: list the directory again afterwards; 2: the path too (EVAL) */
    int user;           /* run: a user command: an error leaves the stack as the command line does */
    int local;          /* run: its effect on the stack is known, the view changes without a
                           re-read: LOCAL_SWAP, LOCAL_CLEAR, LOCAL_DROP (levels in mask) */
    uint64_t mask;      /* LOCAL_DROP: bit k = level k+1; OP_BACKUP: bit k = port k < 64 (move = HOME too) */
                        /* OP_RESTORE: path = the .zip, move = HOME 0 no, 1 variable by variable, 2 ROM
                           RESTORE; data = one RA_* byte per variable then per port object (restore.h) */
    unsigned char *data; /* paste: HP characters; OP_REN: the new name (id = the old); OP_ORD: names, each a length byte + HP characters
                            (malloc'ed, the worker frees it) */
    long ndata;
    /* OP_XFER: one object (src XS_PC: path; XS_DIR: id in the current directory, isdir;
       XS_PORT: backup id in port `level`) into port tport (>= 0) or the directory HOME/tid[0..tn-1]
       (tport -1); move: purge the source after (not XS_PC); over: the target name exists, purge
       it first (1 = PURGE, 2 = PGDIR: a directory);
       OP_VGET, OP_PGET, OP_DOWNLOAD: over 1 = replace an existing PC file (asked) */
    int src, isdir, tport, tn, over;
    unsigned char tid[WPATH_MAX][128];
    unsigned char tidl[WPATH_MAX];
    int sub;            /* OP_DBG: DBG_* */
    int noview;         /* OP_DBG steps, Run: no views read (1: registers and code only, 2: registers
                           only; Run: no views while it runs): a step of a series, not the last */
    unsigned long addr; /* OP_DBG DBG_START: != 0 = the ROM object at addr (an entry: xSIN, =DUP);
                           DBG_GO: != 0 = Go to there (it must be patchable) */
    nl_regs_t regs;     /* OP_DBG DBG_SET */
    unsigned long *bp;  /* OP_DBG DBG_RUN/DBG_FIND: the breakpoints (malloc, the worker frees it) */
    unsigned long *ro;  /* and those in covered-port commands: (lib << 12 | cmd, offset) pairs (malloc) */
    int nro;
    int nbp;
    long *skip;         /* Run: hits each breakpoint lets pass before one stops it: bp i < nsb at
                           skip[i], ro j < nsr at skip[nsb + j]; the rest 0 (malloc) */
    int nsb, nsr;
    int rsflags;        /* OP_RESTORE: the zip's flags.hp back with STOF */
    long tk;            /* set by w_submit: the request's ticket (w_done) */
    /* OP_IBACKUP: sub IBK_IDENTIFY = only which calculator it looks like (W.bkg_*), IBK_AGAIN = Back up
       again: clearly another calculator (by its contents) is backed up as that one (W.bk_used) */
} wreq_t;

/* OP_PEEK (preview): the object of a stack level (src 0, level), a variable of the current directory
   (XS_DIR, id) or a port object (XS_PORT, level = port, libnum / id); the first PV_CAP nibbles,
   to = 1: all of it. Results stay cached until a request that may change the HP runs. */
#define PV_CAP 16384
typedef struct wpeek {
    int seq;                    /* bumped with every result */
    int src, libnum, idlen;     /* what it shows (the request's key) */
    long level;
    unsigned char id[128];
    uint8_t *nibs;              /* malloc'ed; NULL on error */
    long n, size;               /* n < size: only the first n nibbles */
    char err[200];              /* "" = ok */
} wpeek_t;

/* OP_LIBCMDS (port wreq.level, library wreq.libnum): its commands, read straight from the port
   (header, hash table, link table) */
typedef struct wlibcmds {
    int seq;                    /* bumped with every result */
    int port, libnum, n;        /* n commands (link table) */
    char title[100];            /* UTF-8 */
    char (*name)[48];           /* n names, UTF-8, "" = none (hash table); malloc'ed, the worker's */
    char err[200];              /* "" = ok */
} wlibcmds_t;

/* the debugger's view (OP_DBG), under mu */
#define WDBG_CODE 160
#define WDBG_NV 8               /* views (the GUI's list): each is read once a step */
#define WDBG_VM 256             /* nibbles of a view: 32 lines of 8 (hex), 5 a stack level (RPL: 32 levels) */
#define WDBG_VL 32              /* lines of a view, at most */
enum { WV_ADDR, WV_D0, WV_D1, WV_PC };
#define WDBG_SO 48                    /* a level's object: C%% (47 nibbles) whole */
#define WDBG_ENVN 12            /* LAMS / LOOPS: entries read */
/* a view (set by the GUI under mu): where, how */
typedef struct wview {
    int kind;                   /* WV_ADDR: a; WV_D0, WV_D1, WV_PC: that register's value */
    int ptr;                    /* WV_ADDR: a is the address of a 5 nibble RAM pointer (@TEMPTOP): the view is where it points */
    int rpl, lines;             /* RPL (D1: the stack's levels; else the object stream) or hex; 1 .. WDBG_VL */
    unsigned long a;
} wview_t;
typedef struct wvres {          /* what the worker read for a view */
    wview_t q;                  /* the request as read (RPL mode applied) */
    unsigned long ra;           /* its address, resolved */
    long n;                     /* nibbles in m[]: hex 8 a line, RPL stream 8 a line, stack 5 a level */
    uint8_t m[WDBG_VM];
    int hasso;                  /* so[] read: a stack view (RPL D1) */
    uint8_t so[WDBG_VL][WDBG_SO];   /* each level's object */
} wvres_t;

typedef struct wdbg {
    int live;                   /* a session runs: other HP requests are refused */
    int seq;                    /* bumped with every new view */
    nl_regs_t r;
    long base, catchp, steps;
    int cycon, cycpart;         /* ML cycles counted (Next/Out/Run step then); something ran uncounted */
    long long cyc, cyclast;     /* quarter cycles: total, the last operation */
    unsigned long codeaddr;     /* code[] = WDBG_CODE nibbles from here (= PC) */
    uint8_t code[WDBG_CODE];
    wview_t vq[WDBG_NV];        /* set by the GUI (a new session starts with D0, D1, PC): the views */
    int nvq;
    wvres_t vw[WDBG_NV];        /* read for vq[] (the request in each .q: a stale result differs) */
    int nvw;
    uint8_t rm[2][8];           /* the 8 nibbles at D0 and D1 (the registers' lines; taken from a view when it holds them) */
    int ok;                     /* code[] and the views valid */
    unsigned long prev[8];      /* PCs before the last steps (newest first, 0 = none) */
    int rmode, rfin, rbad;      /* RPL mode; the debuggee finished; the RPL state lost (Abort) */
    int nk;                     /* RPL: the next object's kind (NL_NK_*) */
    int bank;                   /* HP49G: the flash bank in view 2 (nl_dbg_bank; 0: not a 49) */
    int rnoin;                  /* RPL: Into never enters a secondary */
    long rerr;                  /* RPL: the error an object raised (0 none) */
    unsigned long rs[8];        /* RPL mode: the return stack, level 1 first (code[] is the stream at I) */
    int env;                    /* set by the GUI: the right pane shows 0 RSTK, 1 LAMS, 2 LOOPS (read then) */
    int nlam;                   /* LAMS: entries, topmost frame first, 1GETLAM first in a frame */
    struct { int frame; unsigned long prot, name, ob, fa; uint8_t nm[24], val[WDBG_SO]; } lam[WDBG_ENVN];
    unsigned long env0;         /* TEMPENV at the session's start: its frames (the debugger's, the caller's)
                                   are hidden in LAMS (lam[].fa = a frame's address) */
    int nloop;                  /* LOOPS: topmost first */
    unsigned long loop[WDBG_ENVN][3];   /* protection, index, stop */
    unsigned long found;        /* DBG_FIND level 0: WDBG_ROMP | lib << 12 | cmd, 0 = not found */
    int foundseq;               /* bumped with each DBG_FIND level 0 answer */
    unsigned long bpmap[2 * 32];    /* Run: TEMPOB breakpoints a GC moved, old new pairs (the GUI's list) */
    int nbpmap, bpmapseq;
    struct { unsigned long a; int ml, comp; long hits; } hk[NL_DBG_HOOKN];   /* the session's hooks */
    int nhk;
    struct { unsigned long a, off; long n; } hits[64];  /* Run: hits per breakpoint (a, off -1; covered:
                                       lib << 12 | cmd, offset), at their addresses after the bpmap */
    int nhits, hitseq;
    int rown, jtaken;           /* RSTK: the debuggee's own levels; leftovers it popped (jlast the last) */
    unsigned long jlast;
    struct { unsigned long a, n, rc; } cp[8];  /* TEMPOB copies of ROMPTR commands Into entered (covered
                                       ports: ROMPTR@'s): start, length, lib << 12 | cmd; newest first */
    int ncp;
} wdbg_t;

#define WSTK_MAX 16
#define WQ 64            /* queued requests (multi-file uploads) */

typedef struct stklevel {
    unsigned prolog;
    long size;          /* nibbles */
    char text[200];     /* first line as the HP's stack display shows it (UTF-8), "" unknown */
} stklevel_t;

struct worker {
    SDL_Mutex *mu;
    /* shared state, under mu */
    int connected, busy;
    int asleep;                 /* DEEP (Z, or 5 min without a command): the next request wakes it */
    int lost;                   /* the connection broke (no beacon, the line failed): Reconnect */
    int want_rate;              /* the rate chosen in the GUI; DEEP falls back to 9600 */
    Uint64 last;                /* ticks of the last finished HP command */
    int rate;
    char status[300];
    int status_err;
    char vname[64];             /* the virtual serial cable's device while open (else "") */
    int emu;                    /* connected through the virtual cable (an emulator: no TIM) */
    char opname[32];
    long done, total;           /* progress of the running transfer; total 0: none */
    long depth;                 /* stack depth, -1 unknown */
    stklevel_t stack[WSTK_MAX]; /* levels 1..min(depth, WSTK_MAX) */
    hplist_t dir;
    int dir_valid;
    hplist_t tree;              /* OP_TREE: HOME's whole tree (Move/Copy to ... picker) */
    int tree_valid;
    hpports_t ports;            /* listed with HOME (/) and inside a port */
    int ports_valid;
    int port;                   /* -1: a directory; n: the listing is /portn (the HP stays in HOME) */
    int stk_stale, dir_stale;   /* a Cancel skipped the refresh: the view may be old */
    char pathv[WPATH_MAX][130]; /* current directory below HOME (UTF-8 names) */
    int pathn;                  /* -1 unknown, 0 = HOME */
    char *clip;                 /* copy: text for the clipboard (UTF-8), the UI takes it */
    int stk_text;               /* the stack window is open: read the levels' text too (else depth, types, sizes) */
    int cmd_back;               /* OP_PASTE as the command line: Invalid Syntax, the UI gives the line back */
    wpeek_t pv;                 /* OP_PEEK: the last result (pv.nibs belongs to the worker) */
    wdbg_t dbg;                 /* OP_DBG */
    wmem_t mem;                 /* OP_MEM */
    uint8_t *scr;               /* OP_SCREEN: the grob (nibbles), malloc'ed */
    long nscr;
    int scr_seq;
    nl_syms_t *syms;            /* the GUI's entry names (set once at the start): SDB's tables */
    wlibcmds_t lc;              /* OP_LIBCMDS */
    uint8_t *cap;               /* OP_PRINT, OP_PICT: the picture as a grob object (nibbles), malloc'ed */
    long ncap;
    int cap_seq;                /* bumped with every new picture (a print: with every band) */
    int cap_bands;              /* OP_PRINT: bands of the print so far (8 = the whole screen) */
    int cap_listen;             /* OP_PRINT runs: waiting for prints */
    char cap_src[24];           /* "print", "PICT" */
    int bkwarn;                 /* OP_IBACKUP stopped: the HP doesn't look like calculator bkw_name */
    char bkw_name[64], bkw_other[64];   /* ... bkw_pct % of it matches; bkw_other: the best other match */
    int bkw_pct, bkw_opct;      /* bkw_pct -2: bkw_name is a new name, the HP looks like bkw_other */
    char bkg_name[64];          /* OP_IBACKUP IBK_IDENTIFY: the calculator the HP looks like ("" none) */
    int bkg_pct, bkg_seq;       /* ... how much of it matches; bumped with every answer */
    char bk_used[64];           /* OP_IBACKUP IBK_AGAIN switched to this calculator */
    int bk_used_seq;
    int kprompt;                /* connect waits for the Kermit server: right-shift + right arrow */
    int kermit;                 /* the Kermit server is open (the port dialog is up) */
    int xserv;                  /* ... and it is the HP49G's XModem server */
    int kask;                   /* NIBLINK is missing: the GUI asks for the port (kports) */
    nl_kport_t kports[NL_KPORTS];
    int nkports, kbaud, kflags; /* ... and the connect's rate and listing flags for after it */
    /* private */
    SDL_Thread *th;
    SDL_Condition *cv;
    wreq_t q[WQ];
    int qn, qh, quit;
    nl_t hp;
    nl_dbg_t dbs;
    Uint32 wake_event;
    long ntk, tkdone;           /* tickets given out; all up to tkdone finished or dropped (under mu) */
    long cur, dropto;           /* the running request's ticket (0 none); a Cancel dropped those
                                   queued after cur up to dropto */
};
extern struct worker W;

void w_start(void);                 /* thread + a SDL user event registered for state changes */
void w_stop(void);
int w_submit(const wreq_t *r);      /* 0 = queued, -1 = full */
long w_submit_tk(const wreq_t *r);  /* the same, returns its ticket (> 0) or -1 = full */
int w_done(long tk);                /* 1: request tk finished or was dropped (Cancel, a newer preview) */
void w_cancel(void);                /* stop the running transfer, drop the queued requests */
int w_busy(void);

#endif
