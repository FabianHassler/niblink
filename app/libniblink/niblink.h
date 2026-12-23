/* libniblink: PC side of the NIBLINK server (NLSRV; its protocol: srv/nlcore.a).
 *
 * Plain C99, libc only, no globals, no exit(). Every function returns NL_OK (0) or a negative
 * NL_E* code and leaves a text in hp->msg (functions without an nl_t take a msg buffer).
 * Calls block (poll with timeouts); run them in a worker thread from a GUI loop,
 * one call at a time per nl_t.
 *
 * Nibble arrays: one nibble (0..15) per byte, in memory order, like the .nib files in corpus/
 * files and lists. Buffers returned by nl_* are malloc'ed: free() them. */
#ifndef NIBLINK_H
#define NIBLINK_H

#include <stddef.h>
#include <stdint.h>

enum {
    NL_OK = 0,
    NL_ERR = -1,        /* other error */
    NL_EIO = -2,        /* OS error on the port: the line is lost */
    NL_ETIMEOUT = -3,   /* no reply in time */
    NL_EHP = -4,        /* RPL error on the HP: hp->hperr */
    NL_EUNKNOWN = -5,   /* obsize: prolog unknown */
    NL_ENOMEM = -6,
    NL_EPROTO = -7,     /* wrong status byte / CRC */
    NL_ECANCEL = -8,    /* stopped by hp->cancel; the HP is in a clean state again */
    NL_EFILE = -9       /* OS error on a PC file (the line is fine) */
};

#define NL_MSGLEN 256
/* nl_open's device name for the virtual serial cable: a virtual serial port (pty) whose other end
   (nl_t vname, e.g. /dev/ttys013) the emulator opens (Emu48's wire setting) */
#define NL_VPORT "virtual"
const char *nl_vport_name(void);    /* the virtual cable's device once made ("" before): kept open */
int nl_vport_make(char *msg);       /* make it now (no connection; msg: NL_MSGLEN or NULL); NL_OK if there */
void nl_vport_pace(int on);         /* 1: the cable paced as an 8N1 line at the link rate (nl_speed), both ways */
#define NL_DEVLEN 64
int nl_port_list(char (*out)[NL_DEVLEN], int max);  /* the serial devices there now (nl_port_*.c) */
#define NL_PENDMAX 8192

/* addresses of the HP side: GX; nl_ram() gives the connected model's */
#define NL_DSKTOP 0x806F8
#define NL_SIZEOUT 0x802A0
#define NL_RATE 0x80297
#define NL_LIB 0x6BB      /* NIBLINK */
#define NL_DRAW 2        /* its NlDraw: ROMPTR 6BB 2 */

/* Progress of the long transfers (nl_put_z/nl_upload/nl_install, nl_get, nl_read_z, nl_dump): called from
 * the thread running the call, between chunks, with done <= total in nibbles (put: nibbles on the wire).
 * Cancel: set hp->cancel = 1 from any thread; the running call returns NL_ECANCEL at the next check
 * (between chunks and every 0.25 s while waiting for the HP; a streaming call first lets the HP
 * finish its stream: quiet 0.5 s, as after a timeout). An E canceled while the HP runs the
 * program leaves its reply due (nl_busy): the next command waits for it first (cancelable). nl_open keeps callback and cancel flag; the library never clears the flag: the caller
 * resets it before starting a call. */
typedef void (*nl_progress_t)(void *ud, long done, long total);

typedef struct nl {
    nl_progress_t progress;     /* NULL: none */
    void *pud;
    volatile int cancel;
    int fd;
    char vname[64];         /* ... and its device (/dev/ttys013): for the emulator's setting */
    int rate;               /* PC side rate */
    long st_req, st_out, st_in; /* statistics: requests sent, bytes out, bytes in (never reset) */
    int misses;             /* beacon windows missed while waking */
    int wmodel;             /* the last W's reply "!" model CRC: nl_model's id (0: an older NIBLINK, "!" only) */
    unsigned wcrc;          /*   the CRC stored at the end of the HP's NIBLINK (0: not in ROMPTAB) */
    int wlite;              /*   W's letter 'g': the GX light NIBLINK (no r, p raw); wmodel is 'G' */
    int hperr;              /* HP error number after NL_EHP */
    int late;               /* a reply is still due (canceled or timed out): the next frame waits */
    int lateerr;            /* that reply was an error (number in hperr): the program ended with it */
    int dirty;              /* a command was canceled: wait for the quiet before the next one */
    int nocancel;           /* nl_hold: Cancel waits until the next E is sent */
    int loud;               /* the next nl_exec redraws the HP screen (user actions); else frozen */
    int drops;              /* nl_drop_later: levels the next nl_exec drops first (any other frame: own p + E) */
    int batch;              /*   nl_exec's own frames: they don't send the drops */
    char msg[NL_MSGLEN];
    uint8_t pend[NL_PENDMAX];   /* bytes read ahead */
    size_t pendn;
    uint8_t rsb[1024];          /* the last frame (up to 1 KB): sent again once when the HP answers */
    size_t rsn;                 /*   its first status with C (rejected before it acted: a CRC or */
    int rsarm;                  /*   byte timeout); rsarm: its first status is still to come */
    long st_rs;                 /* statistics: frames sent again */
} nl_t;

/* ---- helpers without a connection ---- */
unsigned nl_crc(const uint8_t *nibs, size_t n, unsigned c);   /* HP hardware CRC, per nibble */
size_t nl_nibs_to_bytes(const uint8_t *nibs, size_t n, uint8_t *out);   /* (n+1)/2 bytes */
size_t nl_bytes_to_nibs(const uint8_t *b, size_t nbytes, size_t n, uint8_t *out);  /* min(n, 2*nbytes) */
void nl_num_nibs(unsigned long v, uint8_t out[6]);            /* 5 nibbles + 0, low first */
unsigned long nl_nibs_num(const uint8_t *d);                  /* 5 nibbles */
/* size in nibbles of the object at n[i] (n has len nibbles); NL_EUNKNOWN, NL_ERR; msg may be NULL */
int nl_obsize(const uint8_t *n, long len, long i, long *size, char *msg);
int nl_real_nibs(long long v, uint8_t out[21]);                /* real of a whole 0 <= v < 1e12 */
int nl_real_scaled(long long v, int k, uint8_t out[21]);       /* real v / 10^k, 0 <= v < 1e12 */
/* HP 82240B printer graphics (PRLCD, or ON+1 with flag -34 set: the HP prints its display over the
   wire): ESC n + n column bytes (bit 0 = top) per band of 8 rows, CR LF between. Fed byte by byte
   into g, a 131 x 64 grob's rows (34 nibbles each, bit 0 = leftmost). Feed returns 1 when a band
   ended; band = 8: the whole screen. */
typedef struct nl_prt { int st, n, col, band; uint8_t g[64 * 34]; } nl_prt_t;
void nl_prt_init(nl_prt_t *p);
int nl_prt_feed(nl_prt_t *p, uint8_t b);
long nl_grob_obj(int w, int h, const uint8_t *rows, uint8_t *out);   /* the object; out: 20 + h*rn nibbles */
int nl_read_hpfile(const char *path, uint8_t **nibs, long *n, char *msg);   /* HPHP48- file */
/* an HP binary file's header: HPHP48-x (HP48) or HPHP49-x (HP49G) */
int nl_hphead(const void *h, size_t n);
/* the same from an HP binary file's bytes in memory; what = its name for msg */
int nl_hpfile_mem(const uint8_t *b, size_t sz, uint8_t **nibs, long *n, const char *what, char *msg);
/* an HP binary file's 8-byte header for a model: HPHP49-C (the HP49G's Kermit takes no other), else
   HPHP48-R */
const char *nl_hpfile_head(int model);
int nl_write_hpfile(const char *path, const uint8_t *nibs, long n, int model, char *msg);

/* ---- .zip, stored entries only (nl_zip.c) ---- */
unsigned long nl_crc32(unsigned long c, const uint8_t *b, size_t n);
typedef struct nl_zip nl_zip_t;
int nl_zip_create(nl_zip_t **z, const char *path, char *msg);
int nl_zip_add(nl_zip_t *z, const char *name, const uint8_t *data, size_t n, char *msg);
int nl_zip_add_hp(nl_zip_t *z, const char *name, const uint8_t *nibs, long n, int model, char *msg); /* .hp file */
/* keep 0 (or an earlier error): the file is removed */
int nl_zip_close(nl_zip_t *z, int keep, char *msg);
typedef struct nl_zent {
    char name[256];
    const uint8_t *data;    /* into nl_zread_t.buf */
    size_t size;
    int stored, crcok;      /* stored = method 0 (else data is unusable); crcok = CRC-32 matches */
} nl_zent_t;
typedef struct nl_zread {
    uint8_t *buf;
    nl_zent_t *e;
    int n;
} nl_zread_t;
int nl_zip_read(const char *path, nl_zread_t *zr, char *msg);   /* the whole file; nl_zip_free */
void nl_zip_free(nl_zread_t *zr);

/* ---- F3 (link/f3.py format) ---- */
/* near-optimal parse, same output as link/f3opt (chain 256 = its default): tokens only */
int nl_f3_encode(const uint8_t *d, long n, uint8_t **out, long *outn, int chain);
typedef struct nl_f3dec {
    long n;             /* -1 until the header is in */
    uint8_t *out;
    long len;
    int done, own;
    int st;
    unsigned long val;
    int sh;
    long a, ln, last;
    const char *err;    /* set on a bad stream */
} nl_f3dec_t;
/* n >= 0: stream without header, decoded into buf (n nibbles, may be NULL if n == 0).
 * n < 0: 5-nibble header first, buffer allocated (free with nl_f3dec_free unless taken). */
void nl_f3dec_init(nl_f3dec_t *d, long n, uint8_t *buf);
int nl_f3dec_feed(nl_f3dec_t *d, unsigned nib);   /* 0, or NL_ERR (d->err); ignored once done */
void nl_f3dec_free(nl_f3dec_t *d);

/* ---- connection ---- */
int nl_open(nl_t *hp, const char *port, int baud);   /* raw 8N1, then baud (9600 or 15360) */
void nl_close(nl_t *hp);
int nl_speed(nl_t *hp, int baud);                    /* PC side only (IOSSIOSPEED; a pty ignores it) */
int nl_baud(nl_t *hp, int baud);                     /* both sides */
/* how: "awake" or "woken" (may be NULL). wait in seconds for the DEEP beacon (30) */
int nl_wake(nl_t *hp, int wait, const char **how);
int nl_beacon(nl_t *hp, double t);                  /* idle, HP asleep: 1 = a beacon '?' within t s, 0 none */
int nl_ping(nl_t *hp, double t, const char **how);     /* one W at the current rate: NIBLINK awake? */
int nl_read(nl_t *hp, long addr, long n, uint8_t *out);          /* R */
int nl_read_z(nl_t *hp, long addr, long n, uint8_t *out, long *nbytes);   /* r; out: n nibbles */
/* the same from covered port k >= 2 (addr in its window C0000..; the HP uncovers it around the read) */
int nl_read_port(nl_t *hp, long addr, long n, int port, uint8_t *out);
int nl_read_zport(nl_t *hp, long addr, long n, int port, uint8_t *out, long *nbytes);
int nl_read_any(nl_t *hp, long addr, long n, int port, uint8_t *out);  /* r, R if no room / small */
/* PC code object obj/NAME.hex with markers patched (a >= 0: #ABCDE, n >= 0: #9ABCD, else -1) */
int nl_code(int model, const char *name, long a, long n, uint8_t **out, long *len, char *msg);
/* the same with four markers: v[0] #ABCDE, v[1] #9ABCD, v[2] #8ABCD, v[3] #7ABCD (< 0: none).
 * model: the W reply's; its column of NL_OBJS (obj/NAME.sx.hex, ...; NL_ERR when NAME has none) */
int nl_code4(int model, const char *name, const long v[4], uint8_t **out, long *len, char *msg);
int nl_write(nl_t *hp, long addr, const uint8_t *data, long n);  /* nlpoke + E */

/* what differs between the HP models (nl_model.c: one row each). A new model: a row there, its
 * suffix in the Makefile's MODELS (code objects NAME.<suffix>.hex, niblink.<suffix>.lib) */
typedef struct nl_model {
    int id;                 /* W's model letter: 'G' HP48GX, 'S' HP48SX, '9' HP49G */
    const char *name;       /* "HP48GX": in messages */
    int col;                /* its column of NL_OBJS / NL_LIBS (the Makefile's MODELS order + 1; GX 0) */
    unsigned caps;          /* NL_CAP_* */
    unsigned long ram0;     /* =RAMSTART: RAM starts here; below: ROM */
    const long (*ram)[2];   /* the GX RAM cells the PC uses -> this model's (NULL: the GX's own) */
    int nram;
    const long (*rom)[2];   /* the GX ROM entries the PC uses that moved -> this model's (NULL: none) */
    int nrom;
    int nguard;             /* nl_hp.c guard[]: the first nguard ranges (I/O, bank switcher) */
    int romslot;            /* ROMPTAB: nibbles per slot */
} nl_model_t;
#define NL_CAP_ZREAD 1      /* r: compressed reads (nl_read_zport) */
#define NL_CAP_F3 2         /* p/P with a count and F3 tokens (else the n nibbles raw) */
#define NL_CAP_PARTS 4      /* nlports: a group per part (R's port byte), an address per object (HP49G) */
const nl_model_t *nl_model(int id);     /* by W's letter; 0 / unknown: the GX (an older NIBLINK) */
#define NL_MODEL(hp) nl_model((hp)->wmodel)
#define NL_LITE_OFF (NL_CAP_ZREAD | NL_CAP_F3)     /* what the GX light NIBLINK leaves out */
#define NL_HAS(hp, cap) ((NL_MODEL(hp)->caps & (cap) & ~((hp)->wlite ? NL_LITE_OFF : 0)) != 0)
#define NL_RAM0(hp) (NL_MODEL(hp)->ram0)
/* a GX RAM cell the PC side uses (NL_DSKTOP, PORT0TOP #80716, ...) on the connected model; -1 for
 * a cell not in the model's table */
long nl_ram(const nl_t *hp, long gx);
/* the same for a GX ROM entry (the address itself when it did not move; NL_FPTR: a FLASHPTR) */
long nl_rom(const nl_t *hp, long gx);
#define NL_FPTR(bank, cmd) (0x1000000L | (long)(bank) << 16 | (cmd))
#define NL_NOROM 0x2000000L     /* nl_rom: not on this model (never equals an address) */
/* the GX ROM entry gx as an RPL token on the connected model at p: its 5 nibbles, or a FLASHPTR
 * object (12); returns the count */
int nl_rom_nibs(const nl_t *hp, long gx, uint8_t *p);
int nl_depth(nl_t *hp, long *depth);
/* size (nibbles) and address of the object on a stack level (nlsize + E + R); NL_ERR if none */
int nl_level(nl_t *hp, long level, long *size, long *addr);
int nl_get(nl_t *hp, long level, uint8_t **obj, long *n);         /* nlsize + E, then r (R for small ones) */
/* :: obj nlsize ; in one p + E, then level 1 as nl_get; an error with *len -1: obj did not finish
 * (no DROP), else obj ran and left its result */
int nl_exec_get(nl_t *hp, const uint8_t *obj, long n, double timeout, uint8_t **out, long *len);
/* the same for obj's k results (levels k..1): :: obj k {}N nlsize ; one list, level k first */
int nl_exec_getn(nl_t *hp, const uint8_t *obj, long n, int k, double timeout, uint8_t **out, long *len);
/* k levels to drop: they go first in the next nl_exec's program (no p + E of their own); any
 * other frame (R, a direct E, Q ...) sends them as :: DROP ; first. nl_flush: now */
int nl_drop_later(nl_t *hp, int k);
/* a body (objects without :: ;) as :: drops body [NlDraw] ; / :: drops body [k {}N] nlsize ; (get as
 * nl_exec_getn). The body runs inline: it must not leave its :: early (case words, ?SEMI, RDROP)
 * when anything follows it */
int nl_exec_body(nl_t *hp, const uint8_t *body, long n, double timeout);
int nl_get_body(nl_t *hp, const uint8_t *body, long n, int k, double timeout, uint8_t **out, long *len);
/* nl_get_body of one result, its first cap nibbles only (a preview); *whole = its size */
int nl_get_body_cap(nl_t *hp, const uint8_t *body, long n, long cap, uint8_t **out, long *len, long *whole);
/* Hack's TIM on level 1 (srv/obj/nltim, GX/SX): runs it once (its results stay) and NOP once, both
 * timed on the HP with TIMER2; *ms = its time without the overhead. Real HP only: Emu48's timers
 * follow the host's clock. HP49G: its TEVAL (1/8192 s ticks, TEVAL's own overhead included) */
int nl_tim(nl_t *hp, double timeout, double *ms);
/* the stack in one batch: nlvars' stack table (as nl_table NL_VSTACK: the depth is tn / 8) and,
 * text: nlpeek's list of strings (*peek, NULL when it failed); one p + E, R, r; the drop is held */
int nl_stack_view(nl_t *hp, int text, uint8_t **tab, long *tn, uint8_t **peek, long *pn);
/* the same after pre (a program or code, run first in the same batch; hp->loud: NlDraw right after
 * it). An error with *tn -1: pre (or nlvars) failed, nothing of ours is on the stack */
int nl_stack_after(nl_t *hp, const uint8_t *pre, long npre, int text, uint8_t **tab, long *tn,
                   uint8_t **peek, long *pn);
/* the views after an action in one batch: [pre NlDraw] the stack table, nlpeek's texts, PATH, a
 * variable table (nlvars vflags/vroot as nl_table; vflags -1: none); stack 0: no stack table and
 * texts. The results malloc'ed
 * (nl_view_free): tab/tn as nl_stack_view, peek (list), path (PATH's list object), vars/vn. An
 * error: tn -1 = pre (or the first nlvars) failed, nothing of ours left; part = only the stack
 * table came, or (no pre) nothing: the caller reads the rest on its own */
typedef struct nl_viewq { const uint8_t *pre; long npre; int stack, text, path, vflags; long vroot; } nl_viewq_t;
typedef struct nl_view { uint8_t *tab, *peek, *path, *vars; long tn, pn, pathn, vn; int part; } nl_view_t;
int nl_view(nl_t *hp, const nl_viewq_t *q, nl_view_t *v);
void nl_view_free(nl_view_t *v);
int nl_flush(nl_t *hp);
int nl_run_get(nl_t *hp, const unsigned long *cmd, int k, uint8_t **out, long *len);   /* nl_run + get */
/* p: tok/ntok = given F3 tokens; tok NULL and !raw: encoded here; raw: one literal run */
int nl_put_z(nl_t *hp, const uint8_t *obj, long n, const uint8_t *tok, long ntok, int raw, long *sent);
int nl_put(nl_t *hp, const uint8_t *obj, long n);                 /* raw literal run */
int nl_upload(nl_t *hp, const uint8_t *obj, long n, int z, long *sent);
/* P: obj (a library or backup object, >= 10 nibbles) straight behind port k's (k >= 1) end of
 * storage, no copy in main RAM; F3 when z and smaller. The caller checks n + 5 free there. */
int nl_upload_port(nl_t *hp, const uint8_t *obj, long n, int z, int port, long *sent);
/* a backup object (as :n:name STO makes it: 02B62, name, obj, CRC BINT) in *out (free()) */
int nl_backup(const unsigned char *id, int idlen, const uint8_t *obj, long n, uint8_t **out, long *nout);
/* E: timeout s (600); send/sendlen: bytes put on the wire delay s after E */
int nl_eval(nl_t *hp, double timeout, const uint8_t *send, size_t sendlen, double delay);
/* An object put with p and its E belong together: a Cancel between them would leave the object
 * on the user's (visible) stack. nl_hold: Cancel waits until the next E is sent (a failed put
 * also ends the hold); the wait for E's reply can be canceled again (then nl_busy).
 * nl_exec = nl_hold + nl_put + nl_eval. */
void nl_hold(nl_t *hp);
/* NIBLINK's screen (title + stack) drawn now: after connect and wake (the screen is frozen) */
int nl_draw(nl_t *hp);
int nl_exec(nl_t *hp, const uint8_t *obj, long n, double timeout);
/* p + E of :: cmd[0] .. cmd[k-1] ; (k <= 16 ROM addresses or other 5-nibble pointers) */
int nl_run(nl_t *hp, const unsigned long *cmd, int k);
/* the HP's text of error num (GETTHEMESG: ROM or library message; #70000 = the DOERR text) in
 * HP characters, at most max bytes; *len 0 if it is not a string */
int nl_errmsg(nl_t *hp, int num, unsigned char *out, int max, int *len);
/* nlvars (srv/obj/nlvars.a): its table (format there) in *out (n nibbles, free()); root = the
 * cell NL_CONTEXT or NL_HOMETOP; one GC and a retry when the HP has no room for the table */
#define NL_CONTEXT 0x8071B
#define NL_HOMETOP 0x80711
enum { NL_VTREE = 1, NL_VHIDDEN = 4, NL_VCRC = 8, NL_VSTACK = 0x20 };
int nl_table(nl_t *hp, int flags, long root, uint8_t **out, long *n);
/* nlports (srv/obj/nlports.s, GX): its table (format there) in *out (n nibbles, free()); one GC
 * and a retry when the HP has no room for the table */
int nl_ports(nl_t *hp, uint8_t **out, long *n);
int nl_install(nl_t *hp, const uint8_t *lib, long n, int port, int z);
/* nlinst on the library already on level 1 (HP49G: after a port RCL/PURGE) */
int nl_install_top(nl_t *hp, int port);
/* the same without the copy in main RAM: nl_upload_port + nl_lib_use (port k >= 1, room checked
 * by the caller) */
int nl_install_p(nl_t *hp, const uint8_t *lib, long n, int port, int z);
int nl_purge(nl_t *hp, long libnum);
/* nlcopy: the port object at addr (n nibbles, port k; ports >= 1: window C0000..) copied on the
 * HP behind port m's end of storage (m >= 1, not k); the caller checks n + 5 free in port m.
 * Size check on the HP: HP error #203 when n is wrong (nothing stored). A library is not in use
 * yet: nl_lib_use (after nl_purge of the source for a move). */
int nl_copy_port(nl_t *hp, long addr, long n, int k, int m);
/* nllib: library lid (its number at offset off in the library) already in port k into use,
 * no warm start (G_ROMPTAB slot, attached by its usual config) */
int nl_lib_use(nl_t *hp, int lid, long off, int port);
int nl_update(nl_t *hp, const uint8_t *lib, long n, int port, const char **how);
/* 1: the HP still runs a program whose E was canceled; the next command waits for its end */
int nl_busy(nl_t *hp);
/* measuring: with NL_TLOG set, a line on stderr (time, time since the last line; frames log too) */
void nl_tlog(const char *fmt, ...);
int nl_quit(nl_t *hp);
int nl_raw_read(nl_t *hp, uint8_t *b, size_t n, int ms);   /* bytes as they come (no frames): count, 0 timeout, -1 error */
int nl_sleep(nl_t *hp);
typedef struct nl_dumpres {
    uint8_t *data;      /* n nibbles, free() */
    long n, bytes;
    double t_first, t_total, t_stream;
} nl_dumpres_t;
int nl_dump(nl_t *hp, long addr, long n, double timeout, nl_dumpres_t *res);

/* ---- the HP's own Kermit server (right-shift + right arrow; nl_kermit.c, 9600 only) ----
 * Connect (nl_connect_any) waits for NIBLINK or the Kermit server. From the server:
 * nl_kermit_ports (is NIBLINK there? which ports?), else nl_kermit_install into a port the
 * user picks; then nl_kermit_start (srv/obj/nlkerm: the server leaves the return stack, NLSRV
 * runs alone in its place), then nl_wake. */
int nl_kermit_probe(nl_t *hp);      /* 1 = the server answered, 0 = not (0.5 s), < 0 error */
int nl_kermit_send(nl_t *hp, const char *name, const uint8_t *data, size_t n);   /* a file: a variable */
/* REMOTE HOST: cmd (HP characters, one packet: <= 88 after quoting) runs; out = the stack as
   text; no reply within wait s: NL_OK with out "" (the command keeps the line: NLSRV).
   wait < 0: NLSRV may take the line: W every 0.3 s for -wait s, 1 = NIBLINK answered '!' */
int nl_kermit_host(nl_t *hp, const char *cmd, char *out, size_t max, double wait);
int nl_kermit_finish(nl_t *hp);     /* FINISH: the server ends */
typedef struct nl_kport {
    int num;
    long freeb;         /* bytes free; -1 = not writable (ROM) */
    int niblink;        /* NIBLINK (1723) is stored here */
} nl_kport_t;
#define NL_KPORTS 34
int nl_kermit_ports(nl_t *hp, nl_kport_t *p, int *n);   /* p: NL_KPORTS entries */
/* nlkerm (as variable nlK): NLSRV in the server's place, then nl_wake; nlK stays on the HP (purge
   it through NIBLINK). NL_EHP: NIBLINK is not in use (not installed). An HP49G refuses the HP48
   file as Invalid Syntax: then its nlkerm (HPHP49), hp->wmodel = '9' for nl_kermit_install */
int nl_kermit_start(nl_t *hp);
/* after nl_kermit_start's NL_EHP: NIBLINK + nlinst as files, installed into port (no warm start)
   and started by nlK; the three variables go */
int nl_kermit_install(nl_t *hp, int port, int lite);   /* lite: the GX light NIBLINK on a GX */
/* the model's NIBLINK library file built in (HPHP48-); lite: on the GX the light one (no F3) */
const uint8_t *nl_niblink_file(int model, int lite, size_t *n);
/* the server's HP model (srv/obj/nlmodel: HACK's GX? over the server): hp->wmodel = 'G' or 'S';
 * nl_kermit_install asks it first (nl_kermit_start needs none: nlkerm is the same on GX and SX) */
int nl_kermit_model(nl_t *hp);
/* the HP49G's XModem server (right-shift + right arrow): probe = 1 when it answers V (0.5 s);
   start: nlkerm.49 by its E command (a hex string, H->), then NLSRV in the server's place
   (NL_OK: NIBLINK answered W; NL_EHP: not installed, the server runs on) */
int nl_xserv_probe(nl_t *hp);
int nl_xserv_start(nl_t *hp);
/* after nl_xserv_start's NL_EHP: the free bytes of ports 0-2 (an E command stores them in nlP,
   G fetches it, nlP goes); then the install into port (one E command: library, nlinst, nlkerm) */
int nl_xserv_ports(nl_t *hp, nl_kport_t *p, int *n);
int nl_xserv_install(nl_t *hp, int port);
int nl_xserv_quit(nl_t *hp);            /* Q: the server ends */
/* Connect, after nl_wake found no NIBLINK (no beacon for 10 s: one 8 s period): at 9600, by turns the Kermit
   server (I packet), the HP49G's XModem server (V) and a NIBLINK beacon, whichever answers first
   within wait s (cancelable). *kermit = 1: the Kermit server, 2: the XModem server, else NIBLINK */
int nl_connect_any(nl_t *hp, double wait, int *kermit, const char **how);

/* ---- Saturn decoder (nl_sat.c) ---- */
enum {
    NL_I_PLAIN,     /* runs on the HP as it is */
    NL_I_TEST,      /* a test: yy = its GOYES offset nibble; target -1 = RTNYES */
    NL_I_JUMP,      /* GOTO GOLONG GOVLNG */
    NL_I_JUMPC,     /* GOC/GONC (cy = 1: on carry); target -1 = RTNC/RTNNC */
    NL_I_CALL,      /* GOSUB GOSUBL GOSBVL */
    NL_I_RET,       /* RTN RTNSXM RTNSC RTNCC RTI (cy: carry set to 0/1, -1 kept; xm) */
    NL_I_RSTKC, NL_I_CRSTK,         /* RSTK=C, C=RSTK */
    NL_I_PCR, NL_I_RPC, NL_I_PCEX,  /* PC=A/C, A/C=PC, APCEX/CPCEX (reg 0 = A, 2 = C) */
    NL_I_PCIND,     /* PC=(A), PC=(C) */
    NL_I_BAD
};
typedef struct nl_ins {
    int len, cls;
    long target;
    int yy, cy, xm, reg;
    int in;         /* 1 A=IN, 2 C=IN (only at an even address: run through AINRTN/CINRTN) */
    char text[48];  /* sasm syntax, a tab between mnemonic and operand */
} nl_ins_t;
/* n: at least 22 nibbles at address pc; returns the length */
int nl_sat_decode(const uint8_t *n, unsigned long pc, nl_ins_t *in);
/* quarter cycles (GX, measured) of the instruction at pc; n = its nibbles (at least 22), p = P,
 * a, c = A[A], C[A], d0, d1 = D0, D1 before it runs, taken = 1 when a test (GOYES/RTNYES) or
 * GOC/GONC/RTNC/RTNNC jumps or returns. Unknown opcodes: 0. */
int nl_sat_cycles(const uint8_t *n, unsigned long pc, int p, unsigned long a, unsigned long c,
                  unsigned long d0, unsigned long d1, int taken);

/* ---- remote debugger (srv/obj/nldbg.a, started by nldbgs; nl_dbg.c) ----
 * The engine runs from HOME's hidden variable nlDBG and keeps the HP frozen between calls; the
 * PC holds the registers and emulates every instruction that touches PC or RSTK. */
#define NL_DBG_BLKN 207
typedef struct nl_regs {
    uint64_t a, b, c, d, r[5];
    unsigned long d0, d1, pc;
    unsigned st;                /* ST0-15 */
    int p, cy, dec, hst;        /* hst: XM 1 SB 2 SR 4 MP 8 */
    unsigned long rstk[8];      /* level 1 first */
} nl_regs_t;
#define NL_DBG_CACHE 256
#define NL_DBG_HOOKN 32         /* hooks (full-speed stops for Go), at most */
#define NL_DBG_TABN 128
typedef struct nl_dbg {
    nl_t *hp;
    int live;                   /* the engine runs: only nl_dbg_* calls until go/abort */
    long base, catchp;          /* the register block, the catch code */
    int cmode;                  /* how the next X ends: 0 dbCatch (D0 in the block), 1 dbSave (D0 = d0k),
                                   2 dbMark (D0 in the block's C.A) */
    unsigned long d0k;
    int rjunk;                  /* RSTK levels below the debuggee's own: leftovers from before the session */
    int jtaken;                 /* leftovers the debuggee popped (RSTK check: it took levels it did not
                                   push); jlast the last one */
    unsigned long jlast;
    nl_regs_t r;
    long steps;
    int keeprc;                 /* the next X writes no memory: the read cache stays (2: not 80000-80FFF) */
    long pre;                   /* nibbles read at the next PC with each step (22..NL_DBG_CACHE; -1: none) */
    long memgen;                /* bumped whenever memory may have changed (a view re-reads it) */
    int rpl;                    /* RPL mode: steps are objects (I = r.d0) */
    int fin;                    /* RPL: the debuggee returned to the start object (Go finishes it) */
    long errn;                  /* RPL: an object raised this error (Go raises it again) */
    int bad;                    /* RPL: a step the PC can't follow: only Abort */
    int noin;                   /* RPL: Into never enters a secondary (SDB's IN?) */
    int cyc_on;                 /* ML: count the cycles of each instruction stepped (nl_sat_cycles) */
    long long cyc, cyc_last;    /* quarter cycles: total, the last operation's (the caller clears it) */
    int cyc_part;               /* something ran uncounted (full speed) since cyc was cleared */
    /* private */
    int prb;                    /* the probe is written */
    int dirty[5];               /* RPL: probe levels 0-4 hold copied references up to this slot */
    int pinto;                  /* RPL: an Into runs (the object a case word runs next is entered) */
    unsigned long mli;          /* ML: the slot the inner loop takes next (mlafter: the one after this) */
    int mlafter;
    int ntab;                   /* RPL: SDB's tables, resolved (nl_dbg_rpl_names) */
    struct { unsigned long addr; char cls, n; } tab[NL_DBG_TABN];
    unsigned long rfin, rfinb;  /* RPL: I and B's depth above TEMPTOP where the debuggee returns to the start object */
    int rpush;                  /* the start pushed rfin (an RPL start): its slot is at depth rfinb */
    unsigned long ent_romp, ent_ob; /* RPL: the last ROMPTR whose program Into entered, the object
                                   it ran (a covered port's: ROMPTR@'s TEMPOB copy) */
    long entn;                  /* bumped with each such entry */
    int tmoved;                 /* an HP run since it was cleared may have changed TEMPOB's size
                                   (an allocation, a GC): set by OR, the caller clears it */
    unsigned long sw0;          /* HP49G: view 2's bank switcher at the start (Abort switches back) */
    int anck;                   /* GC anchors: k return stack levels at depth ancb (= rfinb before) */
    int killed;                 /* nl_dbg_abort (Kill): 1 = the stack stayed as the program left it
                                   (RPL mode), 0 = the entry stack (ML mode) */
    unsigned long ancb, anctop; /* their depth above TEMPTOP; TEMPTOP when last read */
    unsigned long kca[64], kcv[64];   /* nl_dbg_rpl_kind: ROM words read (address, value) */
    int kcn;
    uint8_t hb[208];            /* the block as the HP has it: steps send only what differs */
    unsigned long ca;           /* cache: the nibbles at ca (the read after the last step) */
    long cn;
    uint8_t cache[NL_DBG_CACHE];
    struct { unsigned long a; int n, rom; uint8_t v[NL_DBG_CACHE]; } rc[12];   /* reads: ROM ones for
                                   the session, RAM ones until code runs (a W patches them) */
    int rcn, rcnext;
    uint8_t xb[64];             /* the trampoline + code xrun wrote last (xbn 0: unknown) */
    int xbn;
    struct { long a, n; uint8_t v[256]; } pw[8];   /* held writes: sent before the next X, G, A or an R
                                   over them, touching ones (gaps the PC knows) as one W */
    int npw;
    long elen;                  /* the engine's length (nlDBG: its object ends at dbB + 807) */
    unsigned long sob;          /* the start object (RPL: the secondary whose slots nl_dbg_rpl_slots walks) */
    struct { unsigned long a; uint8_t ml, comp, own; long hits; } hk[NL_DBG_HOOKN];   /* hooks: ml (else an
                                   RPL slot), comp = compiled (GOSBVL =nlHOOK: Jazz's vector; added when hit),
                                   own = a compiled one in the started object (a Go writes its stub jump in) */
    uint8_t vsave[7];           /* the vector's 7 nibbles before the session (Jazz's GOVLNG, a RTN, ...) */
    int von;                    /* the vector points to dbHook (nl_dbg_hook_on) */
    int nhk;
    unsigned long fa[NL_DBG_HOOKN + 1], fk[NL_DBG_HOOKN + 1];  /* nl_dbg_hgo: what it wrote in (the set
                                   hooks, then the finish slot) and what was there */
    int fh[NL_DBG_HOOKN + 1];   /* fa[i]'s hook (hk index; -1: the finish slot) */
    int rsfull;                 /* nl_dbg_hgo: the RSTK was full at an ML hook (levels may be lost) */
    int fn, hgh;                /* hgh: the hook the last nl_dbg_hgo stopped at (-1: none), at hga */
    unsigned long hga;
    unsigned long long fml;     /* bit i: fa[i] is an ML hook (7 nibbles), else a marker (5) */
} nl_dbg_t;
/* start on the object on level 1 as EVAL would (pre: nibbles run before, e.g. a recall to level 1;
 * npre 0: none): popped, A[A] = it, D+1, PC = its prolog; a code object: PC = its body, C[A] = it,
 * XM = 0, as after DOCODE. rpl and a secondary: RPL mode, I = its body (the start object's stream
 * pushed as DOCOL does). */
int nl_dbg_start(nl_dbg_t *d, nl_t *hp, const uint8_t *pre, long npre, int rpl);
/* RPL mode: next = the object at I at full speed (SST), into = a secondary entered (else next),
 * out = the rest of the stream at full speed, skip = I past the next object without running it;
 * mode: 1 = RPL (PC must be =Loop), 0 = ML at =Loop. */
int nl_dbg_rpl_next(nl_dbg_t *d);
int nl_dbg_rpl_into(nl_dbg_t *d);
int nl_dbg_rpl_out(nl_dbg_t *d);
int nl_dbg_rpl_skip(nl_dbg_t *d);
int nl_dbg_rpl_semi(nl_dbg_t *d);               /* the rest of the stream skipped (SEMI) */
int nl_dbg_rpl_exec(nl_dbg_t *d);               /* level 1 popped, run as the next object (SEXEC) */
/* SDB's shifted LAMS / LOOPS: the first local frame ( #prot name1 ob1 .. namen obn #2n ) or the first
 * loop ( #prot #index #stop ) pushed onto the data stack */
int nl_dbg_rpl_dump(nl_dbg_t *d, int loops);
int nl_dbg_rpl_mode(nl_dbg_t *d, int on);
/* RPL mode: the next object, what Into does with it; *ob its address (0: none) */
enum { NL_NK_NONE, NL_NK_RPL, NL_NK_CODE, NL_NK_PRIM, NL_NK_DATA, NL_NK_ID, NL_NK_LAM, NL_NK_ROMP, NL_NK_EVAL,
       NL_NK_SEMI, NL_NK_FPTR /* HP49G: a FLASHPTR or a redirect stub */ };
int nl_dbg_rpl_kind(nl_dbg_t *d, int *kind, unsigned long *ob);
/* HP49G: the logical flash bank in view 2 (#40000-#7FFFF) now; 0: not a 49 or unknown */
int nl_dbg_bank(nl_dbg_t *d);
/* ML -> RPL: on until the inner loop takes the next object: at a LOOP at once; I in RAM: the probe's
 * marker there, full speed; I in ROM: Into until a LOOP (hp->cancel stops it, still ML) */
int nl_dbg_rpl_cont(nl_dbg_t *d);
/* Hooks: full-speed stops for Go. Compiled: GOSBVL =nlHOOK = Jazz DB's RAM vector (GX, HP49G #806A0;
 * SX #70520); nl_dbg_hook_on (right after the start) points the vector to the engine's dbHook (its 7
 * nibbles kept), no search: a compiled hook is added when Go stops at it. nl_dbg_hook_add: one set by the PC: an RPL stream slot holding a pointer, or an ML
 * instruction of one of the started object's code objects (7 nibbles, no jump into them); *why: why
 * not (nothing added). nl_dbg_hgo: Go at full speed until a hook or the end (the set hooks and the
 * finish slot written in for it): *hit = the hook (hk index; ML: stopped at it, a compiled one
 * after it; RPL: I at it), -1 the end (fin) or a step ended it; then nl_dbg_hgo_end (hk[].a and
 * the anchors updated by the caller between) puts them back. nl_dbg_hook_out: the vector's 7 nibbles
 * back, at every end of the session (raw: it ended already, through NLSRV). */
int nl_dbg_hook_on(nl_dbg_t *d);
int nl_dbg_hook_add(nl_dbg_t *d, unsigned long a, const char **why);
int nl_dbg_hook_del(nl_dbg_t *d, unsigned long a);
int nl_dbg_hgo(nl_dbg_t *d, int *hit);
int nl_dbg_hgo_can(nl_dbg_t *d);      /* Go with hooks possible now (else a plain Go) */
int nl_dbg_hgo_end(nl_dbg_t *d);
int nl_dbg_hook_out(nl_dbg_t *d, int raw);
/* SDB's tables by name from s (after nl_dbg_start); returns the names s lacks */
struct nl_syms;
int nl_dbg_rpl_names(nl_dbg_t *d, struct nl_syms *s);
int nl_dbg_read(nl_dbg_t *d, long addr, long n, uint8_t *out);
int nl_dbg_read_nc(nl_dbg_t *d, long addr, long n, uint8_t *out);  /* uncached */
int nl_dbg_write(nl_dbg_t *d, long addr, const uint8_t *data, long n);
int nl_dbg_setregs(nl_dbg_t *d);                /* d->r to the HP */
int nl_dbg_into(nl_dbg_t *d);                   /* one instruction */
/* GC anchors (Run with breakpoints in TEMPOB): k addresses as return stack levels under the
   debuggee's (a GC updates them as it moves TEMPOB); _get reads them back after TEMPTOP changed
   (*moved 1), _out reads and removes them */
int nl_dbg_anc_in(nl_dbg_t *d, const unsigned long *a, int k);
int nl_dbg_anc_get(nl_dbg_t *d, unsigned long *a, int *moved);
int nl_dbg_anc_out(nl_dbg_t *d, unsigned long *a);
int nl_dbg_atloop(nl_dbg_t *d);                  /* ML: PC at =Loop (an inline LOOP: moved there) */
int nl_dbg_rown(nl_dbg_t *d);        /* the debuggee's own RSTK levels (not the leftovers) */
int nl_dbg_block(nl_dbg_t *d, const unsigned long *bp, int nbp, long *n);  /* Run: plain
    instructions back to back in one X, up to a breakpoint (*n instructions), else Into */
int nl_dbg_over(nl_dbg_t *d);                   /* a call at full speed, else into */
int nl_dbg_out(nl_dbg_t *d);                    /* until the current routine returns */
/* go: run on at full speed (the E's reply is due: the next command waits for it); abort: back to
 * RPL with D0 D1 B D of the start (the debuggee stays on level 1) */
int nl_dbg_go(nl_dbg_t *d);
int nl_dbg_abort(nl_dbg_t *d);
/* a stale nlDBG (a session that never ended) purged: after connect */
int nl_dbg_clean(nl_t *hp);
int nl_dbg_clean_start(nl_t *hp, int start);   /* after a start that failed at its STO (#9): 1 = it pushed the debuggee */

/* ---- entry names for the debugger (nl_sym.c) ----
 * Files: "AAAAA k NAME [MODELS]" (entries.txt; k = m p r a i -; MODELS: those only, of G S 9) or
 * sasm "=NAME EQU #AAAAA" (gentries.a, Jazz hpentr.a); blank lines and lines starting with # * ;
 * skipped. HP49G: "b:AAAAA" = address AAAAA of view 2 (#40000-#7FFFF) while flash bank b is in it,
 * "^b:ccc" = FLASHPTR b ccc (hex). A later file's names come first at the same address and win for
 * the same name. */
#define NL_SYM_BANK(b, a) ((unsigned long)(b) << 20 | (a))         /* (b 2-255: bank 1 = AAAAA) */
#define NL_SYM_FPTR(b, c) (1UL << 28 | (unsigned long)(b) << 16 | (c))
typedef struct nl_sym {
    unsigned long addr;
    int prio, seq;              /* file number (later files first), line order */
    char kind;
    char *name;
} nl_sym_t;
typedef struct nl_syms {
    nl_sym_t *a;                /* by address, then later file first, then file order */
    nl_sym_t **byname;          /* by name, then later file first */
    int n, cap, files, sorted;
    int model;                  /* W's model letter: its tagged lines load, other models' not (0: 'G') */
    int bank;                   /* HP49G: view 2's flash bank, whose names name #40000-#7FFFF (0, 1: the
                                   plain ones) */
} nl_syms_t;
/* names read, -1 when the file can't be opened */
int nl_syms_load(nl_syms_t *s, const char *path);
void nl_syms_free(nl_syms_t *s);
const char *nl_syms_name(nl_syms_t *s, unsigned long addr);    /* first name there, or NULL */
/* the entry at or below addr within maxoff nibbles (*off = addr - its address), or NULL; below
 * addr only a code entry (kind m, p, -) */
const char *nl_syms_near(nl_syms_t *s, unsigned long addr, unsigned long maxoff, unsigned long *off);
long nl_syms_addr(nl_syms_t *s, const char *name);              /* a plain address; -1: none */
/* the names starting with pre, in name order (plain addresses only) (each once, its later file's entry): up to max */
int nl_syms_prefix(nl_syms_t *s, const char *pre, const nl_sym_t **out, int max);
/* in->text with the jump/call target or a 5-nibble constant (LC/LA/D0=/D1=) as =NAME */
void nl_syms_ins(nl_syms_t *s, nl_ins_t *in);

#endif
