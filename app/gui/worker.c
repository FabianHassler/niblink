/* worker.c: the request queue and the HP calls (the only code touching nl_t). */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <limits.h>
#endif
#ifdef _WIN32                           /* the POSIX calls used here, as Windows has them */
static struct tm *localtime_r(const time_t *t, struct tm *tm) { return localtime_s(tm, t) ? NULL : tm; }
#endif

#define CLOCK_LEAD_MS 0     /* OP_CLOCK: link delay until the HP sets its clock */
#include "worker.h"
#include "hpchar.h"
#include "restore.h"
#include "bstore.h"

struct worker W;

static void wake_ui(void)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = W.wake_event;
    SDL_PushEvent(&e);
}

static void setst(int err, const char *fmt, ...)
{
    va_list ap;
    SDL_LockMutex(W.mu);
    va_start(ap, fmt);
    vsnprintf(W.status, sizeof W.status, fmt, ap);
    va_end(ap);
    W.status_err = err;
    SDL_UnlockMutex(W.mu);
}

static void progress(void *ud, long done, long total)
{
    (void)ud;
    SDL_LockMutex(W.mu);
    W.done = done;
    W.total = total;
    SDL_UnlockMutex(W.mu);
}

static void opname(const char *s)
{
    SDL_LockMutex(W.mu);
    snprintf(W.opname, sizeof W.opname, "%s", s);
    W.done = W.total = 0;
    SDL_UnlockMutex(W.mu);
}

static void dbg_ended(void);

/* an error of a call: status line; a lost port disconnects */
static int fail(const char *what, int r)
{
    if (r == NL_ECANCEL)
        setst(0, nl_busy(&W.hp) ? "%s: canceled; the HP still runs the program (ON on the HP stops it)"
                                : "%s: canceled", what);
    else
        setst(1, "%s: %s", what, W.hp.msg);
    if (r == NL_EIO) {
        /* a debug session ends with the line (else every request after a reconnect waits for its Go or
           Abort); the HP's vector cannot be put back over it */
        W.dbs.von = 0;
        W.dbs.live = 0;
        dbg_ended();
        nl_close(&W.hp);
        SDL_LockMutex(W.mu);
        W.lost = W.connected;
        W.connected = 0;
        SDL_UnlockMutex(W.mu);
    }
    return r;
}

static const char *base(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

/* nlpeek's list of strings (the stack display's decompile, <= 64 chars) for levels 1..n: first
 * lines into st[] */
static void peek_texts(stklevel_t *st, long n, const uint8_t *o, long len)
{
    long k = 0, j;
    if (!o || len < 10 || nl_nibs_num(o) != 0x02A74)
        return;
    for (j = 5; k < n && j + 10 <= len && nl_nibs_num(o + j) == 0x02A2C; k++) {
        long sl = (long)nl_nibs_num(o + j + 5), c = (sl - 5) / 2, i, m;
        unsigned char b[64];
        if (j + 5 + sl > len)
            break;
        for (i = m = 0; i < c && m < (long)sizeof b; i++) {
            unsigned char ch = (unsigned char)(o[j + 10 + 2 * i] | o[j + 11 + 2 * i] << 4);
            if (ch == '\n')
                break;                  /* first line only */
            b[m++] = ch;
        }
        char *t = hp_to_utf8(b, m);
        if (t) {
            snprintf(st[k].text, sizeof st[k].text, "%s%s", t, i < c ? " ..." : "");
            free(t);
        }
        j += 5 + sl;
    }
}

/* one batch (nl_stack_view): the types and sizes of all levels from nlvars' table (8 nibbles per
 * level: prolog 3, 02 dropped, size 5; its length = the depth) and, for the stack window, the texts */
/* the stack view from nl_stack_view's table and texts into W */
static void stack_set(uint8_t *t, long tn, uint8_t *p, long pn)
{
    stklevel_t st[WSTK_MAX];
    long depth = tn / 8, n = depth < WSTK_MAX ? depth : WSTK_MAX;
    for (long i = 0; i < n; i++) {
        st[i].prolog = 0x02000u | t[8 * i] | t[8 * i + 1] << 4 | t[8 * i + 2] << 8;
        st[i].size = (long)nl_nibs_num(t + 8 * i + 3);
        st[i].text[0] = 0;
    }
    free(t);
    peek_texts(st, n, p, pn);
    if (getenv("NL_STKLOG") && p)       /* tests: the levels' texts (nlpeek) */
        for (long i = 0; i < n; i++)
            fprintf(stderr, "stk: %ld %s\n", i + 1, st[i].text);
    free(p);
    SDL_LockMutex(W.mu);
    W.depth = depth;
    memcpy(W.stack, st, (size_t)n * sizeof *st);
    W.stk_stale = 0;
    SDL_UnlockMutex(W.mu);
}

static int stack_text(void)
{
    SDL_LockMutex(W.mu);
    int text = W.stk_text;
    SDL_UnlockMutex(W.mu);
    return text;
}

static int do_stack(void)
{
    if (W.hp.cancel)                    /* after a Cancel: no refreshes */
        return NL_ECANCEL;
    long depth, tn, pn;
    uint8_t *t, *p;
    int r;
    opname("stack");
    SDL_LockMutex(W.mu);
    int was0 = W.depth == 0;
    SDL_UnlockMutex(W.mu);
    if (was0) {                         /* empty before: likely still (2 R instead of the batch) */
        if ((r = nl_depth(&W.hp, &depth)))
            return fail("stack", r);
        if (!depth) {
            SDL_LockMutex(W.mu);
            W.stk_stale = 0;
            SDL_UnlockMutex(W.mu);
            return NL_OK;
        }
    }
    if ((r = nl_stack_view(&W.hp, stack_text(), &t, &tn, &p, &pn)))
        return fail("stack", r);
    stack_set(t, tn, p, pn);
    return NL_OK;
}

static int last_flags;          /* of the last listing */

#define PD_STALE 1              /* port_direct: the listing doesn't match the port: use RCL */

/* RA: a GX ROM entry on the connected model (nl_rom); pb_a, db_a translate their own */
#define RA(a) ((unsigned long)nl_rom(&W.hp, (long)(a)))

/* a port object's place: its part (R's port byte; GX/SX: the port) and its offset from the part's
   start (hpent_t part, off) in one number */
#define PLOC(part, off) ((long)(part) << 20 | (off))
#define PLOC_PART(l) ((int)((l) >> 20))
#define PLOC_OFF(l) ((l) & 0xFFFFF)

/* where part `part` starts for R (its offsets count from there): part 0 = PORT0TOP, read now;
   the others = the listing's start (PORTSTATUS: GX #C0000 with the port byte, SX the card's
   address; HP49G #40000, mapped by the part byte). PD_STALE when the part isn't listed */
static int part_base(int part, long *base)
{
    nl_t *hp = &W.hp;
    uint8_t b[5];
    int r;
    if (part == 0) {
        if ((r = nl_read(hp, nl_ram(hp, 0x80716), 5, b)))           /* PORT0TOP */
            return r;
        *base = (long)nl_nibs_num(b);
        return NL_OK;
    }
    SDL_LockMutex(W.mu);
    *base = W.ports_valid && part > 0 && part < HP_NPARTS ? W.ports.pstart[part] : -1;
    SDL_UnlockMutex(W.mu);
    return *base >= 0 ? NL_OK : PD_STALE;
}

/* the object at loc (PLOC; size nibbles, prolog as listed), checked against its header; r, or R
   when the HP is short of memory. cap > 0: the first cap nibbles only. PD_STALE, or an NL_E* code */
static int port_obj(long loc, long size, unsigned prolog, long cap, uint8_t **out)
{
    nl_t *hp = &W.hp;
    long base, off = PLOC_OFF(loc);
    uint8_t h[10], *o;
    int r, port = PLOC_PART(loc);
    if (size < 10)
        return PD_STALE;
    if ((r = part_base(port, &base)))
        return r;
    if ((r = nl_read_port(hp, base + off, 10, port, h)))
        return r;
    if (nl_nibs_num(h) != prolog || (long)nl_nibs_num(h + 5) + 5 != size)
        return PD_STALE;
    if (cap > 0 && size > cap)
        size = cap;
    if (!(o = malloc((size_t)size)))
        return NL_ENOMEM;
    if ((r = nl_read_any(hp, base + off, size, port, o))) {
        free(o);
        return r;
    }
    *out = o;
    return NL_OK;
}

/* the listed object of a port: its place (PLOC), size, prolog; -1 when it isn't listed */
static long port_find(int port, int libnum, const unsigned char *id, int idlen, long *size, unsigned *prolog)
{
    SDL_LockMutex(W.mu);
    const hpport_t *p = W.ports_valid ? hpport_find(&W.ports, port) : NULL;
    for (int i = 0; p && i < p->n; i++) {
        const hpent_t *e = &W.ports.o[p->first + i];
        if (libnum >= 0 ? e->libnum == libnum
                        : e->libnum < 0 && e->idlen == idlen && !memcmp(e->id, id, (size_t)idlen)) {
            *size = e->size;
            *prolog = e->prolog;
            SDL_UnlockMutex(W.mu);
            return PLOC(e->part, e->off);
        }
    }
    SDL_UnlockMutex(W.mu);
    return -1;
}

/* a port object straight from its port, no copy in main RAM: address = its part's start (port 0:
   PORT0TOP, GX the window C0000) + its listed offset (port_obj). A backup object gives the
   object it holds (as RCL). PD_STALE, or an NL_E* code.
   cap > 0 (preview): the first cap nibbles only, a backup stays whole; *whole = its size */
static int port_direct(const wreq_t *q, uint8_t **out, long *nout, long cap, long *whole)
{
    nl_t *hp = &W.hp;
    long size = -1;
    unsigned prolog = 0;
    uint8_t *o;
    int r, port = (int)q->level;
    long loc = port_find(port, q->libnum, q->id, q->idlen, &size, &prolog);
    if (loc < 0)
        return PD_STALE;
    if ((r = port_obj(loc, size, prolog, cap, &o)))
        return r;
    if (whole)
        *whole = size;
    if (cap > 0 && size > cap)
        size = cap;
    *out = o;
    *nout = size;
    if (prolog == 0x02B62 && cap <= 0) {                            /* backup: n name n, then its object */
        long i = 10 + 2 + 2 * (long)(o[10] | o[11] << 4) + 2, k;
        if (i >= size || (r = nl_obsize(o, size, i, &k, hp->msg)) || i + k > size) {
            free(o);
            return r ? r : PD_STALE;
        }
        memmove(o, o + i, (size_t)k);
        *nout = k;
    }
    return NL_OK;
}

static unsigned long nnum(const uint8_t *n, int k)    /* k nibbles, low first */
{
    unsigned long v = 0;
    while (k--)
        v = v << 4 | n[k];
    return v;
}

/* a part of a library in a port: nibbles [at, at+n) of the object at addr of part `port`
   (port_obj's checks are done by the caller) */
static int lib_part(int port, long addr, long at, long n, uint8_t **o)
{
    if (n <= 0 || n > 0x40000 || !(*o = malloc((size_t)n)))
        return NL_ENOMEM;
    int r = nl_read_any(&W.hp, addr + at, n, port, *o);
    if (r)
        free(*o), *o = NULL;
    return r;
}

/* OP_LIBCMDS: library header (title, number, table offsets), link table (command count), hash
   table (names: 16 group offsets by length, the end of the names, then len(2) name cmd(3) each:
   makerom's layout). Only these parts come over, not the whole library. */
static void do_libcmds(const wreq_t *q)
{
    nl_t *hp = &W.hp;
    int port = (int)q->level, r = NL_OK, n = 0;
    long size = -1, addr;
    unsigned prolog = 0;
    uint8_t *h = NULL, *lk = NULL, *hs = NULL;
    char err[200] = "", title[100] = "", (*name)[48] = NULL;
    opname("library commands");
    long loc = port_find(port, q->libnum, NULL, 0, &size, &prolog);
    if (loc < 0 || prolog != 0x02B40 || size < 40) {
        snprintf(err, sizeof err, "library %03X not in the port listing (list the port again)", q->libnum);
        goto done;
    }
    if ((r = part_base(port = PLOC_PART(loc), &addr)))
        goto done;
    addr += PLOC_OFF(loc);
    long nh = size < 600 ? size : 600;
    if ((r = lib_part(port, addr, 0, nh, &h)))
        goto done;
    long p = 12 + 2 * (long)nnum(h + 10, 2) + 2;        /* past n title n */
    if (nnum(h, 5) != 0x02B40 || p + 23 > nh || (int)nnum(h + p, 3) != q->libnum) {
        snprintf(err, sizeof err, "library %03X: not where the listing says (list the port again)", q->libnum);
        goto done;
    }
    {
        long tl = (long)nnum(h + 10, 2);
        unsigned char tt[256];
        for (long i = 0; i < tl; i++)
            tt[i] = (unsigned char)nnum(h + 12 + 2 * i, 2);
        char *u = hp_to_utf8(tt, tl);
        if (u)
            snprintf(title, sizeof title, "%s", u);
        free(u);
    }
    long hrel = (long)nnum(h + p + 3, 5), lrel = (long)nnum(h + p + 13, 5);
    long hat = hrel ? p + 3 + hrel : 0, lat = p + 13 + lrel;
    if (!lrel || lat + 10 > size) {
        snprintf(err, sizeof err, "library %03X: no link table", q->libnum);
        goto done;
    }
    if ((r = lib_part(port, addr, lat, 10, &lk)))
        goto done;
    long ll = (long)nnum(lk + 5, 5);
    free(lk);
    lk = NULL;
    if (ll < 5 || lat + 5 + ll > size || (r = lib_part(port, addr, lat, 5 + ll, &lk)))
        goto done;
    n = (int)((ll - 5) / 5);
    if (!(name = calloc((size_t)(n ? n : 1), sizeof *name))) {
        r = NL_ENOMEM;
        goto done;
    }
    if (hat && hat + 95 <= size) {
        long hl;
        if ((r = lib_part(port, addr, hat, 10, &hs)))
            goto done;
        hl = (long)nnum(hs + 5, 5);
        free(hs);
        hs = NULL;
        if (hl >= 90 && hat + 5 + hl <= size && !(r = lib_part(port, addr, hat, 5 + hl, &hs))) {
            long end = 90 + (long)nnum(hs + 90, 5);     /* naMEend: REL(5) at 90 */
            if (end > 5 + hl)
                end = 5 + hl;
            for (long i = 95; i + 5 <= end;) {
                long k = (long)nnum(hs + i, 2);
                if (k < 1 || k > 16 || i + 2 + 2 * k + 3 > end)
                    break;
                unsigned char nm[16];
                for (long j = 0; j < k; j++)
                    nm[j] = (unsigned char)nnum(hs + i + 2 + 2 * j, 2);
                unsigned long c = nnum(hs + i + 2 + 2 * k, 3);
                char *u = hp_to_utf8(nm, k);
                if (u && c < (unsigned long)n && !name[c][0])
                    snprintf(name[c], sizeof name[c], "%s", u);
                free(u);
                i += 2 + 2 * k + 3;
            }
        }
        r = NL_OK;
    }
done:
    free(h);
    free(lk);
    free(hs);
    if (r && !err[0])
        snprintf(err, sizeof err, "library %03X: %s", q->libnum, hp->msg[0] ? hp->msg : "read failed");
    SDL_LockMutex(W.mu);
    free(W.lc.name);
    W.lc.name = err[0] ? NULL : name;
    if (err[0])
        free(name);
    W.lc.port = port;
    W.lc.libnum = q->libnum;
    W.lc.n = err[0] ? 0 : n;
    snprintf(W.lc.title, sizeof W.lc.title, "%s", title);
    snprintf(W.lc.err, sizeof W.lc.err, "%s", err);
    W.lc.seq++;
    SDL_UnlockMutex(W.mu);
    if (err[0])
        setst(1, "%s", err);
    else
        setst(0, "library %03X: %d commands", q->libnum, n);
}

/* the ports (nlports); a port that is gone leaves its listing for / */
static int do_ports(void)
{
    hpports_t p;
    opname("ports");
    int r = hpdir_provider->ports(&W.hp, &p);
    SDL_LockMutex(W.mu);
    hpports_free(&W.ports);
    W.ports_valid = !r;
    if (!r) {
        W.ports = p;
        if (W.port >= 0 && !hpport_find(&W.ports, W.port))
            W.port = -1;
    }
    SDL_UnlockMutex(W.mu);
    return r ? fail("ports", r) : NL_OK;
}

/* W.ports' objects get their CRC: each one's own, its last 4 nibbles (as backup reads it; nlports
   sends none). One small read per object in a RAM port; a failed read leaves -1. */
static void port_crcs(void)
{
    nl_t *hp = &W.hp;
    uint8_t c[4];
    long base = 0;
    SDL_LockMutex(W.mu);
    int np = W.ports_valid ? W.ports.np : 0;
    SDL_UnlockMutex(W.mu);
    for (int k = 0; k < np; k++) {
        SDL_LockMutex(W.mu);
        int ok = W.ports_valid && k < W.ports.np && W.ports.p[k].ram;
        int first = ok ? W.ports.p[k].first : 0, n = ok ? W.ports.p[k].n : 0;
        SDL_UnlockMutex(W.mu);
        for (int i = 0, bp = -1; ok && i < n; i++) {
            SDL_LockMutex(W.mu);
            int v = W.ports_valid && first + i < W.ports.no;
            long sz = v ? W.ports.o[first + i].size : -1, off = v ? W.ports.o[first + i].off : 0;
            int part = v ? W.ports.o[first + i].part : 0;
            SDL_UnlockMutex(W.mu);
            if (sz < 0 || (part != bp && part_base(bp = part, &base)))
                return;
            if (sz >= 14 && !nl_read_port(hp, base + off + sz - 4, 4, part, c)) {
                SDL_LockMutex(W.mu);
                if (W.ports_valid && first + i < W.ports.no)
                    W.ports.o[first + i].crc = c[0] | c[1] << 4 | c[2] << 8 | c[3] << 12;
                SDL_UnlockMutex(W.mu);
            }
        }
    }
}

/* the listing in view: inside a port only the ports, else the directory (in HOME the ports too) */
static int do_list(int flags)
{
    last_flags = flags;
    if (W.hp.cancel)                    /* after a Cancel: no refreshes */
        return NL_ECANCEL;
    if (W.port < 0) {
        hplist_t l = { NULL, 0 };
        opname("directory");
        int r = hpdir_provider->list(&W.hp, flags, &l);
        if (r)
            return fail("directory", r);
        SDL_LockMutex(W.mu);
        hpdir_free(&W.dir);
        W.dir = l;
        W.dir_valid = 1;
        W.dir_stale = 0;
        SDL_UnlockMutex(W.mu);
    }
    if (W.port >= 0 || W.pathn == 0)
        return do_ports();
    return NL_OK;
}

static int do_path(void);
static int path_set(uint8_t *o, long n);

/* a variable table (nl_view's) into W.dir as do_list would; then the ports as do_list */
static int dir_set(int flags, uint8_t *t, long n)
{
    hplist_t l = { NULL, 0 };
    int r = hpdir_parse(&W.hp, flags, t, n, &l);
    if (r)
        return fail("directory", r);
    SDL_LockMutex(W.mu);
    hpdir_free(&W.dir);
    W.dir = l;
    W.dir_valid = 1;
    W.dir_stale = 0;
    SDL_UnlockMutex(W.mu);
    return W.pathn == 0 ? do_ports() : NL_OK;
}

/* the views after an action (stack, PATH, the variable list) in one batch (nl_view); pre: the
 * action itself first (a program; *prerr its error, else 0) */
static int do_refresh(int stack, int path, int list, int flags, const uint8_t *pre, long npre, int *prerr)
{
    if (prerr)
        *prerr = 0;
    if (W.hp.cancel)                    /* after a Cancel: no refreshes */
        return NL_ECANCEL;
    int ports = list && W.port >= 0;    /* a port in view: the ports, not the variables (do_list) */
    if (list)
        last_flags = flags;
    if (ports)
        list = 0;
    if (pre && !stack && !path && !list)    /* (an action with nothing to view: the stack) */
        stack = 1;
    if (!pre && stack + path + list <= 1) {     /* one part: as before (an empty stack: 2 R) */
        int r = stack ? do_stack() : path ? do_path() : list ? do_list(flags) : NL_OK;
        return ports ? do_list(flags) : r;
    }
    nl_viewq_t vq = { pre, npre, stack, stack_text(), path, list ? hpdir_vflags(flags) : -1,
                      list ? hpdir_vroot(flags) : 0 };
    nl_view_t v;
    opname(stack ? "stack" : "directory");
    int r = nl_view(&W.hp, &vq, &v);
    if (r && v.tn < 0) {                /* the action failed: nothing of ours */
        int e = W.hp.hperr;             /* (its error number for the caller's text) */
        if (prerr) {                    /* the caller cleans up (unjunk), then refreshes */
            *prerr = r;
            return r;
        }
        do_stack();
        if (path)
            do_path();
        if (list || ports)
            do_list(flags);
        W.hp.hperr = e;
        return r;
    }
    if (r)
        return fail(stack ? "stack" : "directory", r);
    if (stack)
        stack_set(v.tab, v.tn, v.peek, v.pn), v.tab = v.peek = NULL;
    if (v.part) {                       /* only the stack came: the rest on its own */
        nl_view_free(&v);
        if (path)
            do_path();
        return list || ports ? do_list(flags) : NL_OK;
    }
    if (path)
        path_set(v.path, v.pathn), v.path = NULL;
    if (list)
        r = dir_set(flags, v.vars, v.vn), v.vars = NULL;
    nl_view_free(&v);
    return ports ? do_list(flags) : r;
}

/* the HP's text of the last RPL error (hp.hperr), "Non-Empty Directory (#12B)"; the number alone
 * when the HP can't give it */
static const char *hperrtext(void)
{
    static char b[200];
    unsigned char m[120];
    int l, num = W.hp.hperr;
    char *u = NULL;
    if (!nl_errmsg(&W.hp, num, m, (int)sizeof m, &l) && l && (u = hp_to_utf8(m, l)))
        snprintf(b, sizeof b, "%s (#%X)", u, num);
    else
        snprintf(b, sizeof b, "HP error #%X", num);
    free(u);
    W.hp.hperr = num;
    return b;
}

/* A user command (n nibbles of objects, run inline) as the command line runs it:
 * :: AtUserStack ERRSET :: body ; ERRTRAP :: RestoreUStk ERRJMP ; ;
 * the system outer loop's error trap restores the stack (RestoreUStk: back to the depth the
 * failing command's CK saved, its LAST ARG arguments again): without it an error inside a command
 * leaves that command's own objects (xSIN on a list: SIN <1d> External <0d>). Then the error goes
 * on. A model without RestoreUStk: the body alone. *out: malloc'ed */
static long user_wrap(const uint8_t *body, long n, uint8_t **out)
{
    int w = nl_rom(&W.hp, 0x18295) != NL_NOROM;     /* RestoreUStk */
    uint8_t *o = malloc((size_t)n + 60);
    long k = 0;
    if (!o)
        return -1;
    if (w) {
        nl_num_nibs(0x02D9D, o + k), k += 5;
        nl_num_nibs(RA(0x40BC9), o + k), k += 5;    /* AtUserStack */
        nl_num_nibs(0x04E5E, o + k), k += 5;        /* ERRSET */
        nl_num_nibs(0x02D9D, o + k), k += 5;
    }
    memcpy(o + k, body, (size_t)n), k += n;
    if (w) {
        nl_num_nibs(0x0312B, o + k), k += 5;
        nl_num_nibs(0x04EB8, o + k), k += 5;        /* ERRTRAP */
        nl_num_nibs(0x02D9D, o + k), k += 5;
        nl_num_nibs(RA(0x18295), o + k), k += 5;
        nl_num_nibs(0x04ED1, o + k), k += 5;        /* ERRJMP */
        nl_num_nibs(0x0312B, o + k), k += 5;
        nl_num_nibs(0x0312B, o + k), k += 5;
    }
    *out = o;
    return k;
}

/* an RPL error is a status line, not a lost connection */
static int hpfail(const char *what, int r)
{
    if (r == NL_EHP) {
        setst(1, "%s: %s", what, hperrtext());
        return r;
    }
    return fail(what, r);
}

/* [ ' ] ID name [ cmd ] as a body (nl_exec_body); tick 2 = enter: :: ' ID name xRCL DROP ID name ;
 * (evaluating a missing name only pushes it: RCL makes that Undefined Name); cmd: a_rcl a_sto ... */
static int run_id_get(const unsigned char *id, int idlen, int tick, unsigned long cmd, uint8_t **o, long *on);
static int run_id(const unsigned char *id, int idlen, int tick, unsigned long cmd)
{
    return run_id_get(id, idlen, tick, cmd, NULL, NULL);
}

/* the body of run_id into p (at least 5 * 6 + 4 + 4 * 128 + 6 nibbles): its length */
static long id_body(const unsigned char *id, int idlen, int tick, unsigned long cmd, uint8_t *p)
{
    long n = 0;
    if (tick) {
        nl_num_nibs(0x06E97, p + n);
        n += 5;
    }
    nl_num_nibs(0x02E48, p + n);
    n += 5;
    p[n++] = (uint8_t)(idlen & 15);
    p[n++] = (uint8_t)(idlen >> 4 & 15);
    for (int i = 0; i < idlen; i++) {
        p[n++] = id[i] & 15;
        p[n++] = id[i] >> 4;
    }
    if (cmd) {
        nl_num_nibs(RA(cmd), p + n);
        n += 5;
    }
    if (tick == 2) {
        nl_num_nibs(RA(0x20B81), p + n);        /* XEQRCL (xRCL without its CK) */
        nl_num_nibs(0x03244, p + n + 5);    /* DROP */
        nl_num_nibs(0x02E48, p + n + 10);
        n += 15;
        p[n++] = (uint8_t)(idlen & 15);
        p[n++] = (uint8_t)(idlen >> 4 & 15);
        for (int i = 0; i < idlen; i++) {
            p[n++] = id[i] & 15;
            p[n++] = id[i] >> 4;
        }
    }
    return n;
}

/* run_id, and with o: level 1 afterwards in the same p + E (nl_get_body) */
static int run_id_get(const unsigned char *id, int idlen, int tick, unsigned long cmd, uint8_t **o, long *on)
{
    uint8_t p[5 * 6 + 4 + 4 * 128 + 6];
    long n = id_body(id, idlen, tick, cmd, p);
    return o ? nl_get_body(&W.hp, p, n, 1, 60.0, o, on) : nl_exec_body(&W.hp, p, n, 60.0);
}

/* SysRPL words, not the user commands (xRCL xSTO ...): their CK saves LAST ARG and makes an error
   look like the user's own command. Id forms: the commands' id branches; tagged (:port:name):
   XEQXRCL XEQXSTO XEQXPURGE (their tagged branches); COMPEVAL = xEVAL's list branch. */
static const unsigned long a_drop = 0x03244, a_path = 0x1A125, a_updir = 0x1A15B, a_home = 0x1A140,
                           a_rcl = 0x20B81 /* XEQRCL */, a_purge = 0x1854F /* ?PURGE_HERE */,
                           a_sto = 0x18513 /* ?STO_HERE */, a_pgdir = 0x18595 /* XEQPGDIR */,
                           a_eval = 0x18EBA /* COMPEVAL */, a_xrcl = 0x21761 /* XEQXRCL */,
                           a_xsto = 0x2150F /* XEQXSTO (moved: nl_rom; HP49G a FLASHPTR) */, a_xpurge = 0x217F1 /* XEQXPURGE */;

/* ---- RPL programs built here (nibbles): :: ... ; ---- */
typedef struct { uint8_t p[4096]; long n; } pb_t;
static void pb_a(pb_t *b, unsigned long a)
{
    uint8_t t[12];
    int k = nl_rom_nibs(&W.hp, (long)a, t);
    if (b->n + k <= (long)sizeof b->p)
        memcpy(b->p + b->n, t, (size_t)k);
    b->n += k;
}
static void pb_id(pb_t *b, const unsigned char *id, int l)
{
    pb_a(b, 0x02E48);
    if (b->n + 2 + 2 * l > (long)sizeof b->p)
        return;
    b->p[b->n++] = (uint8_t)(l & 15);
    b->p[b->n++] = (uint8_t)(l >> 4 & 15);
    for (int i = 0; i < l; i++) {
        b->p[b->n++] = id[i] & 15;
        b->p[b->n++] = id[i] >> 4;
    }
}
static void pb_tag(pb_t *b, int port, const unsigned char *id, int l)     /* :port:name */
{
    char t[4];
    int tl = snprintf(t, sizeof t, "%d", port);
    pb_a(b, 0x02AFC);
    b->p[b->n++] = (uint8_t)tl;
    b->p[b->n++] = 0;
    for (int i = 0; i < tl; i++) {
        b->p[b->n++] = (uint8_t)(t[i] & 15);
        b->p[b->n++] = (uint8_t)(t[i] >> 4);
    }
    pb_id(b, id, l);
}
/* HOME's hidden directory (Hack CDHD): SetHiddenRes makes it CONTEXT and STOPSIGN, SYSSTOPSIGN
   puts STOPSIGN back to HOME. A null-named ID can't reach it (PATH there gives { HOME '' }). */
static const unsigned long a_sethidden = 0x640BE, a_sysstop = 0x08DC4;

/* { HOME A B } xEVAL: into that directory; a first null name = the hidden directory:
   SetHiddenRes SYSSTOPSIGN { B } xEVAL */
static void pb_go(pb_t *b, unsigned char id[][128], const unsigned char *l, int n)
{
    int i = 0;
    if (n > 0 && !l[0]) {
        pb_a(b, a_sethidden);
        pb_a(b, a_sysstop);
        if (n == 1)
            return;
        pb_a(b, 0x02A74);
        i = 1;
    } else {
        pb_a(b, 0x02A74);
        pb_a(b, 0x1A140);               /* xHOME */
    }
    for (; i < n; i++)
        pb_id(b, id[i], l[i]);
    pb_a(b, 0x0312B);
    pb_a(b, a_eval);
}

/* the directory in view, as pb_go's ids (W.pathv is UTF-8); -1 if unknown */
static int cur_ids(unsigned char id[][128], unsigned char *l)
{
    int n = W.pathn;
    for (int i = 0; i < n; i++) {
        long k = 0;
        unsigned char *h = utf8_to_hp(W.pathv[i], &k);
        l[i] = (unsigned char)(h && k < 128 ? k : 0);
        if (l[i])
            memcpy(id[i], h, l[i]);
        free(h);
    }
    return n;
}
static int in_hidden(void)
{
    return W.pathn > 0 && !W.pathv[0][0];
}
static int pb_run(pb_t *b)
{
    pb_a(b, 0x0312B);
    if (b->n > (long)sizeof b->p)
        return NL_ERR;
    return nl_exec(&W.hp, b->p, b->n, 60.0);
}
static void pb_init(pb_t *b)
{
    b->n = 0;
    pb_a(b, 0x02D9D);
}

/* PATH: { HOME name ... } read and dropped */
/* PATH's list (o, n nibbles; freed here) into W.pathv */
static int path_set(uint8_t *o, long n)
{
    long j = 5;
    int k = -1;
    char v[WPATH_MAX][130];
    if (n < 10 || nl_nibs_num(o) != 0x02A74) {
        free(o);
        setst(1, "path: not a list");
        return NL_ERR;
    }
    while (j + 5 <= n && nl_nibs_num(o + j) != 0x0312B) {
        if (nl_nibs_num(o + j) == 0x02E48 && j + 7 <= n) {
            int l = o[j + 5] | o[j + 6] << 4;
            unsigned char b[256];
            for (int i = 0; i < l && j + 8 + 2 * i < n; i++)
                b[i] = (unsigned char)(o[j + 7 + 2 * i] | o[j + 8 + 2 * i] << 4);
            if (k >= 0 && k < WPATH_MAX) {
                char *u = hp_to_utf8(b, l);
                snprintf(v[k], sizeof v[k], "%s", u ? u : "?");
                free(u);
            }
            j += 7 + 2 * l;
        } else
            j += 5;                     /* xHOME */
        k++;
    }
    free(o);
    SDL_LockMutex(W.mu);
    W.pathn = k < 0 ? 0 : k < WPATH_MAX ? k : WPATH_MAX;
    memcpy(W.pathv, v, sizeof v);
    SDL_UnlockMutex(W.mu);
    return NL_OK;
}

static int do_path(void)
{
    if (W.hp.cancel)                    /* after a Cancel: no refreshes */
        return NL_ECANCEL;
    uint8_t *o;
    long n;
    int r = nl_run_get(&W.hp, &a_path, 1, &o, &n), r2;
    if (r && n < 0)
        return hpfail("path", r);
    r2 = nl_drop_later(&W.hp, 1);
    if (r || r2) {
        if (!r)
            free(o);
        return hpfail("path", r ? r : r2);
    }
    return path_set(o, n);
}

/* the last load_file: an ASCII transfer file (%%HP: T() A() F();): its text as the string, to be
   compiled on the HP (compile_text) with the header's angle mode (0 D, 1 R, 2 G) and radix (0 '.') */
static int lf_text, lf_angle, lf_radix;

/* the header's T A F; returns the text's start (after the ';') */
static long txt_header(const uint8_t *b, long k, int *t)
{
    long i = 5;
    *t = 3, lf_angle = 0, lf_radix = 0;
    for (; i < k && b[i] != ';' && b[i] != '\n'; i++)
        if (i + 2 < k && b[i + 1] == '(') {
            char v = (char)b[i + 2];
            if (b[i] == 'T' && v >= '0' && v <= '3')
                *t = v - '0';
            else if (b[i] == 'A')
                lf_angle = v == 'R' ? 1 : v == 'G' ? 2 : 0;
            else if (b[i] == 'F')
                lf_radix = v == ',';
        }
    return i < k && b[i] == ';' ? i + 1 : i;
}

/* a PC file as an object: an HP binary file, an ASCII transfer file's text (as_string -1, %%HP:
 * header: lf_text set, the text as a string), or (as_string 1, or -1 and no header) its bytes
 * as a string (02A2C, length, bytes); NL_OK, else the status line is set */
static int load_file(const char *path, int as_string, uint8_t **o, long *n)
{
    int autodet = as_string < 0;
    lf_text = 0;
    FILE *f = fopen(path, "rb");
    long k;
    char h[8] = { 0 };
    if (!f || fseek(f, 0, SEEK_END) || (k = ftell(f)) < 0 || fseek(f, 0, SEEK_SET)) {
        if (f)
            fclose(f);
        setst(1, "%s: cannot read", base(path));
        return NL_EFILE;
    }
    if (as_string < 0)
        as_string = !nl_hphead(h, fread(h, 1, 7, f));
    if (!as_string) {
        fclose(f);
        int r = nl_read_hpfile(path, o, n, W.hp.msg);
        if (r)
            fail(base(path), r);
        return r;
    }
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)k + 1), *x = malloc((size_t)(10 + 2 * k) + 6);
    if (!b || !x || fread(b, 1, (size_t)k, f) != (size_t)k) {
        fclose(f);
        free(b);
        free(x);
        setst(1, "%s: cannot read", base(path));
        return NL_EFILE;
    }
    fclose(f);
    if (autodet && k >= 5 && !memcmp(b, "%%HP:", 5)) {
        int t;
        long s0 = txt_header(b, k, &t), m;
        unsigned char *d = kermit_to_hp(b + s0, k - s0, t, &m);
        if (!d) {
            free(b);
            free(x);
            setst(1, "%s: out of memory", base(path));
            return NL_ENOMEM;
        }
        memcpy(b, d, (size_t)m);
        free(d);
        k = m;
        lf_text = 1;
    }
    nl_num_nibs(0x02A2C, x);
    nl_num_nibs((unsigned long)(5 + 2 * k), x + 5);
    for (long i = 0; i < k; i++) {
        x[10 + 2 * i] = b[i] & 15;
        x[11 + 2 * i] = b[i] >> 4;
    }
    free(b);
    *o = x;
    *n = 10 + 2 * k;
    return NL_OK;
}

/* the uploaded text on level 1 compiled: :: # angle # radix nltxt ; (the HP's flags kept) */
static int compile_text(void)
{
    uint8_t *code, *o;
    long nc;
    int r;
    if ((r = nl_code(W.hp.wmodel, "nltxt", -1, -1, &code, &nc, W.hp.msg)))
        return r;
    if (!(o = malloc((size_t)(30 + nc + 1)))) {     /* (+1: nl_num_nibs writes 6) */
        free(code);
        return NL_ENOMEM;
    }
    nl_num_nibs(0x02D9D, o);
    nl_num_nibs(0x02911, o + 5);
    nl_num_nibs((unsigned long)lf_angle, o + 10);
    nl_num_nibs(0x02911, o + 15);
    nl_num_nibs((unsigned long)lf_radix, o + 20);
    memcpy(o + 25, code, (size_t)nc);
    nl_num_nibs(0x0312B, o + 25 + nc);
    r = nl_exec(&W.hp, o, 30 + nc, 120.0);
    free(code);
    free(o);
    return r;
}

/* the PC file name as an HP name: without its extension */
static int file_id(const char *path, unsigned char *id)
{
    char nm[64];
    snprintf(nm, sizeof nm, "%s", base(path));
    char *dot = strrchr(nm, '.');
    if (dot && dot != nm)
        *dot = 0;
    int l = (int)strlen(nm);
    memcpy(id, nm, (size_t)l);
    return l;
}

/* :: :port:x xSTO/xRCL ; with x = the library number (real) or a name (ID); sto: object on level 1 */
/* the body of run_tagged into p (at least 5 + 2 + 4 + 21 + 2 + 256 + 5 + 6 nibbles): its length */
static long tagged_body(int port, int libnum, const unsigned char *id, int idlen, unsigned long cmd, uint8_t *p)
{
    long n = 0;
    char t[4];
    int tl = snprintf(t, sizeof t, "%d", port);
    nl_num_nibs(0x02AFC, p);                /* tagged: tag, then the object */
    n = 5;
    p[n++] = (uint8_t)tl;
    p[n++] = 0;
    for (int i = 0; i < tl; i++) {
        p[n++] = (uint8_t)(t[i] & 15);
        p[n++] = (uint8_t)(t[i] >> 4);
    }
    if (libnum >= 0) {
        nl_real_nibs(libnum, p + n);
        n += 21;
    } else {
        nl_num_nibs(0x02E48, p + n);
        n += 5;
        p[n++] = (uint8_t)(idlen & 15);
        p[n++] = (uint8_t)(idlen >> 4 & 15);
        for (int i = 0; i < idlen; i++) {
            p[n++] = id[i] & 15;
            p[n++] = id[i] >> 4;
        }
    }
    cmd = cmd == a_rcl ? a_xrcl : cmd == a_sto ? a_xsto : cmd == a_purge ? a_xpurge : cmd;
    return n + nl_rom_nibs(&W.hp, (long)cmd, p + n);
}

static int run_tagged(int port, int libnum, const unsigned char *id, int idlen, unsigned long cmd)
{
    uint8_t p[5 + 2 + 4 + 21 + 2 + 256 + 12 + 6];
    return nl_exec_body(&W.hp, p, tagged_body(port, libnum, id, idlen, cmd, p), 60.0);
}

/* a backup object (02B62, length, name count + chars + count, the object, CRC BINT) into port k as
   :k:NAME STO makes it: its object up, then stored by its name (nlinst is for libraries only) */
static int bak_store(const uint8_t *o, long n, int k)
{
    unsigned char id[256];
    int l = n > 12 ? o[10] | o[11] << 4 : -1;
    long i = 12 + 2L * l + 2;           /* the object */
    if (l < 1 || i + 10 >= n)
        return snprintf(W.hp.msg, sizeof W.hp.msg, "not a backup object"), NL_ERR;
    for (int c = 0; c < l; c++)
        id[c] = (unsigned char)(o[12 + 2 * c] | o[13 + 2 * c] << 4);
    int r = nl_upload(&W.hp, o + i, n - 10 - i, 1, NULL);
    return r ? r : run_tagged(k, -1, id, l, a_sto);
}

/* the view after a Swap/Clear/Drop that succeeded: 1 = done, 0 = re-read (view not complete) */
static int apply_local(const wreq_t *q)
{
    int ok = 1;
    SDL_LockMutex(W.mu);
    long d = W.depth, n = d < WSTK_MAX ? d : WSTK_MAX;
    if (d < 0 || W.stk_stale)
        ok = 0;
    else if (q->local == LOCAL_SWAP && d >= 2) {
        stklevel_t t = W.stack[0];
        W.stack[0] = W.stack[1];
        W.stack[1] = t;
    } else if (q->local == LOCAL_CLEAR)
        W.depth = 0;
    else if (q->local == LOCAL_DROP && d <= WSTK_MAX) {    /* no unseen levels move in */
        long k = 0;
        for (long i = 0; i < n; i++)
            if (!(q->mask >> i & 1))
                W.stack[k++] = W.stack[i];
        W.depth = k;
    } else
        ok = 0;
    SDL_UnlockMutex(W.mu);
    return ok;
}

/* the depth the next program starts from: the stack view's while it is fresh (the held drops run
 * first in that program; no R that would send them on their own), else read */
static long depth_now(void)
{
    SDL_LockMutex(W.mu);
    long d = W.stk_stale ? -1 : W.depth;
    SDL_UnlockMutex(W.mu);
    if (d < 0 && nl_depth(&W.hp, &d))
        d = -1;
    return d;
}

/* After an HP error in one of our helper programs (Open, Recall, Purge, Download): the command
 * put its arguments back (as on the command line); drop the stack back to depth d0, the depth
 * before, so the user's stack is as it was. Keeps the status line (the error). */
static void unjunk(long d0)
{
    long d;
    uint8_t p[26];
    if (d0 < 0 || nl_depth(&W.hp, &d) || d <= d0)
        return;
    nl_num_nibs(0x02D9D, p);
    nl_num_nibs(0x02911, p + 5);        /* # d-d0 NDROP */
    nl_num_nibs((unsigned long)(d - d0), p + 10);
    nl_num_nibs(0x0326E, p + 15);
    nl_num_nibs(0x0312B, p + 20);
    W.hp.loud = 1;                      /* a loud action may have shown the junk: redraw */
    nl_exec(&W.hp, p, 25, 60.0);
}

/* ---- preview (OP_PEEK): objects read for the preview window, cached until the HP may change ---- */
#define PVC 24
static wpeek_t pvc[PVC];                /* nibs NULL: free slot */
static int pvc_next;

static int pv_same(const wpeek_t *a, const wreq_t *q)
{
    return a->src == q->src && a->level == q->level && a->libnum == q->libnum && a->idlen == q->idlen &&
           !memcmp(a->id, q->id, (size_t)q->idlen);
}

static void pv_flush(void)
{
    for (int i = 0; i < PVC; i++) {
        free(pvc[i].nibs);
        pvc[i].nibs = NULL;
    }
}

/* the result for the UI: a copy of e (nibs copied), or the error text */
static void pv_post(const wreq_t *q, const wpeek_t *e, const char *err)
{
    SDL_LockMutex(W.mu);
    free(W.pv.nibs);
    memset(&W.pv, 0, sizeof W.pv);
    W.pv.src = q->src;
    W.pv.level = q->level;
    W.pv.libnum = q->libnum;
    W.pv.idlen = q->idlen;
    memcpy(W.pv.id, q->id, (size_t)q->idlen);
    if (e && (W.pv.nibs = malloc((size_t)e->n + 1))) {
        memcpy(W.pv.nibs, e->nibs, (size_t)e->n);
        W.pv.n = e->n;
        W.pv.size = e->size;
    } else
        snprintf(W.pv.err, sizeof W.pv.err, "%s", err ? err : "out of memory");
    static int seq;
    W.pv.seq = ++seq;
    SDL_UnlockMutex(W.mu);
}

/* a stack level's object, its first cap nibbles */
static int peek_level(long level, long cap, uint8_t **o, long *n, long *size)
{
    long addr;
    int r = nl_level(&W.hp, level, size, &addr);
    if (r)
        return r;
    *n = *size < cap ? *size : cap;
    if (!(*o = malloc((size_t)*n + 1)))
        return NL_ENOMEM;
    if ((r = nl_read_any(&W.hp, addr, *n, 0, *o))) {
        free(*o);
        *o = NULL;
    }
    return r;
}

static void do_peek(const wreq_t *q, long d0)
{
    long cap = q->to ? 0x7FFFFFFF : PV_CAP, n = 0, size = 0;
    uint8_t *o = NULL;
    int r, i;
    for (i = 0; i < PVC; i++)           /* cached: no HP call at all */
        if (pvc[i].nibs && pv_same(&pvc[i], q) && (pvc[i].n == pvc[i].size || !q->to)) {
            pv_post(q, &pvc[i], NULL);
            return;
        }
    opname("preview");
    if (q->src == XS_PORT) {            /* straight from the port, else :n:x RCL */
        r = port_direct(q, &o, &n, cap, &size);
        if (r == PD_STALE) {            /* :n:x RCL + its first cap nibbles: one batch, DROP held */
            uint8_t p[5 + 2 + 4 + 21 + 2 + 256 + 12 + 6];
            long np = tagged_body((int)q->level, q->libnum, q->id, q->idlen, a_rcl, p);
            if (!(r = nl_get_body_cap(&W.hp, p, np, cap, &o, &n, &size)) || n >= 0) {
                int r2 = nl_drop_later(&W.hp, 1);
                r = r ? r : r2;
            } else if (r == NL_EHP)
                unjunk(d0);
        }
    } else if (q->src == XS_DIR) {      /* RCL (no copy: the variable's own object) + read: one batch */
        uint8_t p[5 * 6 + 4 + 4 * 128 + 6];
        long np = id_body(q->id, q->idlen, 1, a_rcl, p);
        if (!(r = nl_get_body_cap(&W.hp, p, np, cap, &o, &n, &size)) || n >= 0) {
            int r2 = nl_drop_later(&W.hp, 1);
            r = r ? r : r2;
        } else if (r == NL_EHP)
            unjunk(d0);
    } else
        r = peek_level(q->level, cap, &o, &n, &size);
    if (r) {
        free(o);
        char t[200];
        snprintf(t, sizeof t, "%s", r == NL_EHP ? hperrtext() : W.hp.msg[0] ? W.hp.msg : "failed");
        pv_post(q, NULL, t);
        if (r != NL_EHP && r != NL_ECANCEL)
            fail("preview", r);
        return;
    }
    wpeek_t *e = &pvc[pvc_next];
    pvc_next = (pvc_next + 1) % PVC;
    for (i = 0; i < PVC; i++)           /* a part read before: the whole one replaces it */
        if (pvc[i].nibs && pv_same(&pvc[i], q))
            e = &pvc[i];
    free(e->nibs);
    memset(e, 0, sizeof *e);
    e->src = q->src;
    e->level = q->level;
    e->libnum = q->libnum;
    e->idlen = q->idlen;
    memcpy(e->id, q->id, (size_t)q->idlen);
    e->nibs = o;
    e->n = n;
    e->size = size;
    pv_post(q, e, NULL);
    setst(0, "preview: %ld nibbles%s", size, n < size ? " (a part)" : "");
}

/* ---- backup: one stored .zip (HOME.hp, portN/..., manifest.txt) ---- */
static long bk_base, bk_total;

static void bk_progress(void *ud, long done, long total)
{
    (void)ud;
    (void)total;
    progress(NULL, bk_base + done, bk_total);
}

/* HOME as ARCHIVE writes it: a backup object "HOME" holding HOME's rrp with no attached-library
   list (#7FF); read in place between HOMETOP and PORT0TOP, no copy on the HP */
static int home_backup(uint8_t **out, long *nout)
{
    nl_t *hp = &W.hp;
    uint8_t c[10], *d;
    int r;
    if ((r = nl_read(hp, nl_ram(hp, 0x80711), 10, c)))              /* HOMETOP, PORT0TOP */
        return r;
    long a = (long)nl_nibs_num(c), n = (long)nl_nibs_num(c + 5) - a;
    if (n < 13 || n > 0x40000) {
        snprintf(hp->msg, sizeof hp->msg, "HOME: odd size %ld", n);
        return NL_ERR;
    }
    if (!(d = malloc((size_t)n)))
        return NL_ENOMEM;
    if ((r = nl_read_any(hp, a, n, 0, d))) {
        free(d);
        return r;
    }
    long cnt = d[5] | d[6] << 4 | d[7] << 8, skip = cnt == 0x7FF ? 0 : 13 * cnt;  /* lib, 2 pointers */
    if (nl_nibs_num(d) != 0x02A96 || 8 + skip + 5 > n) {
        free(d);
        snprintf(hp->msg, sizeof hp->msg, "HOME: not a directory at #%05lX", a);
        return NL_ERR;
    }
    if (skip)
        memmove(d + 8, d + 8 + skip, (size_t)(n - 8 - skip));
    d[5] = 0xF, d[6] = 0xF, d[7] = 7;
    r = nl_backup((const unsigned char *)"HOME", 4, d, n - skip, out, nout);
    free(d);
    return r;
}

/* the system + user flags as RCLF leaves them ({ #sys #user }), off the HP's stack again */
static int get_flags(uint8_t **o, long *n)
{
    const unsigned long rclf = RA(0x1C619);         /* xRCLF */
    int r = nl_run_get(&W.hp, &rclf, 1, o, n), r2;
    if (r && *n < 0)
        return r;
    r2 = nl_drop_later(&W.hp, 1);
    if (!r && (r2 || *n < 10 || nl_nibs_num(*o) != 0x02A74)) {
        free(*o);
        if (!r2)
            snprintf(W.hp.msg, sizeof W.hp.msg, "RCLF: not a list");
        r = r2 ? r2 : NL_ERR;
    }
    return r;
}

typedef struct bkitem {
    int port, libnum, attached;
    long loc, size;                 /* loc: PLOC */
    unsigned prolog;
    char file[300], name[200];
} bkitem_t;

static void do_backup(const wreq_t *q)
{
    nl_t *hp = &W.hp;
    struct stat st;
    bkitem_t *it = NULL;
    nl_zip_t *z = NULL;
    uint8_t *o = NULL;
    long n, ni = 0, home = 0;
    int r, cut = 0;
    Uint64 t0 = SDL_GetTicks();
    char *man = NULL, line[700], *hl = NULL;   /* hl: HOME's entries (manifest lines) */
    size_t mann = 0, hln = 0;
    opname("backup");
    if (!stat(q->path, &st)) {
        setst(1, "%s exists: choose another name", base(q->path));
        return;
    }
    if (!q->mask && q->move) {          /* HOME alone: one HPHP48 file, the backup object */
        uint8_t *o;
        long n;
        setst(0, "backup: HOME ...");
        if ((r = home_backup(&o, &n)) || (r = nl_write_hpfile(q->path, o, n, hp->wmodel, hp->msg))) {
            if (!r)
                free(o);
            fail("backup", r);
            return;
        }
        free(o);
        setst(0, "backup %s: HOME, %ld nibbles, %.1f s", base(q->path), n, (double)(SDL_GetTicks() - t0) / 1000);
        return;
    }
    if (q->mask && do_ports())
        return;
    SDL_LockMutex(W.mu);
    if (q->mask && (it = calloc((size_t)W.ports.no + 1, sizeof *it)))
        for (int k = 0; k < W.ports.np; k++) {
            const hpport_t *p = &W.ports.p[k];
            if (p->num > 63 || !(q->mask >> p->num & 1))
                continue;
            cut |= p->cut;
            for (int i = 0; i < p->n; i++) {
                const hpent_t *e = &W.ports.o[p->first + i];
                bkitem_t *b = &it[ni];
                char nm[200];
                b->port = p->num;
                b->libnum = e->libnum;
                b->attached = e->attached;
                b->loc = PLOC(e->part, e->off);
                b->size = e->size;
                b->prolog = e->prolog;
                snprintf(b->name, sizeof b->name, "%s", e->name);
                hpent_filename(e, nm, sizeof nm);
                snprintf(b->file, sizeof b->file, "port%d/%s", p->num, nm);
                for (long j = 0; j < ni; j++)       /* two titles alike: the second gets its number */
                    if (!strcmp(it[j].file, b->file)) {
                        snprintf(b->file, sizeof b->file, "port%d/%d.lib", p->num, e->libnum);
                        break;
                    }
                ni++;
            }
        }
    SDL_UnlockMutex(W.mu);
    if (q->mask && !it) {
        fail("backup", NL_ENOMEM);
        return;
    }
    bk_total = 0;
    for (long i = 0; i < ni; i++)
        bk_total += it[i].size;
    if (q->move) {                      /* HOME's size for the progress bar */
        uint8_t c[10];
        if ((r = nl_read(hp, nl_ram(hp, 0x80711), 10, c))) {
            free(it);
            fail("backup", r);
            return;
        }
        home = (long)nl_nibs_num(c + 5) - (long)nl_nibs_num(c);
        bk_total += home;
    }
    if ((r = nl_zip_create(&z, q->path, hp->msg))) {
        free(it);
        fail("backup", r);
        return;
    }
    time_t now = time(NULL);
    struct tm tm;
    char date[40];
    localtime_r(&now, &tm);
    strftime(date, sizeof date, "%Y-%m-%d %H:%M:%S", &tm);
#define MAN(...) do { int l_ = snprintf(line, sizeof line, __VA_ARGS__); char *m_ = realloc(man, mann + (size_t)l_ + 1); \
                      if (m_) { man = m_; memcpy(man + mann, line, (size_t)l_ + 1); mann += (size_t)l_; } } while (0)
    MAN("niblink backup 2\nmodel %s\ndate %s\n", NL_MODEL(hp)->name, date);
    MAN("# file\tport\tkind\tnumber or name\tattached\tnibbles\tcrc\n");
    hp->progress = bk_progress;
    bk_base = 0;
    if (q->move) {
        setst(0, "backup: HOME ...");
        if ((r = home_backup(&o, &n)))
            goto out;
        if ((r = nl_zip_add_hp(z, "HOME.hp", o, n, hp->wmodel, hp->msg)))
            goto out;
        MAN("HOME.hp\t-\thome\tHOME\t-\t%ld\t%04X\n", n, nl_crc(o, (size_t)n, 0));
        if ((r = rs_lines(o, n, &hl, &hln, hp->msg)))
            goto out;
        free(o);
        o = NULL;
        bk_base += home;
        if ((r = get_flags(&o, &n)) || (r = nl_zip_add_hp(z, "flags.hp", o, n, hp->wmodel, hp->msg)))
            goto out;
        MAN("flags.hp\t-\tflags\tRCLF\t-\t%ld\t%04X\n", n, nl_crc(o, (size_t)n, 0));
        free(o);
        o = NULL;
    }
    for (long i = 0; i < ni; i++) {
        bkitem_t *b = &it[i];
        setst(0, "backup: %s ...", b->file);
        if ((r = port_obj(b->loc, b->size, b->prolog, 0, &o))) {
            if (r == PD_STALE) {
                snprintf(hp->msg, sizeof hp->msg, "port %d changed while reading: list it again", b->port);
                r = NL_ERR;
            }
            goto out;
        }
        if ((r = nl_zip_add_hp(z, b->file, o, b->size, hp->wmodel, hp->msg)))
            goto out;
        if (b->libnum >= 0)
            MAN("%s\t%d\tlib\t%d\t%s\t%ld\t%04X\n", b->file, b->port, b->libnum, b->attached ? "attached" : "-",
                b->size, nl_crc(o, (size_t)b->size, 0));
        else
            MAN("%s\t%d\tbak\t%s\t-\t%ld\t%04X\n", b->file, b->port, b->name, b->size, nl_crc(o, (size_t)b->size, 0));
        free(o);
        o = NULL;
        bk_base += b->size;
    }
    if (cut)
        MAN("# incomplete: an unknown object stopped the walk of a port\n");
    if (hl && man) {                    /* (longer than MAN's line) */
        char *x = realloc(man, mann + hln + 1);
        if (x) {
            man = x;
            memcpy(man + mann, hl, hln + 1);
            mann += hln;
        } else
            free(man), man = NULL;
    }
    if (!man)
        r = NL_ENOMEM;
    else
        r = nl_zip_add(z, "manifest.txt", (const uint8_t *)man, mann, hp->msg);
#undef MAN
out:
    hp->progress = progress;
    free(o);
    free(it);
    free(man);
    free(hl);
    if (r) {
        nl_zip_close(z, 0, NULL);
        fail("backup", r);
        return;
    }
    if ((r = nl_zip_close(z, 1, hp->msg))) {
        fail("backup", r);
        return;
    }
    setst(0, "backup %s: %s%ld port objects, %.1f s%s", base(q->path), q->move ? "HOME + " : "", ni,
          (double)(SDL_GetTicks() - t0) / 1000, cut ? " (a port list was incomplete)" : "");
}

/* ---- incremental backup into the backup folder (bstore.h) ----
   q->path = the folder, q->label = the calculator's name, move = HOME, mask = ports, to = full
   (read everything again). HOME: nlvars lists the tree with the HP's CRC of every object; the
   address of every variable follows from the listing (the directory's link fields), so
   only what is not in an earlier backup of this calculator (same path, prolog, size, CRC) is
   read, in merged ranges, each object checked against its CRC. Ports: a library's / backup
   object's own CRC is its last 4 nibbles. Nothing changed since the latest backup: no manifest. */
typedef struct { char *s; const char *key; } ibk_t;

/* how much of m (the objects in latest's scope) is in latest, by content (prolog, size, CRC):
   percent, -1 if fewer than 5 objects to compare on either side */
static int ibk_like(const bsman_t *m, const bsman_t *latest)
{
    int n = 0, hit = 0, ln = 0;
    for (int i = 0; i < latest->n; i++)
        ln += latest->e[i].kind != BS_DIR && latest->e[i].kind != BS_FLAGS;
    for (int i = 0; i < m->n; i++) {
        const bsent_t *e = &m->e[i];
        if (e->kind == BS_DIR || e->kind == BS_FLAGS)
            continue;
        if (e->kind == BS_VAR ? !latest->home : !(e->port >= 0 && e->port < 64 && (latest->ports >> e->port & 1)))
            continue;                   /* not in that backup's scope */
        n++;
        for (int j = 0; j < latest->n; j++) {
            const bsent_t *f = &latest->e[j];
            if (f->kind != BS_DIR && f->prolog == e->prolog && f->size == e->size && f->crc == e->crc) {
                hit++;
                break;
            }
        }
    }
    return n < 5 || ln < 5 ? -1 : 100 * hit / n;
}

/* m against the latest backup of every calculator in bl: *pl = label's score (-2: no backup of it,
   -1: too little to tell), best = the best other one with *pb (-1: none) */
static void ibk_scores(const bsman_t *m, const bslist_t *bl, const char *label, int *pl, char *best, size_t bl_,
                       int *pb)
{
    *pl = -2, *pb = -1;
    best[0] = 0;
    for (int i = 0; i < bl->n; i++) {   /* newest first within a name */
        bsman_t o;
        if ((i && !strcmp(bl->b[i].name, bl->b[i - 1].name)) || bs_read(bl->b[i].path, &o, NULL))
            continue;
        int k = ibk_like(m, &o);
        if (!strcmp(o.name, label))
            *pl = k;
        else if (k > *pb)
            *pb = k, snprintf(best, bl_, "%s", o.name);
        bs_free(&o);
    }
}

static int ibk_cmp(const void *a, const void *b)
{
    return strcmp(((const ibk_t *)a)->s, ((const ibk_t *)b)->s);
}

static char *ibk_sig(const bsman_t *m, int i)     /* path|prolog|size|crc (malloc'ed) */
{
    char p[4096], *s;
    const bsent_t *e = &m->e[i];
    bs_path(m, i, p, sizeof p);
    size_t l = strlen(p) + 40;
    if ((s = malloc(l)))
        snprintf(s, l, "%s|%05X|%ld|%ld", p, e->prolog, e->size, e->crc);
    return s;
}

/* HOME's listing (newest first, a directory followed by its entries) -> m's entries in memory
   order with each object's address in addr[]; dir = listing index of the directory (-1 HOME),
   at = its object's address, size = its size, par = its index in m (-1) */
static int ibk_tree(const hplist_t *t, int dir, long at, long size, int par, int depth, long libs_exp,
                    bsman_t *m, long **addr, int *acap, char *msg)
{
    int nk = 0, *kid = NULL, r = NL_OK;
    long sum = 0;
    for (int i = 0; i < t->n; i++)
        if (t->e[i].parent == dir) {
            int *x = realloc(kid, (size_t)(nk + 1) * sizeof *x);
            if (!x) {
                free(kid);
                return NL_ENOMEM;
            }
            kid = x;
            kid[nk++] = i;
            sum += 5 + (t->e[i].idlen ? 4 + 2 * t->e[i].idlen : 2) + t->e[i].size;
        }
    long libs = size - 13 - sum;                        /* HOME: its attached-library entries */
    if (libs != libs_exp) {
        free(kid);
        snprintf(msg, NL_MSGLEN, "HOME changed while listing (a directory's size doesn't add up): back up again");
        return NL_ERR;
    }
    long a = at + 13 + libs;                            /* the first variable's link field */
    for (int k = nk - 1; k >= 0 && !r; k--) {          /* oldest first */
        const hpent_t *h = &t->e[kid[k]];
        bsent_t *e;
        if ((r = bs_add(m, &e)))
            break;
        int me = m->n - 1;
        if (me >= *acap) {
            long *x = realloc(*addr, (size_t)(*acap = 2 * *acap + 64) * sizeof *x);
            if (!x) {
                r = NL_ENOMEM;
                break;
            }
            *addr = x;
        }
        a += 5 + (h->idlen ? 4 + 2 * h->idlen : 2);
        (*addr)[me] = a;
        e->kind = h->prolog == 0x02A96 ? BS_DIR : BS_VAR;
        e->depth = depth;
        e->parent = par;
        e->hidden = h->hidden;
        memcpy(e->id, h->id, (size_t)h->idlen);
        e->idlen = h->idlen;
        snprintf(e->name, sizeof e->name, "%s", h->name);
        e->prolog = h->prolog;
        e->size = h->size;
        e->crc = h->crc;
        e->port = e->libnum = -1;
        if (e->kind == BS_DIR) {        /* a subdirectory's field: one attached library number (#7FF none) */
            e->nhdr = 3;
            if ((r = nl_read(&W.hp, a + 5, 3, e->hdr)))
                break;
            r = ibk_tree(t, kid[k], a, h->size, me, depth + 1, 0, m, addr, acap, msg);
        }
        a += h->size;
    }
    free(kid);
    return r;
}

static void do_ibackup(const wreq_t *q)
{
    nl_t *hp = &W.hp;
    const char *dir = q->path;
    bslist_t bl = { NULL, 0, 0 };
    bsman_t *prev = NULL, m;
    int nprev = 0, r = NL_OK, nsig = 0, cut = 0;
    ibk_t *sig = NULL;
    long *addr = NULL, nread = 0, nobj = 0, nnew = 0;
    int acap = 0;
    hplist_t t = { NULL, 0 };
    uint8_t *buf = NULL, *o = NULL;
    char latest[20] = "";
    Uint64 t0 = SDL_GetTicks();
    static wreq_t sw_q;                 /* clearly another calculator: backed up again as that one */
    int sw = 0;
    memset(&m, 0, sizeof m);
    opname("backup");
    /* the earlier backups of this calculator: their objects by signature */
    if ((r = bs_list(dir, &bl, hp->msg)))
        goto out;
    for (int i = 0; i < bl.n && nprev < 64; i++) {
        if (strcmp(bl.b[i].name, q->label))
            continue;
        bsman_t *x = realloc(prev, (size_t)(nprev + 1) * sizeof *x);
        if (!x) {
            r = NL_ENOMEM;
            goto out;
        }
        prev = x;
        memset(&prev[nprev], 0, sizeof *prev);
        if (bs_read(bl.b[i].path, &prev[nprev], hp->msg))
            continue;                   /* a broken manifest: not used */
        if (!nprev)
            snprintf(latest, sizeof latest, "%s", prev[0].date);
        nprev++;
    }
    if (!q->to)
        for (int j = 0; j < nprev; j++)
            for (int i = 0; i < prev[j].n; i++) {
                if (prev[j].e[i].kind == BS_DIR || !prev[j].e[i].key[0])
                    continue;
                ibk_t *x = realloc(sig, (size_t)(nsig + 1) * sizeof *x);
                if (!x || !(x[nsig].s = ibk_sig(&prev[j], i))) {
                    if (x)
                        sig = x;
                    r = NL_ENOMEM;
                    goto out;
                }
                sig = x;
                x[nsig++].key = prev[j].e[i].key;
            }
    if (nsig)
        qsort(sig, (size_t)nsig, sizeof *sig, ibk_cmp);
    snprintf(m.name, sizeof m.name, "%s", q->label);
    snprintf(m.model, sizeof m.model, "%s", NL_MODEL(hp)->name);
    {
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        strftime(m.date, sizeof m.date, "%Y-%m-%d %H:%M:%S", &tm);
    }
    /* HOME: the listing with CRCs, the addresses, then what is new */
    if (q->move) {
        uint8_t c[10];
        setst(0, "backup %s: listing HOME ...", q->label);
        if ((r = hpdir_provider->list(hp, HPDIR_TREE | HPDIR_HIDDEN | HPDIR_CRC | HPDIR_HOME, &t)))
            goto out;
        if ((r = nl_read(hp, nl_ram(hp, NL_HOMETOP), 10, c)))   /* HOMETOP, PORT0TOP */
            goto out;
        long a = (long)nl_nibs_num(c), n = (long)nl_nibs_num(c + 5) - a;
        uint8_t h[8];
        if ((r = nl_read(hp, a, 8, h)))
            goto out;
        long cnt = h[5] | h[6] << 4 | h[7] << 8;
        if (nl_nibs_num(h) != 0x02A96 || n < 13) {
            snprintf(hp->msg, sizeof hp->msg, "HOME: not a directory at #%05lX", a);
            r = NL_ERR;
            goto out;
        }
        m.home = 1;
        /* HOME's own library entries count in its size; ibk_tree checks the sum */
        if ((r = ibk_tree(&t, -1, a, n, -1, 0, cnt == 0x7FF ? 0 : 13 * cnt, &m, &addr, &acap, hp->msg)))
            goto out;
    }
    if (q->move && q->sub != IBK_IDENTIFY) {    /* the flags (not in ARCHIVE): one more object */
        bsent_t *e;
        long fn;
        if ((r = get_flags(&o, &fn)) || (r = bs_add(&m, &e)))
            goto out;
        if (m.n > acap) {
            long *x = realloc(addr, (size_t)(acap = 2 * acap + 64) * sizeof *x);
            if (!x) {
                r = NL_ENOMEM;
                goto out;
            }
            addr = x;
        }
        addr[m.n - 1] = 0;
        e->kind = BS_FLAGS;
        e->parent = e->port = e->libnum = -1;
        snprintf(e->name, sizeof e->name, "flags");
        e->prolog = 0x02A74;
        e->size = fn;
        e->crc = nl_crc(o, (size_t)fn, 0);
        r = bs_put(dir, o, fn, e->key, hp->msg);
        free(o);
        o = NULL;
        if (r)
            goto out;
    }
    int nhome = m.n;
    /* the ports: their objects as listed */
    if (q->mask) {
        if ((r = do_ports()))
            goto out_quiet;
        opname("backup");
        SDL_LockMutex(W.mu);
        for (int k = 0; k < W.ports.np && !r; k++) {
            const hpport_t *p = &W.ports.p[k];
            if (p->num > 63 || !(q->mask >> p->num & 1))
                continue;
            m.ports |= (uint64_t)1 << p->num;
            cut |= p->cut;
            for (int i = 0; i < p->n && !r; i++) {
                const hpent_t *h = &W.ports.o[p->first + i];
                bsent_t *e;
                char nm[200];
                if ((r = bs_add(&m, &e)))
                    break;
                if (m.n > acap) {
                    long *x = realloc(addr, (size_t)(acap = 2 * acap + 64) * sizeof *x);
                    if (!x) {
                        r = NL_ENOMEM;
                        break;
                    }
                    addr = x;
                }
                addr[m.n - 1] = PLOC(h->part, h->off);    /* ports: PLOC, HOME: the address */
                e->kind = h->libnum >= 0 ? BS_LIB : BS_BAK;
                e->parent = -1;
                e->port = p->num;
                e->libnum = h->libnum;
                e->attached = h->attached;
                memcpy(e->id, h->id, (size_t)h->idlen);
                e->idlen = h->idlen;
                snprintf(e->name, sizeof e->name, "%s", h->name);
                e->prolog = h->prolog;
                e->size = h->size;
                e->crc = -1;
                hpent_filename(h, nm, sizeof nm);
                snprintf(e->file, sizeof e->file, "port%d/%s", p->num, nm);
                for (int j = nhome; j < m.n - 1; j++)   /* two titles alike: the second gets its number */
                    if (!strcmp(m.e[j].file, e->file)) {
                        snprintf(e->file, sizeof e->file, "port%d/%d.lib", p->num, h->libnum);
                        break;
                    }
            }
        }
        SDL_UnlockMutex(W.mu);
        if (r)
            goto out;
        m.cut = cut;
        long base = 0;
        for (int i = nhome, bp = -1; i < m.n; i++) {    /* each one's own CRC: its last 4 nibbles */
            bsent_t *e = &m.e[i];
            uint8_t c[4];
            if (e->size < 14)
                continue;
            if (PLOC_PART(addr[i]) != bp && (r = part_base(bp = PLOC_PART(addr[i]), &base)))
                goto out;
            setst(0, "backup %s: checking %s ...", q->label, e->file);
            if ((r = nl_read_port(hp, base + PLOC_OFF(addr[i]) + e->size - 4, 4, bp, c)))
                goto out;
            e->crc = c[0] | c[1] << 4 | c[2] << 8 | c[3] << 12;
        }
    }
    /* the HP has no ID: which calculator it is, from its contents (the latest backup of each name);
       a backup under the wrong name is caught here, before anything is read */
    if (!q->over) {
        int pl, pb;
        char best[64];
        ibk_scores(&m, &bl, q->label, &pl, best, sizeof best, &pb);
        if (q->sub == IBK_IDENTIFY) {   /* the dialog's guess: the connection's name while it fits */
            SDL_LockMutex(W.mu);
            if (pl >= 50 && pl + 10 >= pb)
                snprintf(W.bkg_name, sizeof W.bkg_name, "%s", q->label), W.bkg_pct = pl;
            else if (pb >= 50)
                snprintf(W.bkg_name, sizeof W.bkg_name, "%s", best), W.bkg_pct = pb;
            else
                W.bkg_name[0] = 0, W.bkg_pct = pb > pl ? pb : pl;
            W.bkg_seq++;
            SDL_UnlockMutex(W.mu);
            setst(0, W.bkg_name[0] ? "this HP looks like %s (%d%%)" : "this HP is not like any calculator backed up before",
                  W.bkg_name, W.bkg_pct);
            goto out_quiet;
        }
        if (pl >= 0 && pl < 50 && pb >= 50 && q->sub == IBK_AGAIN) {  /* clearly another one: as that one */
            wreq_t q2 = *q;
            snprintf(q2.label, sizeof q2.label, "%s", best);
            q2.sub = 0;
            SDL_LockMutex(W.mu);
            snprintf(W.bk_used, sizeof W.bk_used, "%s", best);
            W.bk_used_seq++;
            SDL_UnlockMutex(W.mu);
            sw_q = q2;
            sw = 1;
            goto out_quiet;
        }
        if ((pl >= 0 && pl < 50) || (pl == -2 && pb >= 50)) {      /* not like it / a new name for a known one */
            SDL_LockMutex(W.mu);
            W.bkwarn = 1;
            snprintf(W.bkw_name, sizeof W.bkw_name, "%s", q->label);
            W.bkw_pct = pl;
            snprintf(W.bkw_other, sizeof W.bkw_other, "%s", pb >= 50 ? best : "");
            W.bkw_opct = pb;
            SDL_UnlockMutex(W.mu);
            if (pl == -2)
                setst(0, "backup %s: stopped, this HP looks like %s (%d%%)", q->label, best, pb);
            else
                setst(0, "backup %s: stopped, the HP doesn't look like it (%d%% match)", q->label, pl);
            goto out_quiet;
        }
    }
    /* which objects are new: not in an earlier backup (or full) */
    char *need = calloc((size_t)m.n + 1, 1);
    if (!need) {
        r = NL_ENOMEM;
        goto out;
    }
    bk_total = 0;
    for (int i = 0; i < m.n; i++) {
        bsent_t *e = &m.e[i];
        if (e->kind == BS_DIR)
            continue;
        nobj++;
        if (e->kind == BS_FLAGS)        /* stored already */
            continue;
        char *s = nsig ? ibk_sig(&m, i) : NULL;
        ibk_t k = { s, NULL }, *f = s ? bsearch(&k, sig, (size_t)nsig, sizeof *sig, ibk_cmp) : NULL;
        free(s);
        if (f && e->crc >= 0 && bs_has(dir, f->key))
            snprintf(e->key, sizeof e->key, "%s", f->key);
        else
            need[i] = 1, bk_total += e->size, nnew++;
    }
    hp->progress = bk_progress;
    bk_base = 0;
    /* HOME: the new variables in ranges (gaps < 512 nibbles read along) */
    for (int i = 0; i < nhome && !r; ) {
        if (!need[i]) {
            i++;
            continue;
        }
        int j = i, last = i;
        long from = addr[i], to = addr[i] + m.e[i].size;
        for (j = i + 1; j < nhome; j++) {
            if (!need[j])
                continue;
            if (addr[j] - to >= 512)
                break;
            to = addr[j] + m.e[j].size, last = j;
        }
        if (to - from > 0x40000 + 0x1000) {
            snprintf(hp->msg, sizeof hp->msg, "HOME: odd size");
            r = NL_ERR;
            break;
        }
        setst(0, "backup %s: HOME, %ld nibbles ...", q->label, to - from);
        free(buf);
        if (!(buf = malloc((size_t)(to - from)))) {
            r = NL_ENOMEM;
            break;
        }
        if ((r = nl_read_any(hp, from, to - from, 0, buf)))
            break;
        nread += to - from;
        for (int k = i; k <= last && !r; k++) {
            bsent_t *e = &m.e[k];
            if (!need[k])
                continue;
            const uint8_t *d = buf + (addr[k] - from);
            if ((long)nl_crc(d, (size_t)e->size, 0) != e->crc) {
                snprintf(hp->msg, sizeof hp->msg, "HOME changed while reading (%s): back up again", e->name);
                r = NL_ERR;
                break;
            }
            r = bs_put(dir, d, e->size, e->key, hp->msg);
        }
        bk_base += to - from;
        i = last + 1;
    }
    /* ports: each new object whole */
    for (int i = nhome; i < m.n && !r; i++) {
        bsent_t *e = &m.e[i];
        if (!need[i])
            continue;
        setst(0, "backup %s: %s ...", q->label, e->file);
        if ((r = port_obj(addr[i], e->size, e->prolog, 0, &o))) {
            if (r == PD_STALE) {
                snprintf(hp->msg, sizeof hp->msg, "port %d changed while reading: back up again", e->port);
                r = NL_ERR;
            }
            break;
        }
        nread += e->size;
        r = bs_put(dir, o, e->size, e->key, hp->msg);
        free(o);
        o = NULL;
        bk_base += e->size;
    }
    hp->progress = progress;
    free(need);
    if (r)
        goto out;
    if (nprev && bs_same(&m, &prev[0])) {
        setst(0, "backup %s: no changes since %s (%.1f s)", q->label, latest, (double)(SDL_GetTicks() - t0) / 1000);
        goto out_quiet;
    }
    if ((r = bs_write(dir, &m, hp->msg)))
        goto out;
    int nd = 0;                         /* Settings: keep the newest q->tn backups of it */
    long nrm = 0;
    if (q->tn > 0 && bs_thin(dir, q->label, q->tn, &nd, &nrm, hp->msg))
        nd = -1;
    char thin[120] = "";
    if (nd > 0)
        snprintf(thin, sizeof thin, "; %d older backup%s deleted (keep %d)", nd, nd == 1 ? "" : "s", q->tn);
    else if (nd < 0)
        snprintf(thin, sizeof thin, "; deleting older ones failed: %s", hp->msg);
    setst(nd < 0, "backup %s: %ld of %ld objects new, %ld nibbles read, %.1f s%s%s", q->label, nnew, nobj, nread,
          (double)(SDL_GetTicks() - t0) / 1000, cut ? " (a port list was incomplete)" : "", thin);
    goto out_quiet;
out:
    hp->progress = progress;
    if (r)
        fail("backup", r);
out_quiet:
    free(buf);
    free(o);
    free(addr);
    for (int i = 0; i < nsig; i++)
        free(sig[i].s);
    free(sig);
    for (int i = 0; i < nprev; i++)
        bs_free(&prev[i]);
    free(prev);
    bs_free(&m);
    bs_list_free(&bl);
    hpdir_free(&t);    if (sw) {
        do_ibackup(&sw_q);              /* (sub 0: no second switch) */
        char st[sizeof W.status];
        SDL_LockMutex(W.mu);
        snprintf(st, sizeof st, "%s", W.status);
        int e = W.status_err;
        SDL_UnlockMutex(W.mu);
        setst(e, "%s (this HP looks like %s, not %s)", st, sw_q.label, q->label);
    }
}

/* ---- restore: a backup .zip back onto the HP (restore.h; the UI decided every item) ---- */
typedef struct { uint8_t *p; long n, cap; int bad; } db_t;    /* a growing RPL program */
static void db_put(db_t *b, const uint8_t *d, long n)
{
    if (b->n + n > b->cap) {
        long c = b->cap ? b->cap : 4096;
        while (c < b->n + n)
            c *= 2;
        uint8_t *x = realloc(b->p, (size_t)c);
        if (!x) {
            b->bad = 1;
            return;
        }
        b->p = x;
        b->cap = c;
    }
    memcpy(b->p + b->n, d, (size_t)n);
    b->n += n;
}
static void db_a(db_t *b, unsigned long a)
{
    uint8_t t[12];
    db_put(b, t, nl_rom_nibs(&W.hp, (long)a, t));
}
static void db_tickid(db_t *b, const unsigned char *id, int l)    /* ' name */
{
    pb_t t;
    t.n = 0;
    pb_a(&t, 0x06E97);
    pb_id(&t, id, l);
    db_put(b, t.p, t.n);
}

/* the directory of variable i's parent as pb_go's ids (HOME's hidden directory: a null first) */
static int rs_path(const rsset_t *s, int dir, unsigned char id[][128], unsigned char *l)
{
    int v[WPATH_MAX + 1], n = 0;
    for (int k = dir; k >= 0; k = s->v[k].parent)
        if (n++ >= WPATH_MAX)
            return -1;
    for (int k = dir, j = n - 1; k >= 0; k = s->v[k].parent)
        v[j--] = k;
    for (int j = 0; j < n; j++) {
        l[j] = (unsigned char)s->v[v[j]].idlen;
        memcpy(id[j], s->v[v[j]].id, l[j]);
    }
    return n;
}

/* p (compressed) + E of a program that is never seen on the stack */
static int rs_exec(db_t *b)
{
    db_a(b, 0x0312B);
    if (b->bad)
        return NL_ENOMEM;
    nl_hold(&W.hp);
    int r = nl_upload(&W.hp, b->p, b->n, 1, NULL);
    if (!r)
        r = nl_eval(&W.hp, 300.0, NULL, 0, 0.3);
    b->n = 0;
    return r;
}

#define RS_BATCH_MAX 65536      /* nibbles of objects per program */
#define RS_BATCH_N 48           /* variables per program */

/* HOME, variable by variable (directories whole while they fit, else made with CRDIR and filled):
   one program per directory and batch: :: {path} xEVAL [' n PURGE/PGDIR] obj ' n xSTO ... ; */
static int rs_home(const rsset_t *s, const unsigned char *act, long *nstored, char *what, size_t wl)
{
    db_t b = { 0 };
    unsigned char *expand = calloc((size_t)s->nv + 1, 1);
    int bdir = -2, bcnt = 0, r = NL_OK, ran = 0;
    long bsize = 0, room = 0;
    const hpport_t *p0;
    SDL_LockMutex(W.mu);
    p0 = W.ports_valid ? hpport_find(&W.ports, 0) : NULL;
    room = p0 ? p0->freen : 0;
    SDL_UnlockMutex(W.mu);
    const char *tr = getenv("NIBLINK_TEST_ROOM");    /* test: less room (directories made with CRDIR) */
    if (tr && atol(tr) > 0 && atol(tr) < room)
        room = atol(tr);
    if (!expand)
        return NL_ENOMEM;
    for (int i = 0; i <= s->nv && !r; i++) {
        const rsvar_t *v = i < s->nv ? &s->v[i] : NULL;
        int a = v ? act[i] & 15 : RA_SKIP, hpdir = v ? act[i] & RA_HPDIR : 0;
        if (v && a == RA_WITH && v->parent >= 0 && expand[v->parent])
            a = RA_NEW;
        if (v && ((a != RA_NEW && a != RA_OVER) || rs_ishid(s, i, "Alarms")))
            continue;                   /* (alarms: rs_alarms) */
        long budget = (room - 4096) / 2;
        if (budget > RS_BATCH_MAX)
            budget = RS_BATCH_MAX;
        int big = v && v->isdir && (2 * v->size + 4096 > room || (act[i] & RA_PART));   /* or partly ticked */
        if (bcnt && (!v || v->parent != bdir || bsize + (big ? 0 : v->size) > budget || bcnt >= RS_BATCH_N)) {
            setst(0, "restore: %ld variables, up to %s ...", *nstored, what);
            if ((r = rs_exec(&b))) {
                *nstored -= bcnt;       /* that program stored none (or not all) */
                break;
            }
            ran = 1;
            bcnt = 0;
            bsize = 0;
        }
        if (!v)
            break;
        if (!bcnt) {                    /* a new program: into the directory first */
            unsigned char id[WPATH_MAX][128], l[WPATH_MAX];
            int n = rs_path(s, v->parent, id, l);
            pb_t g;
            if (n < 0) {
                snprintf(W.hp.msg, sizeof W.hp.msg, "%s: too deep", v->name);
                r = NL_ERR;
                break;
            }
            pb_init(&g);
            pb_go(&g, id, l, n);
            db_put(&b, g.p, g.n);
            bdir = v->parent;
        }
        if (a == RA_OVER && (hpdir || v->isdir)) {    /* not STO over: purge first */
            db_tickid(&b, v->id, v->idlen);
            db_a(&b, hpdir ? a_pgdir : a_purge);
        }
        if (big) {                      /* too big to send at once: made here, filled one by one */
            db_tickid(&b, v->id, v->idlen);
            db_a(&b, 0x184E1);          /* CREATEDIR */
            expand[i] = 1;
        } else {
            db_a(&b, 0x06E97);          /* ' : pushed, not run (programs, code, names) */
            db_put(&b, s->home + v->off, v->size);
            db_tickid(&b, v->id, v->idlen);
            db_a(&b, a_sto);
            bsize += v->size;
            room -= v->size + 2 * v->idlen + 10;
        }
        snprintf(what, wl, "%s", v->name);
        bcnt++;
        (*nstored)++;
    }
    free(b.p);
    free(expand);
    if (ran || r) {                     /* back to the directory in view */
        unsigned char cid[WPATH_MAX][128], cl[WPATH_MAX];
        pb_t g;
        int e = W.hp.hperr, r2;
        char m[NL_MSGLEN];
        memcpy(m, W.hp.msg, sizeof m);
        pb_init(&g);
        pb_go(&g, cid, cl, cur_ids(cid, cl));
        r2 = pb_run(&g);
        W.hp.hperr = e;
        memcpy(W.hp.msg, m, sizeof m);
        if (!r && r2)
            r = r2;
    }
    return r;
}

/* the backup's Alarms (variable i) merged into the HP's (rs_alarm_merge), each inserted as
   STOALARM does: :: [NULL{} StoAlarms] { alarm } ALARMS@ TOTEMPSWAP InsertAlarm StoAlarms DROP ...
   CLKMODCMPT ; (StoAlarms sets the RAM pointer ALARMS, a STO of the variable would not).
   isnew: the HP has no Alarms variable (its pointer not trusted: an empty list first) */
static int rs_alarms(const rsset_t *s, int i, int isnew, int *nadd, int *npast)
{
    const unsigned long get[2] = { RA(0x0E235), RA(0x1982D) };   /* ALARMS@ xTICKS */
    uint8_t *tk = NULL, *hl = NULL, *add = NULL;
    long ntk = 0, nhl = 0, nadd_n = 0;
    int r = nl_run_get(&W.hp, isnew ? get + 1 : get, isnew ? 1 : 2, &tk, &ntk), r2;
    if (r && ntk < 0)
        return r;
    if (!r && !isnew)
        r = nl_get(&W.hp, 2, &hl, &nhl);
    r2 = nl_drop_later(&W.hp, isnew ? 1 : 2);
    if (!r)
        r = r2;
    if (!r && (ntk < 11 || nl_nibs_num(tk) != 0x02A4E)) {
        snprintf(W.hp.msg, sizeof W.hp.msg, "TICKS: not a binary integer");
        r = NL_ERR;
    }
    if (!r) {
        long nd = ntk - 10 > 16 ? 16 : ntk - 10;
        unsigned long long now = 0;
        for (long k = nd; k--; )
            now = now << 4 | tk[10 + k];
        r = rs_alarm_merge(s->home + s->v[i].off, s->v[i].size, hl, nhl, now, &add, &nadd_n, nadd, npast,
                           W.hp.msg);
    }
    if (!r && add) {
        db_t b = { 0 };
        db_a(&b, 0x02D9D);
        if (isnew) {
            db_a(&b, 0x055E9);          /* NULL{} */
            db_a(&b, 0x0DECF);          /* StoAlarms */
        }
        for (long o = 0; o < nadd_n; ) {
            long k;
            if ((r = nl_obsize(add, nadd_n, o, &k, W.hp.msg)))
                break;
            db_put(&b, add + o, k);
            db_a(&b, 0x0E235);          /* ALARMS@ */
            db_a(&b, 0x62C69);          /* TOTEMPSWAP */
            db_a(&b, 0x0DEAC);          /* InsertAlarm */
            db_a(&b, 0x0DECF);          /* StoAlarms */
            db_a(&b, a_drop);
            o += k;
        }
        db_a(&b, 0x0172B);              /* CLKMODCMPT: the next alarm's timer */
        if (!r)
            r = rs_exec(&b);
        free(b.p);
    }
    free(tk);
    free(hl);
    free(add);
    return r;
}

/* one port object back into its port: Overwrite purges the one on the HP first */
static int rs_port(const rsport_t *x, int over)
{
    nl_t *hp = &W.hp;
    int k = x->port, r;
    unsigned long pro = nl_nibs_num(x->obj);
    if (over) {
        /* room first: the one purged frees its own size (not listed: none, to be safe), else both are gone */
        SDL_LockMutex(W.mu);
        const hpport_t *p0 = W.ports_valid ? hpport_find(&W.ports, k) : NULL;
        long freed = 0;
        for (int i = p0 ? p0->first : 0; p0 && i < p0->first + p0->n; i++) {
            const hpent_t *o = &W.ports.o[i];
            if (x->libnum >= 0 ? o->libnum == x->libnum
                               : o->libnum < 0 && o->idlen == x->idlen && !memcmp(o->id, x->id, (size_t)x->idlen))
                freed = o->size;
        }
        const char *why0 = !p0 || !p0->ram ? "not a RAM port here" : p0->freen + freed < x->n + 5 ? "no room" : NULL;
        SDL_UnlockMutex(W.mu);
        if (why0) {
            snprintf(hp->msg, sizeof hp->msg, "port %d: %s (the one there is kept)", k, why0);
            return NL_ERR;
        }
        r = x->libnum >= 0 ? nl_purge(hp, x->libnum) : run_tagged(k, -1, x->id, x->idlen, a_purge);
        if (r || (r = do_ports()))
            return r;
    }
    SDL_LockMutex(W.mu);
    const hpport_t *p = W.ports_valid ? hpport_find(&W.ports, k) : NULL;
    const char *why = !p || !p->ram ? "not a RAM port here" : p->freen < x->n + 5 ? "no room" : NULL;
    SDL_UnlockMutex(W.mu);
    if (why) {
        snprintf(hp->msg, sizeof hp->msg, "port %d: %s", k, why);
        return NL_ERR;
    }
    if (pro == 0x02B62 && k == 0)
        r = bak_store(x->obj, x->n, 0);
    else if (k == 0)
        r = nl_install(hp, x->obj, x->n, 0, 1);
    else if (pro == 0x02B40)
        r = nl_install_p(hp, x->obj, x->n, k, 1);
    else
        r = nl_upload_port(hp, x->obj, x->n, 1, k, NULL);
    if (!r)
        r = do_ports();
    return r;
}

static void do_restore(const wreq_t *q, long d0)
{
    nl_t *hp = &W.hp;
    rsset_t s;
    long nv = 0, np = 0;
    int r, nalm = -1, npast = 0;
    char what[300] = "", alm[120] = "";
    Uint64 t0 = SDL_GetTicks();
    opname("restore");
    if ((r = rs_load(q->path, &s, hp->msg))) {
        fail(base(q->path), r);
        return;
    }
    if (q->ndata != s.nv + s.np) {
        rs_free(&s);
        setst(1, "restore: %s changed on the PC: open Restore again", base(q->path));
        return;
    }
    const unsigned char *act = q->data;
    if ((r = do_ports()))
        goto out;
    if (q->move == 1 && s.home) {
        snprintf(what, sizeof what, "HOME");
        if ((r = rs_home(&s, act, &nv, what, sizeof what)))
            goto out;
        for (int i = 0; i < s.nv; i++)
            if (rs_ishid(&s, i, "Alarms") && ((act[i] & 15) == RA_NEW || (act[i] & 15) == RA_OVER)) {
                snprintf(what, sizeof what, "the alarms");
                setst(0, "restore: the alarms ...");
                if ((r = rs_alarms(&s, i, (act[i] & 15) == RA_NEW, &nalm, &npast)))
                    goto out;
            }
    }
    if (q->rsflags && s.flags) {        /* :: ' { #sys #user } DOSTOALLF ; (xSTOF's list branch) */
        db_t b = { 0 };
        snprintf(what, sizeof what, "the flags");
        setst(0, "restore: the flags ...");
        db_a(&b, 0x02D9D);
        db_a(&b, 0x06E97);
        db_put(&b, s.flags, s.nflags);
        db_a(&b, 0x1C6A2);              /* DOSTOALLF */
        r = rs_exec(&b);
        free(b.p);
        if (r)
            goto out;
    }
    for (int j = 0; j < s.np; j++) {
        const rsport_t *x = &s.p[j];
        int a = act[s.nv + j] & 15;
        if ((a != RA_NEW && a != RA_OVER) || x->libnum == 0x6BB)
            continue;
        snprintf(what, sizeof what, "%s", x->file);
        setst(0, "restore: %s ...", x->file);
        if ((r = rs_port(x, a == RA_OVER)))
            goto out;
        np++;
    }
    if (q->move == 2 && s.home) {       /* ROM RESTORE: HOME replaced, warm start: NLSRV ends */
        snprintf(what, sizeof what, "HOME (RESTORE)");
        setst(0, "restore: HOME with RESTORE ...");
        uint8_t prg[16];                /* (nl_num_nibs writes 6) */
        nl_num_nibs(0x02D9D, prg);
        nl_num_nibs(RA(0x21B2F), prg + 5);  /* XEQIORESTORE (xRESTORE's backup branch) */
        nl_num_nibs(0x0312B, prg + 10);
        nl_hold(hp);
        if (!(r = nl_upload(hp, s.home, s.homen, 1, NULL))) {
            nl_hold(hp);
            if (!(r = nl_put(hp, prg, 15)))
                r = nl_eval(hp, 10.0, NULL, 0, 0.3);
        }
        if (r == NL_EHP)                /* refused (memory?): HOME as it was */
            goto out;
        if (r == NL_OK) {
            snprintf(hp->msg, sizeof hp->msg, "RESTORE returned without a warm start");
            r = NL_ERR;
            goto out;
        }
        nl_close(hp);                   /* no reply: the warm start ended NLSRV */
        SDL_LockMutex(W.mu);
        W.connected = 0;
        SDL_UnlockMutex(W.mu);
        rs_free(&s);
        setst(0, "restored %ld port objects, then HOME by RESTORE (warm start, %.1f s): start NLSRV "
              "and connect again", np, (double)(SDL_GetTicks() - t0) / 1000);
        return;
    }
out:
    if (r) {
        char m[400];
        snprintf(m, sizeof m, "restore stopped at %s (%ld variables, %ld port objects done before)", what, nv, np);
        hpfail(m, r);
        if (r == NL_EHP)
            unjunk(d0);
    } else {
        if (nalm >= 0)
            snprintf(alm, sizeof alm, ", %d alarm%s added%s", nalm, nalm == 1 ? "" : "s",
                     npast ? " (one-time ones past due left out)" : "");
        setst(0, "restored from %s: %ld variables, %ld port objects%s, %.1f s", base(q->path), nv, np, alm,
              (double)(SDL_GetTicks() - t0) / 1000);
    }
    rs_free(&s);
    SDL_LockMutex(W.mu);
    W.tree_valid = 0;
    SDL_UnlockMutex(W.mu);
    if (W.connected)
        do_refresh(1, 1, 1, q->flags, NULL, 0, NULL);
}

/* ---- debugger (OP_DBG): the HP stays in the engine until Go/Abort ---- */
static int dbg_env0;             /* the next view read takes W.dbg.env0 (a session just started) */
static unsigned long dbg_num(const uint8_t *t, int o)  /* 5 nibbles, low first */
{
    unsigned long v = 0;
    for (int k = 0; k < 5; k++)
        v |= (unsigned long)(t[o + k] & 15) << 4 * k;
    return v;
}
static int dbg_rd5(nl_dbg_t *d, unsigned long a, unsigned long *v)
{
    uint8_t t[5];
    int r = nl_dbg_read(d, (long)a, 5, t);
    *v = r ? 0 : dbg_num(t, 0);
    return r;
}
/* the view after a change: code from PC, the GUI's views (W.dbg.vq) */
static long dbg_vgen = -1;              /* d->memgen of the memory in the view (-1: none) */

static int dbg_view_(void);

/* a new session: D0 and D1 (hex, 5 lines): what ML reads and writes; RPL mode shows D1 as the
   stack only (the code pane has the stream). More views with [+]. */
static void dbg_defviews(void)
{
    static const wview_t def[2] = { { WV_D0, 0, 0, 5, 0 }, { WV_D1, 0, 0, 5, 0 } };
    SDL_LockMutex(W.mu);
    memcpy(W.dbg.vq, def, sizeof def);
    W.dbg.nvq = 2;
    SDL_UnlockMutex(W.mu);
}

static int note_copy(nl_dbg_t *d, unsigned long *rc, unsigned long *a);

static int dbg_view(void)     /* (tests: what the view cost) */
{
    long q0 = W.hp.st_req, o0 = W.hp.st_out, i0 = W.hp.st_in;
    Uint64 t0 = SDL_GetTicksNS();
    unsigned long crc, ca;
    if (W.dbs.live)                     /* a covered command's copy entered (Into, or ML at a ROMPTR) */
        note_copy(&W.dbs, &crc, &ca);
    nl_tlog("view");
    int r = dbg_view_();
    nl_tlog("view done");
    if (getenv("NL_DBGLOG"))
        fprintf(stderr, "dbgstat: view req=%ld out=%ld in=%ld ms=%.1f\n", W.hp.st_req - q0, W.hp.st_out - o0,
                W.hp.st_in - i0, (double)(SDL_GetTicksNS() - t0) / 1e6);
    return r;
}

/* the state without the views (a step whose views nobody looks at): registers, the code at I / PC
   (the step's read after it: cached; nocode: not even that), what ends a run of steps */
static int dbg_view_lite(int nocode)
{
    nl_dbg_t *d = &W.dbs;
    uint8_t code[WDBG_CODE];
    unsigned long ca = d->rpl ? d->r.d0 : d->r.pc;
    int r = d->live && !nocode ? nl_dbg_read(d, (long)ca, WDBG_CODE, code) : NL_OK;
    SDL_LockMutex(W.mu);
    W.dbg.live = d->live;
    W.dbg.r = d->r;
    W.dbg.steps = d->steps;
    W.dbg.cyc = d->cyc, W.dbg.cyclast = d->cyc_last, W.dbg.cycpart = d->cyc_part;
    W.dbg.rmode = d->rpl, W.dbg.rfin = d->fin, W.dbg.rbad = d->bad, W.dbg.rerr = d->errn, W.dbg.rnoin = d->noin;
    if (!r && d->live && !nocode) {
        W.dbg.codeaddr = ca;
        memcpy(W.dbg.code, code, sizeof code);
    }
    W.dbg.seq++;
    SDL_UnlockMutex(W.mu);
    return r;
}

static unsigned long vnum5(const uint8_t *m)
{
    return dbg_num(m, 0);
}

/* the nibbles at a (need of them): from a result already read (res[0..ncur) of this pass, the
   last view's W.dbg.vw when the memory did not change since: same), else from the HP */
static int vget(nl_dbg_t *d, int same, unsigned long a, long need, uint8_t *out, const wvres_t *res, int ncur)
{
    for (int pass = 0; pass < 2 && (!pass || same); pass++) {
        const wvres_t *s = pass ? W.dbg.vw : res;
        for (int j = 0, n = pass ? W.dbg.nvw : ncur; j < n; j++) {
            unsigned long o = (a - s[j].ra) & 0xFFFFF;
            if ((long)o + need <= s[j].n) {
                memcpy(out, s[j].m + o, (size_t)need);
                return NL_OK;
            }
        }
    }
    return nl_dbg_read(d, (long)a, need, out);
}

/* a stack level's object (the 32 nibbles at p) for res[i] level l: already read at any level of
   any view (a push or drop shifts them), else from the HP */
static int vget_so(nl_dbg_t *d, int same, unsigned long p, uint8_t *out, const wvres_t *res, int ncur)
{
    for (int pass = 0; pass < 2 && (!pass || (W.dbg.ok && (p < NL_RAM0(&W.hp) || same))); pass++) {
        const wvres_t *s = pass ? W.dbg.vw : res;
        for (int j = 0, n = pass ? W.dbg.nvw : ncur; j < n; j++)
            for (int l = 0; s[j].hasso && l < s[j].q.lines && 5 * l + 5 <= s[j].n; l++)
                if (vnum5(s[j].m + 5 * l) == p) {
                    memcpy(out, s[j].so[l], WDBG_SO);
                    return NL_OK;
                }
    }
    return nl_dbg_read(d, (long)p, WDBG_SO, out);
}

static int dbg_view_(void)
{
    nl_dbg_t *d = &W.dbs;
    uint8_t code[WDBG_CODE], rmn[2][8];
    static wvres_t res[WDBG_NV];
    wview_t vq[WDBG_NV];
    int nq;
    SDL_LockMutex(W.mu);
    nq = W.dbg.nvq < WDBG_NV ? W.dbg.nvq : WDBG_NV;
    memcpy(vq, W.dbg.vq, sizeof vq);
    SDL_UnlockMutex(W.mu);
    int same = W.dbg.ok && d->memgen == dbg_vgen;  /* memory as in the view: only what moved */
    unsigned long ca = d->rpl ? d->r.d0 : d->r.pc, rs[8];
    int r = nl_dbg_read(d, (long)ca, WDBG_CODE, code);   /* (the step's read after: cached) */
    memset(rs, 0, sizeof rs);
    if (!r && d->rpl) {                 /* the RPL return stack: 8 levels below B */
        uint8_t t[40];
        if (!(r = nl_dbg_read(d, (long)((d->r.b & 0xFFFFF) - 40), 40, t)))
            for (int i = 0; i < 8; i++) {
                unsigned long v = 0;
                for (int k = 0; k < 5; k++)
                    v |= (unsigned long)(t[35 - 5 * i + k] & 15) << 4 * k;
                rs[i] = v;
            }
    }
    for (int i = 0; i < nq && !r; i++) {    /* each view: one read (or none: nibbles that were read) */
        wvres_t *x = &res[i];
        x->q = vq[i];
        if (x->q.lines < 1 || x->q.lines > WDBG_VL)
            x->q.lines = x->q.lines < 1 ? 1 : WDBG_VL;
        unsigned long a = x->q.kind == WV_D0 ? d->r.d0 : x->q.kind == WV_D1 ? d->r.d1 :
                          x->q.kind == WV_PC ? d->r.pc : x->q.a;
        if (x->q.kind == WV_ADDR && x->q.ptr) {      /* @NAME: where the pointer in RAM points */
            int f = 0;
            for (int j = 0; same && j < W.dbg.nvw && !f; j++)   /* (unchanged memory: as read then) */
                if (W.dbg.vw[j].q.kind == WV_ADDR && W.dbg.vw[j].q.ptr && W.dbg.vw[j].q.a == x->q.a)
                    a = W.dbg.vw[j].ra, f = 1;
            if (!f)
                r = dbg_rd5(d, x->q.a, &a);
        }
        x->ra = a & 0xFFFFF;
        x->hasso = x->q.kind == WV_D1 && x->q.rpl;
        x->n = x->hasso ? 5 * x->q.lines : 8 * x->q.lines;
        if (!r)
            r = vget(d, same, x->ra, x->n, x->m, res, i);
        for (int l = 0; !r && x->hasso && l < x->q.lines; l++) {
            unsigned long p = vnum5(x->m + 5 * l);
            memset(x->so[l], 0, WDBG_SO);
            if (p >= 0x200)             /* (garbage below the stack: never the IO registers) */
                r = vget_so(d, same, p, x->so[l], res, i);
        }
    }
    if (!r)                             /* the registers' D0 and D1 lines: from a view that holds them */
        for (int k = 0; k < 2 && !r; k++)
            r = vget(d, same, k ? d->r.d1 : d->r.d0, 8, rmn[k], res, nq);
    if (!r && dbg_env0) {               /* TEMPENV at the session's start: frames from it on are not
                                           the debuggee's (LAMS hides them) */
        unsigned long e0 = 0;
        uint8_t t5[5];
        if (d->rpl && !(r = nl_dbg_read_nc(d, nl_ram(d->hp, 0x80702), 5, t5)))   /* (uncached) */
            e0 = dbg_num(t5, 0);
        dbg_env0 = 0;
        SDL_LockMutex(W.mu);
        W.dbg.env0 = e0;
        SDL_UnlockMutex(W.mu);
    }
    int env, nlam = 0, nloop = 0;      /* LAMS / LOOPS: only while shown */
    SDL_LockMutex(W.mu);
    env = W.dbg.env;
    SDL_UnlockMutex(W.mu);
    static struct { int frame; unsigned long prot, name, ob, fa; uint8_t nm[24], val[WDBG_SO]; } lam[WDBG_ENVN];
    static unsigned long loop[WDBG_ENVN][3];
    if (!r && d->rpl && env == 1) {    /* TEMPENV (80702): frames REL(5) next, protection, pairs */
        unsigned long e = 0, f;
        uint8_t t[10 + 10 * WDBG_ENVN];
        r = dbg_rd5(d, nl_ram(d->hp, 0x80702), &e);
        for (int fr = 1; !r && e && nlam < WDBG_ENVN && fr < 9; fr++) {
            if ((r = nl_dbg_read(d, (long)e, 10, t)))
                break;
            unsigned long off = dbg_num(t, 0), prot = dbg_num(t, 5);
            if (!off)
                break;
            long np = off > 10 ? (long)(off - 10) / 10 : 0;
            if (np > WDBG_ENVN - nlam)
                np = WDBG_ENVN - nlam;
            if (np && (r = nl_dbg_read(d, (long)e + 10, 10 * np, t)))
                break;
            for (long i = 0; i < np && !r; i++) {     /* the first pair is 1GETLAM (BIND's last name) */
                unsigned long nm = dbg_num(t, 10 * (int)i), ob = dbg_num(t, 10 * (int)i + 5);
                if (!nm)
                    continue;
                lam[nlam].frame = fr, lam[nlam].prot = prot, lam[nlam].name = nm, lam[nlam].ob = ob, lam[nlam].fa = e;
                if (!(r = nl_dbg_read(d, (long)nm, 24, lam[nlam].nm)))
                    r = nl_dbg_read(d, (long)ob, WDBG_SO, lam[nlam].val);
                nlam++;
            }
            f = (e + off) & 0xFFFFF;
            e = f;
        }
    }
    if (!r && d->rpl && env == 2) {    /* LOOPENV (80707): count, then protection index stop each */
        unsigned long e = 0;
        uint8_t t[5 + 15 * WDBG_ENVN];
        if (!(r = dbg_rd5(d, nl_ram(d->hp, 0x80707), &e)) && e && !(r = nl_dbg_read(d, (long)e, 5, t))) {
            long n = (long)dbg_num(t, 0);
            if (n > WDBG_ENVN)
                n = WDBG_ENVN;
            if (n > 0 && !(r = nl_dbg_read(d, (long)e + 5, 15 * n, t)))
                for (long i = 0; i < n; i++, nloop++)
                    for (int k = 0; k < 3; k++)
                        loop[i][k] = dbg_num(t, 15 * (int)i + 5 * k);
        }
    }
    int nk = 0;                         /* RPL: what the next object is */
    unsigned long nkob;
    if (!r && d->rpl)
        r = nl_dbg_rpl_kind(d, &nk, &nkob);
    int bank = r ? 0 : nl_dbg_bank(d);  /* (HP49G; a read, cached when the view had it) */
    dbg_vgen = r ? -1 : d->memgen;
    SDL_LockMutex(W.mu);
    W.dbg.live = d->live;
    W.dbg.r = d->r;
    W.dbg.base = d->base;
    W.dbg.catchp = d->catchp;
    W.dbg.steps = d->steps;
    W.dbg.cyc = d->cyc, W.dbg.cyclast = d->cyc_last, W.dbg.cycpart = d->cyc_part;
    W.dbg.ok = !r;
    W.dbg.rmode = d->rpl, W.dbg.rfin = d->fin, W.dbg.rbad = d->bad, W.dbg.rerr = d->errn, W.dbg.rnoin = d->noin;
    W.dbg.nk = nk;
    W.dbg.bank = bank;
    if (W.syms)                         /* (names of #40000-#7FFFF by it) */
        W.syms->bank = bank;
    W.dbg.rown = nl_dbg_rown(d), W.dbg.jtaken = d->jtaken, W.dbg.jlast = d->jlast;
    if (!r) {
        memcpy(W.dbg.rs, rs, sizeof rs);
        W.dbg.nlam = nlam, W.dbg.nloop = nloop;
        for (int i = 0; i < nlam; i++) {
            W.dbg.lam[i].frame = lam[i].frame, W.dbg.lam[i].prot = lam[i].prot;
            W.dbg.lam[i].name = lam[i].name, W.dbg.lam[i].ob = lam[i].ob, W.dbg.lam[i].fa = lam[i].fa;
            memcpy(W.dbg.lam[i].nm, lam[i].nm, 24);
            memcpy(W.dbg.lam[i].val, lam[i].val, WDBG_SO);
        }
        memcpy(W.dbg.loop, loop, sizeof loop);
        W.dbg.codeaddr = ca;
        memcpy(W.dbg.code, code, sizeof code);
        W.dbg.nvw = nq;
        memcpy(W.dbg.vw, res, (size_t)nq * sizeof res[0]);
        memcpy(W.dbg.rm, rmn, sizeof rmn);
    }
    W.dbg.seq++;
    SDL_UnlockMutex(W.mu);
    if (getenv("NL_DBGLOG"))            /* tests: the state after each debugger request */
        fprintf(stderr, "dbg: PC=%05lX A=%016llX C=%016llX D0=%05lX D1=%05lX P=%d CY=%d DEC=%d "
                "ST=%04X HS=%X RSTK1=%05lX RSTK3=%05lX steps=%ld live=%d B=%05lX rpl=%d fin=%d err=%lX bad=%d nk=%d "
                "cyc=%lld cyclast=%lld cycpart=%d RS=%05lX%05lX%05lX%05lX%05lX%05lX%05lX%05lX\n",
                d->r.pc, (unsigned long long)d->r.a,
                (unsigned long long)d->r.c, d->r.d0, d->r.d1, d->r.p, d->r.cy, d->r.dec, d->r.st & 0xFFFF,
                d->r.hst & 15, d->r.rstk[0], d->r.rstk[2], d->steps, d->live, (unsigned long)(d->r.b & 0xFFFFF), d->rpl, d->fin,
                d->errn, d->bad, nk, d->cyc, d->cyc_last, d->cyc_part, d->r.rstk[0], d->r.rstk[1], d->r.rstk[2],
                d->r.rstk[3], d->r.rstk[4], d->r.rstk[5], d->r.rstk[6], d->r.rstk[7]);
    if (getenv("NL_DBGLOG") && W.dbg.ok && W.dbg.rmode)     /* tests: the RPL return stack's level 1 */
        fprintf(stderr, "dbgrs: %05lX\n", W.dbg.rs[0]);
    if (getenv("NL_DBGLOG") && W.dbg.ok && W.dbg.rmode)     /* tests: what LAMS / LOOPS read */
        fprintf(stderr, "dbgenv: env=%d nlam=%d lam1=%05lX prot1=%lX nloop=%d index1=%lu stop1=%lu\n", W.dbg.env,
                W.dbg.nlam, W.dbg.nlam ? W.dbg.lam[0].ob : 0, W.dbg.nlam ? W.dbg.lam[0].prot : 0, W.dbg.nloop,
                W.dbg.nloop ? W.dbg.loop[0][1] : 0, W.dbg.nloop ? W.dbg.loop[0][2] : 0);
    if (getenv("NL_DBGLOG") && W.dbg.ok) {      /* tests: the first memory view (an address or PC) */
        SDL_LockMutex(W.mu);
        for (int j = 0; j < W.dbg.nvw; j++)      /* (and each view: dbgview: index kind ptr rpl lines address nibbles) */
            fprintf(stderr, "dbgview: %d %d %d %d %d %05lX %ld\n", j, W.dbg.vw[j].q.kind, W.dbg.vw[j].q.ptr,
                    W.dbg.vw[j].q.rpl, W.dbg.vw[j].q.lines, W.dbg.vw[j].ra, W.dbg.vw[j].n);
        for (int j = 0; j < W.dbg.nvw; j++)
            if (W.dbg.vw[j].q.kind == WV_ADDR || W.dbg.vw[j].q.kind == WV_PC) {
                char m[33];
                long n = W.dbg.vw[j].n < 32 ? W.dbg.vw[j].n : 32;
                for (long i = 0; i < n; i++)
                    m[i] = "0123456789ABCDEF"[W.dbg.vw[j].m[i] & 15];
                m[n] = 0;
                fprintf(stderr, "dbgmem: %05lX %s\n", W.dbg.vw[j].ra, m);
                break;
            }
        SDL_UnlockMutex(W.mu);
    }
    return r;
}

static int dbg_fromvar;          /* the session debugs a recalled variable: Abort drops it */
#define DBG_ENG 2400            /* nldbg.a: code below the block dbB (the whole object is less) */
#define DBG_DATN 560            /* nldbg.a dbDATN: block, trampoline, buffer, cells, probe */

static void dbg_ended(void)
{
    if (W.dbs.von)                      /* ended without Go/Abort (an error): the vector back */
        nl_dbg_hook_out(&W.dbs, 1);
    SDL_LockMutex(W.mu);
    W.dbg.nhk = 0;
    W.dbg.live = 0;
    W.dbg.seq++;
    SDL_UnlockMutex(W.mu);
}

/* ROMPTAB (GX 809A6: N(3) at 809A3, then N slots lib(3) address(5) access(5) 3 more; SX 707DC:
   slots lib(3) address(5)): the library's number field (*la) and access (0: ports 0/1, ROM lower
   half, the SX; else a covered port or bank) */
static int romp_lib(nl_dbg_t *d, unsigned lib, unsigned long *la, unsigned long *acc)
{
    uint8_t b[16];
    long rt = nl_ram(d->hp, 0x809A3), sl = NL_MODEL(d->hp)->romslot;
    int r = nl_dbg_read(d, rt, 3, b);
    long n = r ? 0 : (long)nnum(b, 3);
    *la = 0;
    for (long i = 0; !r && i < n && i < 256; i++)
        if (!(r = nl_dbg_read(d, rt + 3 + sl * i, sl, b)) && nnum(b, 3) == lib) {
            *la = nnum(b + 3, 5), *acc = sl == 16 ? nnum(b + 8, 5) : 0;
            break;
        }
    return r;
}

/* ROMPTR lib cmd's object address by the link table (REL(5) entries from their own position, in an
   hxs at number+13+REL), whatever port or bank it is in (the address as the ROMPTAB gives it);
   *a = 0 and why: not attached, no link table there, no such command */
static int romp_addr(nl_dbg_t *d, unsigned lib, unsigned cmd, unsigned long *a, const char **why)
{
    unsigned long la, acc = 0;
    uint8_t b[10];
    int r = romp_lib(d, lib, &la, &acc);
    *a = 0;
    if (r)
        return r;
    if (!la)
        return *why = "library not attached", NL_OK;
    if ((r = nl_dbg_read(d, (long)la + 13, 5, b)))
        return r;
    unsigned long lat = (la + 13 + nnum(b, 5)) & 0xFFFFF;
    if (lat == ((la + 13) & 0xFFFFF) || (r = nl_dbg_read(d, (long)lat, 10, b)))
        return r ? r : (*why = "the library has no link table", NL_OK);
    if (nnum(b, 5) != 0x02A4E)
        return *why = "its link table is not readable where the ROMPTAB says (a covered port?)", NL_OK;
    if (cmd >= (nnum(b + 5, 5) - 5) / 5)
        return *why = "no such command", NL_OK;
    unsigned long e = lat + 10 + 5 * cmd;
    if ((r = nl_dbg_read(d, (long)e, 5, b)))
        return r;
    *a = (e + nnum(b, 5)) & 0xFFFFF;
    return NL_OK;
}

/* a library command by name (UTF-8): the hash tables of the attached libraries (makerom's layout,
   as do_libcmds; one not readable where the ROMPTAB says is skipped); *v = WDBG_ROMP | lib << 12 | cmd, 0 = none */
static int romp_find(nl_dbg_t *d, const char *name, unsigned long *v)
{
    uint8_t b[16], *hs = NULL;
    long rt = nl_ram(d->hp, 0x809A3), sl = NL_MODEL(d->hp)->romslot;
    int r = nl_dbg_read(d, rt, 3, b);
    long n = r ? 0 : (long)nnum(b, 3);
    *v = 0;
    for (long i = 0; !r && !*v && i < n && i < 256; i++) {
        if ((r = nl_dbg_read(d, rt + 3 + sl * i, sl, b)))
            break;
        unsigned lib = (unsigned)nnum(b, 3);
        unsigned long la = nnum(b + 3, 5), hl;
        if ((r = nl_dbg_read(d, (long)la + 3, 5, b)))
            continue;                   /* (a covered one: its hxs check below fails) */
        unsigned long hat = (la + 3 + nnum(b, 5)) & 0xFFFFF;
        if (hat == ((la + 3) & 0xFFFFF) || (r = nl_dbg_read(d, (long)hat, 10, b)))
            continue;
        hl = nnum(b + 5, 5);
        if (nnum(b, 5) != 0x02A4E || hl < 95 || hl > 0x10000 || !(hs = malloc(hl + 5)))
            continue;
        if (!(r = nl_dbg_read(d, (long)hat, (long)hl + 5, hs))) {
            long end = 90 + (long)nnum(hs + 90, 5);
            if (end > (long)hl + 5)
                end = (long)hl + 5;
            for (long k = 95; k + 5 <= end;) {
                long m = (long)nnum(hs + k, 2);
                if (m < 1 || m > 16 || k + 2 + 2 * m + 3 > end)
                    break;
                unsigned char nm[16];
                for (long j = 0; j < m; j++)
                    nm[j] = (unsigned char)nnum(hs + k + 2 + 2 * j, 2);
                char *u = hp_to_utf8(nm, m);
                if (u && !strcmp(u, name))
                    *v = WDBG_ROMP | (unsigned long)lib << 12 | nnum(hs + k + 2 + 2 * m, 3);
                free(u);
                if (*v)
                    break;
                k += 2 + 2 * m + 3;
            }
        }
        free(hs);
        hs = NULL;
    }
    return r;
}

/* RPL: the object at I is ROMPTR lib cmd (in the stream or pointed to); v = the 5 nibbles at I */
static int romp_at(nl_dbg_t *d, unsigned long v, unsigned long *rp)
{
    uint8_t t[11];
    int r = nl_dbg_read(d, (long)(v == 0x02E92 ? d->r.d0 : v), 11, t);
    *rp = !r && nnum(t, 5) == 0x02E92 ? WDBG_ROMP | nnum(t + 5, 3) << 12 | nnum(t + 8, 3) : 0;
    return r;
}

/* breakpoint i (ro j: i = nbp + j) was reached: counted; 1 = it stops the Run (no hits left to pass) */
static int bp_take(const wreq_t *q, long *hits, int i)
{
    int ro = i >= q->nbp, k = ro ? q->nsb + (i - q->nbp) : i;
    hits[i]++;
    if (q->skip && (ro ? i - q->nbp < q->nsr : i < q->nsb) && q->skip[k] > 0) {
        q->skip[k]--;
        return 0;
    }
    return 1;
}

/* RPL: a breakpoint at I (a stream position) or the object at I (an object, SDB's SBRK; a ROMPTR
   breakpoint: the ROMPTR there, in the stream or pointed to) */
static int rpl_hit(nl_dbg_t *d, const wreq_t *q, int nromp, long *hits, int *hit)
{
    uint8_t t[5];
    unsigned long v = 0, rp = 0;
    int r, at = 0;
    *hit = 0;
    for (int i = 0; i < q->nbp; i++)
        if (q->bp[i] == d->r.d0)
            at = 1, *hit |= bp_take(q, hits, i);
    if (at || !q->nbp)
        return NL_OK;
    if ((r = nl_dbg_read(d, (long)d->r.d0, 5, t)))
        return r;
    v = nnum(t, 5);
    for (int i = 0; i < q->nbp; i++)
        if (q->bp[i] == v)
            at = 1, *hit |= bp_take(q, hits, i);
    if (!at && nromp && (r = romp_at(d, v, &rp)))
        return r;
    for (int i = 0; rp && i < q->nbp; i++)
        if (q->bp[i] == rp)
            *hit |= bp_take(q, hits, i);
    return NL_OK;
}

/* the object at x, if it is in TEMPOB, as a copy of command rc (lib << 12 | cmd) in W.dbg.cp (its
   length from the slot's back link, walked from TEMPOB's top); 1 = noted */
static int cp_add(nl_dbg_t *d, unsigned long x, unsigned long rc)
{
    uint8_t t[10];
    unsigned long top, bot, p, n = 0;
    if (nl_dbg_read(d, nl_ram(d->hp, 0x806E9), 10, t))
        return 0;
    bot = nnum(t, 5), top = nnum(t + 5, 5);
    if (x < bot || x >= top)
        return 0;
    p = top;                            /* slot: object, back link (size + 6), mark; TEMPTOP points
                                           at the top slot's mark */
    for (int k = 0; k < 64 && p > x && !n; k++) {
        if (nl_dbg_read(d, (long)p - 5, 5, t))
            return 0;
        unsigned long l = nnum(t, 5);
        if (l < 6 || l > p + 1 - bot)
            return 0;
        if (p + 1 - l <= x)             /* the slot holding x (ROMPTR@'s copy lies 11 nibbles in):
                                           the object ends where the link starts */
            n = p - 5 > x ? p - 5 - x : 0;
        p = p - l;                      /* the slot below's mark */
    }
    if (!n)
        return 0;
    SDL_LockMutex(W.mu);
    int j = 0;
    while (j < W.dbg.ncp && W.dbg.cp[j].rc != rc && !(W.dbg.cp[j].a < x + n && x < W.dbg.cp[j].a + W.dbg.cp[j].n))
        j++;
    if (j == W.dbg.ncp && W.dbg.ncp < 8)
        W.dbg.ncp++;
    if (j == W.dbg.ncp)
        j--;
    memmove(&W.dbg.cp[1], &W.dbg.cp[0], (size_t)j * sizeof W.dbg.cp[0]);
    W.dbg.cp[0].a = x, W.dbg.cp[0].n = n, W.dbg.cp[0].rc = rc;
    SDL_UnlockMutex(W.mu);
    return 1;
}

/* Into entered a ROMPTR's program (nl_dbg: ent_romp, ent_ob): a TEMPOB copy (a covered port's
   command, ROMPTR@'s) noted; 1 = a new one, *rc its command, *a its address */
static long cp_seen;
static int note_copy(nl_dbg_t *d, unsigned long *rc, unsigned long *a)
{
    uint8_t t[6];
    if (d->entn == cp_seen)
        return 0;
    cp_seen = d->entn;
    if (nl_dbg_read(d, (long)d->ent_romp + 5, 6, t))
        return 0;
    *rc = nnum(t, 3) << 12 | nnum(t + 3, 3);
    *a = d->ent_ob;
    return cp_add(d, d->ent_ob, *rc);
}

/* an ML breakpoint on the 2nd or 3rd instruction of an inline LOOP at pc (D0=D0+5, PC=(A)):
   Run then steps it instead of taking it as =Loop (the 1st: the block already ends before it) */
static int loop_bp(unsigned long pc, const unsigned long *bp, int nbp)
{
    for (int i = 0; i < nbp; i++)
        if (bp[i] == ((pc + 3) & 0xFFFFF) || bp[i] == ((pc + 6) & 0xFFFFF))
            return 1;
    return 0;
}

/* a code object at ob holds one of the ML breakpoints (in its body) */
static int code_holds(nl_dbg_t *d, unsigned long ob, const unsigned long *bp, int nbp, int *hit)
{
    uint8_t t[10];
    *hit = 0;
    int r = nbp ? nl_dbg_read(d, (long)ob, 10, t) : NL_OK;
    if (r || !nbp)
        return r;
    unsigned long end = ob + 5 + nnum(t + 5, 5);
    for (int i = 0; i < nbp; i++)
        *hit |= bp[i] >= ob + 10 && bp[i] < end;
    return NL_OK;
}


/* Go or Abort ends the session; okmsg: the status after a Go (NULL: Go's or Abort's own) */
static void dbg_goabort(int sub, const char *okmsg)
{
    nl_dbg_t *d = &W.dbs;
    int r = d->live && d->von ? nl_dbg_hook_out(d, 0) : NL_OK;     /* the vector back first */
    if (!r)
        r = sub == DBG_GO ? nl_dbg_go(d) : nl_dbg_abort(d);
    if (r) {
        fail(sub == DBG_GO ? "go" : "abort", r);
        if (!d->live)
            dbg_ended();
        return;
    }
    dbg_ended();
    setst(0, "%s", sub == DBG_GO ? okmsg ? okmsg : "go: the program runs on the HP" : d->killed ?
          "aborted (stack as the program left it)" : "aborted (stack as at the start)");
    wake_ui();
    if (sub == DBG_ABORT && dbg_fromvar && !d->killed) {  /* ML mode (entry stack): the recalled
                                                       variable leaves it (RPL mode: the run took it) */
        pb_t b;
        pb_init(&b);
        pb_a(&b, a_drop);
        pb_run(&b);
    }
    W.hp.lateerr = 0;
    do_stack();                 /* (after Go: waits until the program is back) */
    if (sub == DBG_GO && W.hp.lateerr) {     /* it ended with an error (nldbgs trapped it) */
        W.hp.lateerr = 0;
        setst(1, "go: the program ended with %s", hperrtext());
        wake_ui();
    }
    nl_draw(&W.hp);             /* the HP's screen too: its stack as it is now */
}


/* the session's hooks to the UI */
static void hooks_pub(void)
{
    nl_dbg_t *d = &W.dbs;
    SDL_LockMutex(W.mu);
    W.dbg.nhk = d->live ? d->nhk : 0;
    for (int i = 0; i < W.dbg.nhk; i++)
        W.dbg.hk[i].a = d->hk[i].a, W.dbg.hk[i].ml = d->hk[i].ml, W.dbg.hk[i].comp = d->hk[i].comp,
        W.dbg.hk[i].hits = d->hk[i].hits;
    SDL_UnlockMutex(W.mu);
}

/* Go with hooks: the HP at full speed until a hook or the end (the hooks set by the PC in TEMPOB
   follow a GC: anchors) */
static void dbg_hgo(void)
{
    nl_dbg_t *d = &W.dbs;
    nl_t *hp = &W.hp;
    unsigned long anc[NL_DBG_HOOKN], anc0[NL_DBG_HOOKN];
    int ai[NL_DBG_HOOKN], na = 0, r, hit = -2;
    char fin[96];
    uint8_t tt[10];
    if (!(r = nl_dbg_read(d, nl_ram(hp, 0x806E9), 10, tt))) {
        unsigned long t0 = nnum(tt, 5), t1 = nnum(tt + 5, 5);
        for (int i = 0; i < d->nhk; i++)
            if ((!d->hk[i].comp || d->hk[i].own) && d->hk[i].a >= t0 && d->hk[i].a < t1)
                ai[na] = i, anc0[na] = anc[na] = d->hk[i].a, na++;
        if (na)
            r = nl_dbg_anc_in(d, anc, na);
    }
    if (!r) {
        setst(0, "go: at full speed until a hook (ON on the HP stops it)");
        wake_ui();
        hp->nocancel = 1;               /* (the HP runs free: Cancel can't stop it) */
        r = nl_dbg_hgo(d, &hit);
        hp->nocancel = 0;
    }
    if (d->live) {
        int moved, r2 = NL_OK;
        if (na && !(r2 = nl_dbg_anc_get(d, anc, &moved)))
            for (int j = 0; moved && j < na; j++)
                d->hk[ai[j]].a = anc[j];
        if (!r2)
            r2 = nl_dbg_hgo_end(d);
        if (na && !r2)
            r2 = nl_dbg_anc_out(d, anc);
        if (!r)
            r = r2;
        for (int j = 0; na && j < na; j++)
            if (anc[j] != anc0[j])
                d->hk[ai[j]].a = anc[j];
    }
    hooks_pub();
    d->pre = WDBG_CODE;
    if (r) {
        if (r == NL_EHP && !d->live) {  /* an error at full speed: nldbgs purged nlDBG, the session is over */
            setst(1, "go: the program raised %s; the session is over", hperrtext());
            wake_ui();
            dbg_ended();
            do_stack();
        } else {
            fail("go", r);
            dbg_view();
        }
        return;
    }
    if (d->fin) {
        snprintf(fin, sizeof fin, "go: finished, session over");
        dbg_goabort(DBG_GO, fin);
        return;
    }
    if ((r = dbg_view()))
        fail("go", r);
    else if (d->rsfull)
        setst(1, "go: hook at %05lX, but the return stack was full there: its deepest levels may be lost (Abort)",
              hit >= 0 ? d->hk[hit].a : d->r.pc);
    else if (hit >= 0)
        setst(0, "go: hook at %05lX (hit %ld)", d->hk[hit].a, d->hk[hit].hits);
    else
        setst(0, "go: stopped at %s %05lX", d->rpl ? "I" : "PC", d->rpl ? d->r.d0 : d->r.pc);
}

static void do_dbg(const wreq_t *q)
{
    nl_dbg_t *d = &W.dbs;
    nl_t *hp = &W.hp;
    int r = NL_OK;
    char fin[96];
    unsigned long pc0 = d->r.pc;
    static const char *nm[] = { "", "debug", "step into", "step over", "step out", "go", "abort", "set", "memory",
                                "write", "run", "skip", "mode", "skip the rest", "exec level 1", "into", "view", "continue in RPL",
                                "to the stack", "find", "cycles", "hook", "release" };
    opname(nm[q->sub]);
    if (q->sub != DBG_START && !d->live) {
        setst(1, "no debug session");
        dbg_ended();
        return;
    }
    /* cycles: counted in ML steps; an operation's own count starts at 0; RPL steps run objects at
       full speed (uncounted) */
    int run_op = q->sub == DBG_INTO || q->sub == DBG_OVER || q->sub == DBG_OUT || q->sub == DBG_RUN ||
                 q->sub == DBG_CONT || q->sub == DBG_EXEC;
    SDL_LockMutex(W.mu);
    d->cyc_on = W.dbg.cycon;
    SDL_UnlockMutex(W.mu);
    if (run_op) {
        d->cyc_last = 0;
        if (d->rpl)
            d->cyc_part |= d->cyc_on;
    }
    unsigned long upc = 0, ursk = 0;    /* counting Next/Out: run until PC = upc with RSTK level 1 = ursk */
    int until = 0;
    switch (q->sub) {
    case DBG_START: {
        pb_t b;
        b.n = 0;
        cp_seen = 0;                    /* no copies of commands entered yet */
        SDL_LockMutex(W.mu);
        W.dbg.ncp = 0;
        SDL_UnlockMutex(W.mu);
        if (q->libnum >= 0) {               /* the ROM doesn't check the number: past the link
                                               table ROMPTR@ gives whatever lies behind it */
            SDL_LockMutex(W.mu);
            int known = W.lc.libnum == q->libnum && W.lc.port == q->to && !W.lc.err[0];
            SDL_UnlockMutex(W.mu);
            if (!known) {
                wreq_t l;
                memset(&l, 0, sizeof l);
                l.level = q->to;
                l.libnum = q->libnum;
                do_libcmds(&l);
                opname(nm[q->sub]);
            }
            SDL_LockMutex(W.mu);
            int n = W.lc.libnum == q->libnum && W.lc.port == q->to && !W.lc.err[0] ? W.lc.n : -1;
            SDL_UnlockMutex(W.mu);
            if (n < 0)
                return;                     /* do_libcmds said why */
            if (q->level < 0 || q->level >= n) {
                setst(1, "library %03X has %d commands: no command %ld", q->libnum, n, q->level);
                return;
            }
        }
        long slib = q->libnum, scmd = q->level;     /* the command debugged (ROMPTR lib cmd) */
        if (slib < 0 && q->idlen) {         /* a variable holding a ROMPTR: its command's code, as Debug a
                                               command (RPL at a secondary's body, ML at a code object's) */
            pb_t g;
            uint8_t *o = NULL;
            long on = 0;
            g.n = 0;
            pb_a(&g, 0x06E97);              /* ' name @ ?SKIP FALSE: one object, also for a missing
                                               name (@ DROP left none: the drop took the user's level 1) */
            pb_id(&g, q->id, q->idlen);
            pb_a(&g, 0x0797B);
            pb_a(&g, 0x0712A);
            pb_a(&g, 0x03AC0);
            if (!nl_get_body(hp, g.p, g.n, 1, 20.0, &o, &on) && on >= 11 && nl_nibs_num(o) == 0x02E92) {
                slib = (long)(o[5] | o[6] << 4 | o[7] << 8);
                scmd = (long)(o[8] | o[9] << 4 | o[10] << 8);
            }
            free(o);
            if (on >= 0)
                nl_drop_later(hp, 1);
        }
        if (slib >= 0) {                    /* ' ROMPTR lib cmd  ROMPTR@  ?SKIP SETROMPERR */
            pb_a(&b, 0x06E97);
            pb_a(&b, 0x02E92);
            for (int k = 0; k < 3; k++)
                b.p[b.n++] = (uint8_t)(slib >> 4 * k & 15);
            for (int k = 0; k < 3; k++)
                b.p[b.n++] = (uint8_t)(scmd >> 4 * k & 15);
            pb_a(&b, 0x07E99);
            pb_a(&b, 0x0712A);
            pb_a(&b, 0x05016);              /* Undefined XLIB Name */
        } else if (q->addr) {               /* ' <addr>: a ROM object (RPL mode for a secondary) */
            pb_a(&b, 0x06E97);
            pb_a(&b, q->addr);
        } else if (q->idlen) {              /* ' name @ ?SKIP SETNONEXTERR: the stored object, in place;
                                               a missing name = Undefined Name (not a debug of junk) */
            pb_a(&b, 0x06E97);
            pb_id(&b, q->id, q->idlen);
            pb_a(&b, 0x0797B);
            pb_a(&b, 0x0712A);
            pb_a(&b, RA(0x18C92));
        } else {                            /* level 1; an ID there is EVAL's name: @ ?SKIP SETNONEXTERR,
                                               its variable's object (as Debug a variable), the ID taken */
            SDL_LockMutex(W.mu);
            int id1 = W.depth > 0 && W.stack[0].prolog == 0x02E48;
            SDL_UnlockMutex(W.mu);
            if (id1) {
                pb_a(&b, 0x0797B);
                pb_a(&b, 0x0712A);
                pb_a(&b, RA(0x18C92));
            }
        }
        setst(0, "starting the debugger ...");
        wake_ui();
        r = nl_dbg_start(d, hp, b.p, b.n, 1);   /* a secondary: RPL mode */
        if (r == NL_EHP && hp->hperr == 9 && !nl_dbg_clean_start(hp, b.n > 0))  /* Object In Use: a stale
                                                   :0:nlDBG (a session that never ended): it and the
                                                   start's leftovers gone, once more */
            r = nl_dbg_start(d, hp, b.p, b.n, 1);
        if (r) {
            fail("debug", r);
            if (r == NL_EHP)
                do_stack();
            if (!d->live)
                dbg_ended();
            return;
        }
        memset(W.dbg.prev, 0, sizeof W.dbg.prev);
        dbg_env0 = 1;                   /* the first view read takes TEMPENV (a read right here, before
                                           the step state is set up, broke the session's end) */
        if (slib >= 0 && d->rpl)        /* a covered port's command: the copy ROMPTR@ made */
            cp_add(d, (d->r.d0 - 5) & 0xFFFFF, (unsigned long)slib << 12 | (unsigned long)scmd);
        dbg_defviews();
        if ((r = nl_dbg_hook_on(d)))    /* compiled hooks (GOSBVL =nlHOOK, Jazz's vector) reach the engine */
            fail("debug: hooks", r), r = NL_OK;
        hooks_pub();
        if (W.syms)                     /* SDB's tables by name (a missing one: that word as any other) */
            nl_dbg_rpl_names(d, W.syms);
        if (getenv("NL_DBGLOG"))        /* tests: where the engine is (pc_watch on its routines) */
            fprintf(stderr, "dbgeng: base=%05lX catch=%05lX names=%d\n", (unsigned long)d->base,
                    (unsigned long)d->catchp, d->ntab);
        dbg_fromvar = q->idlen > 0 || q->libnum >= 0 || q->addr;    /* Abort drops the recalled object */
        d->pre = WDBG_CODE;             /* each step reads the code view's nibbles after it */
        dbg_vgen = -1;
        break;
    }
    case DBG_INTO: r = d->rpl ? nl_dbg_rpl_into(d) : nl_dbg_into(d); break;
    case DBG_SKIP: r = nl_dbg_rpl_skip(d); break;
    case DBG_MODE:
        r = nl_dbg_rpl_mode(d, q->level != 0);
        break;
    case DBG_SEMI: r = nl_dbg_rpl_semi(d); break;
    case DBG_CONT:
        setst(0, "continue in RPL: running to the next object (Cancel stops)");
        wake_ui();
        r = nl_dbg_rpl_cont(d);
        break;
    case DBG_EXEC: r = nl_dbg_rpl_exec(d); break;
    case DBG_DUMP: r = nl_dbg_rpl_dump(d, q->level == 2); break;
    case DBG_NOIN: d->noin = q->level != 0; break;
    case DBG_CYC:
        if (q->level == 2)
            d->cyc = d->cyc_last = 0, d->cyc_part = 0;
        else {
            SDL_LockMutex(W.mu);
            W.dbg.cycon = q->level != 0;
            SDL_UnlockMutex(W.mu);
            if (q->level)               /* counting from here: what ran before is not in it */
                d->cyc = d->cyc_last = 0, d->cyc_part = 0;
        }
        break;
    case DBG_ENV:                       /* the right pane: the next view reads it */
        SDL_LockMutex(W.mu);
        W.dbg.env = (int)q->level;
        SDL_UnlockMutex(W.mu);
        break;
    case DBG_OVER:
    case DBG_OUT:
        if (d->cyc_on && !d->rpl) {     /* counting: Next/Out step every instruction (a Run until back) */
            if (q->sub == DBG_OVER) {
                uint8_t c[22];
                nl_ins_t in;
                if ((r = nl_dbg_read(d, (long)d->r.pc, 22, c)))
                    break;
                nl_sat_decode(c, d->r.pc, &in);
                if (in.cls != NL_I_CALL) {
                    r = nl_dbg_into(d);
                    break;
                }
                until = 1, upc = (d->r.pc + (unsigned long)in.len) & 0xFFFFF, ursk = d->r.rstk[0];
            } else {
                if (!d->r.rstk[0]) {
                    setst(1, "step out: the return stack is empty");
                    return;
                }
                until = 2, upc = d->r.rstk[0], ursk = d->r.rstk[1];
            }
        } else if (!d->rpl || !q->nbp) {
            r = q->sub == DBG_OUT ? (d->rpl ? nl_dbg_rpl_out(d) : nl_dbg_out(d))
                                  : (d->rpl ? nl_dbg_rpl_next(d) : nl_dbg_over(d));
            break;
        }
        /* RPL with breakpoints: Into steps (full speed would pass them), Next until the return stack
           is back at its depth, Out until it is below */
        /* fall through */
    case DBG_RUN: {
        /* Run until a breakpoint. ML: block steps, a hit = PC; at =Loop also the RPL hits (I, the
           object at I: RPL mode then). RPL: object steps (Into), a hit = I or the object at I.
           Only RAM/port breakpoints (ramonly): a ROM secondary holds none (Next over it), and ML goes
           on in RPL from =Loop; a code object that holds a breakpoint is entered in ML. */
        unsigned long *mlbp = NULL;     /* ML: ROMPTR breakpoints as their commands' addresses */
        long *hits = calloc((size_t)(q->nbp + q->nro + 1), sizeof *hits);   /* per bp, then per ro */
        int nromp = 0, ramonly = q->nbp > 0;
        if (!hits) {
            setst(1, "out of memory");
            return;
        }
        if (q->nro)                     /* (a covered command's breakpoints: RPL, RAM) */
            ramonly = q->nbp >= 0;
        for (int i = 0; i < q->nbp; i++) {
            nromp += (q->bp[i] & WDBG_ROMP) != 0;
            ramonly &= !(q->bp[i] & WDBG_ROMP) && q->bp[i] >= NL_RAM0(d->hp);
        }
        if (q->nbp && !(mlbp = malloc((size_t)q->nbp * sizeof *mlbp))) {
            setst(1, "out of memory");
            free(hits);
            return;
        }
        for (int i = 0; i < q->nbp; i++) {
            mlbp[i] = q->bp[i];
            if (!(q->bp[i] & WDBG_ROMP) || d->rpl)
                continue;
            const char *why = "";
            unsigned lib = (unsigned)(q->bp[i] >> 12 & 0xFFF), cmd = (unsigned)(q->bp[i] & 0xFFF);
            if ((r = romp_addr(d, lib, cmd, &mlbp[i], &why)))
                break;
            if (!mlbp[i]) {
                setst(1, "ROMPTR %03X %03X: %s", lib, cmd, why);
                free(mlbp);
                free(hits);
                return;
            }
        }
        if (r) {
            free(mlbp);
            free(hits);
            break;
        }
        /* breakpoints in TEMPOB: GC anchors (return stack levels a GC updates), read back when
           TEMPTOP changed */
        unsigned long anc[32], anc0[32], tb[2] = { 0, 0 };
        int ai[32], na = 0;
        uint8_t tt[10];
        if (q->nbp && !(r = nl_dbg_read(d, nl_ram(d->hp, 0x806E9), 10, tt))) {
            tb[0] = nnum(tt, 5), tb[1] = nnum(tt + 5, 5);
            for (int i = 0; i < q->nbp && na < 32; i++)
                if (!(q->bp[i] & WDBG_ROMP) && q->bp[i] >= tb[0] && q->bp[i] < tb[1])
                    ai[na] = i, anc0[na] = anc[na] = q->bp[i], na++;
            if (na)
                r = nl_dbg_anc_in(d, anc, na);
        }
        if (r) {
            free(mlbp);
            free(hits);
            break;
        }
        /* breakpoints in covered-port commands (lib << 12 | cmd, offset): addresses in the copy Into
           entered (the one I is in now, then each new one) */
        unsigned long tr[64], crc, ca;
        int ntr = 0, tri[64];           /* tri: the ro index of tr */
        SDL_LockMutex(W.mu);
        for (int j = 0; j < W.dbg.ncp; j++)
            if (d->rpl && d->r.d0 >= W.dbg.cp[j].a && d->r.d0 < W.dbg.cp[j].a + W.dbg.cp[j].n)
                for (int i = 0; i < q->nro && ntr < 64; i++)
                    if (q->ro[2 * i] == W.dbg.cp[j].rc)
                        tri[ntr] = i, tr[ntr++] = W.dbg.cp[j].a + q->ro[2 * i + 1];
        SDL_UnlockMutex(W.mu);
        int noblock = getenv("NL_DBG_NOBLOCK") != NULL;     /* measuring: one instruction per X */
        int rpl0 = d->rpl, first = 1;
        unsigned long b0 = d->r.b & 0xFFFFF, inext = 0;
        if (rpl0 && q->sub == DBG_OVER) {  /* Next over a pointer: back at the object after it. B alone
                                              misses it: a ROM word run by Into steps can come back
                                              with B higher (xSIN: +22 nibbles) */
            int k0 = 0;
            unsigned long ob0 = 0;
            if (!nl_dbg_rpl_kind(d, &k0, &ob0) && ob0 != d->r.d0)
                inext = (d->r.d0 + 5) & 0xFFFFF;
        }
        long n = 0;
        Uint64 shown = SDL_GetTicks();
        const char *why = "stopped";
        unsigned long last[3] = { 0, 0, 0 };
        d->pre = noblock ? 22 : 48;     /* ML: the next block's nibbles (the view comes at the end) */
        for (;;) {
            int hit = 0;
            d->tmoved = 0;
            if (!first && (q->nbp || q->nro) && !(!d->rpl && loop_bp(d->r.pc, mlbp, q->nbp)) && nl_dbg_atloop(d)) {        /* ML at the inner loop (or an inline one) */
                if ((r = rpl_hit(d, q, nromp, hits, &hit)))
                    break;
                if (hit || (ramonly && !d->fin)) {
                    if ((r = nl_dbg_rpl_mode(d, 1)))
                        break;
                    if (hit) {
                        why = "breakpoint";
                        break;
                    }
                }
            }
            first = 0;
            if (d->rpl) {
                int k = 0;
                unsigned long ob = 0;
                if ((q->nbp || q->nro) && (r = nl_dbg_rpl_kind(d, &k, &ob)))
                    break;
                if (k == NL_NK_CODE && (r = code_holds(d, ob, mlbp, q->nbp, &hit)))
                    break;
                if (hit) {                  /* a code object with an ML breakpoint: ML from its start */
                    if ((r = nl_dbg_rpl_mode(d, 0)))
                        break;
                    continue;
                }
                hp->nocancel = 1;       /* a ROM secondary at full speed (Next), else Into */
                r = ramonly && k == NL_NK_RPL && ob < NL_RAM0(d->hp) ? nl_dbg_rpl_next(d) : nl_dbg_rpl_into(d);
                hp->nocancel = 0;
                if (r)
                    break;
                n++;
                if (d->fin) {
                    why = "finished";
                    break;
                }
                unsigned long bb = d->r.b & 0xFFFFF;
                if (rpl0 && (q->sub == DBG_OVER ? bb <= b0 || d->r.d0 == inext : q->sub == DBG_OUT && bb < b0)) {
                    why = "back";
                    break;
                }
                if ((r = rpl_hit(d, q, nromp, hits, &hit)))
                    break;
                if (note_copy(d, &crc, &ca))    /* a covered command entered: its breakpoints */
                    for (int i = 0; i < q->nro && ntr < 64; i++)
                        if (q->ro[2 * i] == crc)
                            tri[ntr] = i, tr[ntr++] = ca + q->ro[2 * i + 1];
                for (int j = 0; j < ntr; j++)
                    if (tr[j] == d->r.d0)
                        hit |= bp_take(q, hits, q->nbp + tri[j]);
            } else {
                unsigned long at = d->r.pc;
                long k = 1;
                hp->nocancel = 1;       /* a step's frames always complete: the session stays */
                r = noblock ? nl_dbg_into(d) : nl_dbg_block(d, mlbp, q->nbp, &k);
                hp->nocancel = 0;
                if (r)
                    break;
                n += k;
                if (d->fin) {           /* the program returned (RPL mode now) */
                    why = "finished";
                    break;
                }
                last[2] = last[1], last[1] = last[0], last[0] = at;
                for (int i = 0; i < q->nbp; i++)
                    if (mlbp[i] == d->r.pc)
                        hit |= bp_take(q, hits, i);
                if (until && d->r.pc == upc && d->r.rstk[0] == ursk) {
                    why = "back";
                    break;
                }
            }
            if (na && d->tmoved) {      /* TEMPOB grew or shrank (nl_dbg knows): a GC may have moved them */
                int moved;
                if ((r = nl_dbg_anc_get(d, anc, &moved)))
                    break;
                for (int j = 0; moved && j < na; j++) {
                    if (q->bp[ai[j]] != anc[j]) {       /* (one now at I / PC: a hit) */
                        q->bp[ai[j]] = mlbp[ai[j]] = anc[j];
                        if (d->rpl ? anc[j] == d->r.d0 : anc[j] == d->r.pc)
                            hit |= bp_take(q, hits, ai[j]);
                    }
                }
            }
            if (hit) {
                why = "breakpoint";
                break;
            }
            if (hp->cancel) {
                hp->cancel = 0;
                break;
            }
            if (!q->noview && SDL_GetTicks() - shown > 400) {   /* the window follows (ML: registers only) */
                shown = SDL_GetTicks();
                if (d->rpl) {
                    if ((r = dbg_view()))
                        break;
                } else {
                    SDL_LockMutex(W.mu);
                    W.dbg.r = d->r;
                    W.dbg.steps = d->steps;
                    W.dbg.cyc = d->cyc, W.dbg.cyclast = d->cyc_last;
                    W.dbg.seq++;
                    SDL_UnlockMutex(W.mu);
                }
                if (d->rpl)
                    setst(0, "%s: %ld steps, I %05lX (Cancel stops)", nm[q->sub], n, d->r.d0);
                else
                    setst(0, "%s: %ld steps, PC %05lX (Cancel stops)", nm[q->sub], n, d->r.pc);
                wake_ui();
            }
        }
        if (na) {                       /* the anchors out; the GUI's list follows the moves */
            int r2 = nl_dbg_anc_out(d, anc);
            if (!r)
                r = r2;
            SDL_LockMutex(W.mu);
            W.dbg.nbpmap = 0;
            for (int j = 0; j < na; j++)
                if (anc[j] && anc[j] != anc0[j]) {
                    W.dbg.bpmap[2 * W.dbg.nbpmap] = anc0[j];
                    W.dbg.bpmap[2 * W.dbg.nbpmap++ + 1] = anc[j];
                }
            if (W.dbg.nbpmap)
                W.dbg.bpmapseq++;
            SDL_UnlockMutex(W.mu);
        }
        free(mlbp);
        SDL_LockMutex(W.mu);            /* the hits to the GUI's list (bp at its address now) */
        W.dbg.nhits = 0;
        for (int i = 0; i < q->nbp + q->nro && W.dbg.nhits < 64; i++)
            if (hits[i]) {
                int k = W.dbg.nhits++, ro = i >= q->nbp;
                W.dbg.hits[k].a = ro ? q->ro[2 * (i - q->nbp)] : q->bp[i];
                W.dbg.hits[k].off = ro ? q->ro[2 * (i - q->nbp) + 1] : (unsigned long)-1;
                W.dbg.hits[k].n = hits[i];
            }
        if (W.dbg.nhits)
            W.dbg.hitseq++;
        SDL_UnlockMutex(W.mu);
        free(hits);
        if (last[0]) {
            SDL_LockMutex(W.mu);
            memmove(W.dbg.prev + 3, W.dbg.prev, 5 * sizeof *W.dbg.prev);
            memcpy(W.dbg.prev, last, sizeof last);
            SDL_UnlockMutex(W.mu);
            pc0 = d->r.pc;              /* prev done here */
        }
        d->pre = WDBG_CODE;
        if (r) {
            fail(nm[q->sub], r);
            dbg_view();
            return;
        }
        if ((r = dbg_view()))
            fail(nm[q->sub], r);
        else if (d->rpl && d->fin) {
            snprintf(fin, sizeof fin, "%s: finished after %ld steps, session over", nm[q->sub], n);
            dbg_goabort(DBG_GO, fin);
        } else if (d->rpl)
            setst(0, "%s: %s at I %05lX after %ld steps", nm[q->sub], why, d->r.d0, n);
        else
            setst(0, "%s: %s at %05lX after %ld steps", nm[q->sub], why, d->r.pc, n);
        return;
    }
    case DBG_FIND: {                    /* a library command by name: Break (0) or Run to (1) */
        unsigned long v;
        if ((r = romp_find(d, q->label, &v)))
            break;
        if (q->level == 0) {
            SDL_LockMutex(W.mu);
            W.dbg.found = v;
            W.dbg.foundseq++;
            SDL_UnlockMutex(W.mu);
        }
        if (!v) {
            setst(1, "%s: no such address, entry or library command", q->label);
            return;
        }
        if (q->level == 0) {
            setst(0, "%s = ROMPTR %03lX %03lX", q->label, v >> 12 & 0xFFF, v & 0xFFF);
            return;
        }
        wreq_t q2 = *q;
        q2.sub = DBG_RUN;
        if (!(q2.bp = malloc(((size_t)q->nbp + 1) * sizeof *q2.bp))) {
            setst(1, "out of memory");
            return;
        }
        if (q->nbp)
            memcpy(q2.bp, q->bp, (size_t)q->nbp * sizeof *q2.bp);
        q2.bp[q2.nbp++] = v;
        do_dbg(&q2);
        free(q2.bp);
        return;
    }
    case DBG_SET:
        d->r = q->regs;
        r = nl_dbg_setregs(d);
        break;
    case DBG_WRITE: {                   /* nlDBG: its code (< DBG_ENG nibbles) below the block */
        long a = q->level == -1 ? (long)d->r.pc : q->level == -2 ? d->base : q->level & 0xFFFFF;
        long lo = d->base - DBG_ENG, hi = d->base + DBG_DATN;
        if (q->nprog <= 0 || q->nprog > (long)sizeof q->prog)
            return;
        if (a < hi && a + q->nprog > lo) {
            setst(1, "write: %05lX-%05lX is the debugger itself (nlDBG)", a, a + q->nprog - 1);
            return;
        }
        r = nl_dbg_write(d, a, q->prog, q->nprog);
        break;
    }
    case DBG_MEM:                       /* (the GUI changed the views: the view below reads them) */
        break;
    case DBG_GO: {                      /* hooks: until one; none: the program runs on */
        int tmp = 0;                    /* Go to (addr): a hook for this Go only */
        if (q->addr) {
            const char *why = NULL;
            int had = 0;
            for (int i = 0; i < d->nhk; i++)
                had |= d->hk[i].a == (q->addr & 0xFFFFF);
            if ((r = nl_dbg_hook_add(d, q->addr, &why)))
                break;
            if (why) {
                setst(1, "go to %05lX: %s (Run to here steps there)", q->addr & 0xFFFFF, why);
                return;
            }
            tmp = !had;
        }
        if (d->nhk || (d->von && nl_dbg_hgo_can(d)))   /* (compiled hooks may be anywhere: the vector) */
            dbg_hgo();
        else
            dbg_goabort(q->sub, NULL);
        if (tmp && d->live) {
            nl_dbg_hook_del(d, q->addr);
            hooks_pub();
        }
        return;
    }
    case DBG_RELEASE:                   /* the hooks back, the program runs on */
        dbg_goabort(DBG_GO, NULL);
        return;
    case DBG_HOOK: {
        const char *why = NULL;
        if (q->level) {
            if ((r = nl_dbg_hook_add(d, q->addr, &why)))
                break;
            if (why)
                setst(1, "hook at %05lX: %s", q->addr & 0xFFFFF, why);
            else
                setst(0, "hook at %05lX: Go stops there", q->addr & 0xFFFFF);
        } else
            setst(0, nl_dbg_hook_del(d, q->addr) ? "hook at %05lX removed" : "no hook set at %05lX (a compiled "
                  "one stays)", q->addr & 0xFFFFF);
        hooks_pub();
        return;
    }
    case DBG_ABORT:
        dbg_goabort(q->sub, NULL);
        return;
    }
    if (r == NL_OK && (q->sub == DBG_INTO || q->sub == DBG_OVER || q->sub == DBG_OUT) && d->r.pc != pc0) {
        SDL_LockMutex(W.mu);
        memmove(W.dbg.prev + 1, W.dbg.prev, 7 * sizeof *W.dbg.prev);
        W.dbg.prev[0] = pc0;
        SDL_UnlockMutex(W.mu);
    }
    if (r) {
        if (r == NL_EHP && !d->live) {  /* an error at full speed: nldbgs purged nlDBG, the session is over */
            setst(1, "%s: the program raised %s; the session is over", nm[q->sub], hperrtext());
            wake_ui();
        } else
            fail(nm[q->sub], r);
        if (!d->live) {
            dbg_ended();
            if (W.connected)            /* (a lost line: nothing to show) */
                do_stack();
        } else
            dbg_view();
        return;
    }
    if ((r = q->noview && !d->fin && !d->errn && !d->bad ? dbg_view_lite(q->noview == 2) : dbg_view()))
        fail(nm[q->sub], r);
    else if (d->rpl && d->fin) {        /* (Go and Abort would leave the same stack: the session ends) */
        snprintf(fin, sizeof fin, "%s: finished, session over", nm[q->sub]);
        dbg_goabort(DBG_GO, fin);
    }
    else if (d->rpl)
        setst(0, "%s: I %05lX, %ld steps", nm[q->sub], d->r.d0, d->steps);
    else
        setst(0, "%s: PC %05lX, %ld steps", nm[q->sub], d->r.pc, d->steps);
}

/* the connect's end, NIBLINK awake (rate, screen, stack, path, listing) */
static int awake_beacons;               /* this NIBLINK beacons while awake too (beacon_watch) */
static void niblink_check(int lite, int sw);

static void connected(const wreq_t *q, const char *how)
{
    nl_t *hp = &W.hp;
    int r;
    if (hp->rate != q->baud && (r = nl_baud(hp, q->baud)))
        { fail("rate", r); return; }
    SDL_LockMutex(W.mu);
    W.connected = 1;
    W.asleep = 0;
    awake_beacons = hp->wmodel != 0;    /* W answered "!" + model: a NIBLINK that beacons awake too
                                           (else learnt from its first beacon) */
    W.want_rate = q->baud;
    W.rate = hp->rate;
    SDL_UnlockMutex(W.mu);
    if (hp->vname[0])
        setst(0, "connected through the virtual serial cable %s (%s)", hp->vname, how);
    else
        setst(0, "connected (%s, %d baud)", how, hp->rate);
    wake_ui();
    if ((r = nl_dbg_clean(hp)) && r != NL_EHP)     /* a stale nlDBG (a session that never ended) */
        { fail("connect", r); return; }
    static const uint8_t none[10] = { 0xD, 0x9, 0xD, 2, 0, 0xB, 2, 1, 3, 0 };   /* :: ; */
    hp->loud = 1;                       /* the HP shows its stack (NlDraw), then the views: one batch */
    do_refresh(1, 1, 1, q->flags, none, 10, NULL);
    niblink_check(hp->wlite, 0);
}

/* after a connect: NIBLINK on the HP the same as the app's? W's reply "!" model CRC says so (the CRC
   stored at the end of its library); an older NIBLINK sends "!" only: then the port listing (size +
   the library's last 4 nibbles). Different: updated at once in its port, no question: one version
   only; of the kind it is (a GX: full or light; lite). Not found in a port (runs from a copy): left
   alone. sw: Switch (OP_NLSWITCH): lite = the other kind, its messages. */
static void niblink_check(int lite, int sw)
{
    nl_t *hp = &W.hp;
    size_t fb;
    const uint8_t *f = nl_niblink_file(hp->wmodel, lite, &fb);
    if (fb < 8 + 10)
        return;
    size_t nn = 2 * (fb - 8);
    uint8_t *lib = malloc(nn), crc[4];
    if (!lib)
        return;
    nl_bytes_to_nibs(f + 8, fb - 8, nn, lib);
    long n = 5 + (long)nnum(lib + 5, 5), hsize = -1, off = -1;
    if (n <= (long)nn && hp->wmodel && hp->wcrc == nnum(lib + n - 4, 4)) {
        free(lib);                      /* the same: nothing to read */
        return;
    }
    if (!W.ports_valid && do_ports()) {
        free(lib);
        return;
    }
    unsigned prolog = 0;
    int port = -1, r = NL_OK;
    for (port = 0; port < 34; port++)
        if ((off = port_find(port, 0x6BB, NULL, 0, &hsize, &prolog)) >= 0)
            break;
    if (off < 0 || prolog != 0x02B40 || n > (long)nn) {
        free(lib);
        if (sw)
            setst(1, "NIBLINK is not in a port of the HP: nothing to switch");
        return;
    }
    long base;
    if (!(r = part_base(PLOC_PART(off), &base)))
        r = nl_read_any(hp, base + PLOC_OFF(off) + hsize - 4, 4, PLOC_PART(off), crc);
    if (r || (hsize == n && !memcmp(crc, lib + n - 4, 4))) {
        free(lib);
        if (r)
            fail("NIBLINK check", r);
        return;
    }
    const char *how;
    setst(0, "updating NIBLINK on the HP (port %d: %ld nibbles, CRC %04lX -> %ld, %04lX) ...", port,
          hsize, nnum(crc, 4), n, nnum(lib + n - 4, 4));
    wake_ui();
    r = nl_update(hp, lib, n, port, &how);
    free(lib);
    if (r) {
        fail("update NIBLINK", r);
        return;
    }
    do_ports();
    if (sw)
        setst(0, "NIBLINK in port %d is now the %s one", port, hp->wlite ? "light" : "full");
    else
        setst(0, "NIBLINK updated in port %d (the app's version)", port);
}

static void kermit_up(const wreq_t *q, int installed, int xserv);

/* NLSRV runs in the server's place (Kermit, or the HP49G's XModem server): wake it, then the
   usual connect */
static void kermit_up(const wreq_t *q, int installed, int xserv)
{
    nl_t *hp = &W.hp;
    const char *how;
    int r;
    SDL_LockMutex(W.mu);
    W.kermit = W.xserv = 0;
    SDL_UnlockMutex(W.mu);
    if ((r = nl_wake(hp, 15, &how)))
        { fail("connect", r); return; }
    (void)installed;                    /* (nlkerm's variable nlK: purged on the HP before it ran) */
    connected(q, xserv ? (installed ? "installed and started from the XModem server" : "started from the XModem server") :
              installed ? "installed and started from the Kermit server" : "started from the Kermit server");
}

/* NIBLINK there: start it; else the GUI asks for the port (W.kask, W.kports). xserv: the HP49G's
   XModem server (no install from it yet) */
static void kermit_go(const wreq_t *q, int xserv)
{
    nl_t *hp = &W.hp;
    nl_kport_t p[NL_KPORTS];
    int n = 0, r;
    if (xserv) {
        setst(0, "starting NIBLINK from the XModem server ...");
        wake_ui();
        if ((r = nl_xserv_start(hp)) != NL_EHP) {  /* NIBLINK in use: it runs now */
            if (r)
                { fail("start", r); return; }
            kermit_up(q, 0, 1);
            return;
        }
        SDL_LockMutex(W.mu);
        W.kermit = W.xserv = 1;
        SDL_UnlockMutex(W.mu);
        setst(0, "NIBLINK is not installed: reading the ports ...");
        wake_ui();
        if ((r = nl_xserv_ports(hp, p, &n)))
            { fail("ports", r); return; }
        goto ask;
    }
    SDL_LockMutex(W.mu);
    W.kermit = 1;
    SDL_UnlockMutex(W.mu);
    setst(0, "Kermit server: reading the ports ...");
    wake_ui();
    setst(0, "starting NIBLINK from the Kermit server ...");
    wake_ui();
    if ((r = nl_kermit_start(hp)) != NL_EHP) {     /* NIBLINK in use: it runs now */
        if (r && r != NL_ECANCEL && nl_xserv_probe(hp) == 1) {
            SDL_LockMutex(W.mu);                    /* not Kermit after all: the XModem server */
            W.kermit = 0;
            SDL_UnlockMutex(W.mu);
            kermit_go(q, 1);
            return;
        }
        if (r)
            { fail("start", r); return; }
        kermit_up(q, 0, 0);
        return;
    }
    setst(0, "NIBLINK is not installed: reading the ports ...");
    wake_ui();
    if ((r = nl_kermit_ports(hp, p, &n)))
        { fail("ports", r); return; }
    if (hp->wmodel != '9' && (r = nl_kermit_model(hp)))   /* GX or SX: the dialog offers a GX light */
        { fail("model", r); return; }
ask:
    SDL_LockMutex(W.mu);
    memcpy(W.kports, p, sizeof p);
    W.nkports = n;
    W.kask = 1;
    W.kbaud = q->baud;
    W.kflags = q->flags;
    SDL_UnlockMutex(W.mu);
    setst(0, "NIBLINK is not on the HP: choose a port to install it");
    wake_ui();
}


/* r (compressed, a CRC over the source) fails where RAM changes while it is read: R then */
static int mem_read(nl_t *hp, long a, long n, int port, uint8_t *o)
{
    int r = nl_read_any(hp, a, n, port, o);
    return r == NL_EPROTO ? nl_read_port(hp, a, n, port, o) : r;
}

/* OP_MEM: read, write or find (outside a session: R/r and nlpoke) */
static void do_mem(const wreq_t *q)
{
    nl_t *hp = &W.hp;
    int r;
    long a = q->level, n = (long)q->mask;
    opname("memory");
    if (q->sub == MEM_WRITE) {
        if ((r = nl_write(hp, a, q->data, q->ndata)))
            { fail("write", r); return; }
        setst(0, "wrote %ld nibbles at %05lX", q->ndata, a);
        return;
    }
    if (n <= 0 || n > WMEM_MAX || (q->sub == MEM_FIND && q->ndata < 1))
        { setst(1, "memory: bad length"); return; }
    if (q->sub == MEM_READ) {
        uint8_t *o = malloc((size_t)n);
        if (!o)
            { fail("read", NL_ENOMEM); return; }
        if ((r = mem_read(hp, a, n, q->to, o)))
            { free(o); fail("read", r); return; }
        SDL_LockMutex(W.mu);
        free(W.mem.nibs);
        W.mem.nibs = o, W.mem.a = a, W.mem.n = n;
        W.mem.seq++;
        SDL_UnlockMutex(W.mu);
        setst(0, "read %ld nibbles at %05lX", n, a);
        return;
    }
    long k = q->ndata, ch = 4096, nf = 0, more = 0, found[WMEM_FOUND];   /* find: chunks overlapping by k - 1 */
    uint8_t *o = malloc((size_t)(ch + k));
    if (!o)
        { fail("find", NL_ENOMEM); return; }
    for (long p = a; p < a + n; p += ch) {
        long m = a + n - p < ch ? a + n - p : ch, mm = m + k - 1 <= a + n - p ? m + k - 1 : a + n - p;
        if ((r = mem_read(hp, p, mm, q->to, o)))
            { free(o); fail("find", r); return; }
        for (long i = 0; i + k <= mm && i < m; i++)
            if (!memcmp(o + i, q->data, (size_t)k)) {
                if (nf < WMEM_FOUND)
                    found[nf++] = p + i;
                else
                    more++;
            }
    }
    free(o);
    SDL_LockMutex(W.mu);
    memcpy(W.mem.found, found, sizeof found);
    W.mem.nfound = (int)nf, W.mem.more = (int)more;
    W.mem.seq++;
    SDL_UnlockMutex(W.mu);
    setst(0, "found %ld", nf + more);
}

/* a grob's header (prolog size height width) at a: its height, width, row nibbles, data address */
static int grob_at(nl_t *hp, long a, long *h, long *w, long *rn, long *d)
{
    uint8_t b[20];
    int r = nl_read(hp, a, 20, b);
    if (r)
        return r;
    if (nl_nibs_num(b) != 0x02B1E)
        return NL_ERR;
    *h = nl_nibs_num(b + 10), *w = nl_nibs_num(b + 15);
    *rn = (*w + 7) / 8 * 2;
    *d = a + 20;
    return NL_OK;
}

/* OP_SCREEN: the shown grob (VDISP) for the main lines (LINECOUNTg + 1), the menu grob (VDISP2)
   for the rest; GX rev R RAM addresses */
static void do_screen(void)
{
    nl_t *hp = &W.hp;
    uint8_t p[15], lc[2], rows[64 * 34];
    long h, w, rn, d, lines;
    int r;
    opname("screen");
    memset(rows, 0, sizeof rows);
    if ((r = nl_read(hp, nl_ram(hp, 0x806D0), 15, p)) || (r = nl_read(hp, nl_ram(hp, 0x8069A), 2, lc)))
        { fail("screen", r); return; }
    lines = ((lc[0] | lc[1] << 4) & 0x3F) + 1;
    if (lines > 64)
        lines = 64;
    long vd = nl_nibs_num(p + 10), menu = nl_nibs_num(p);
    for (int part = 0; part < 2; part++) {
        long n = part ? 64 - lines : lines, at = part ? lines : 0;
        if (!n)
            continue;
        if ((r = grob_at(hp, part ? menu : vd, &h, &w, &rn, &d)))
            {
                if (r == NL_ERR)
                    setst(1, "screen: no grob at %05lX", part ? menu : vd);
                else
                    fail("screen", r);
                return;
            }
        if (n > h)
            n = h;
        uint8_t *g = malloc((size_t)(n * rn));
        if (!g)
            { fail("screen", NL_ENOMEM); return; }
        if ((r = nl_read_any(hp, d, n * rn, 0, g)))
            { free(g); fail("screen", r); return; }
        for (long y = 0; y < n; y++)
            memcpy(rows + (at + y) * 34, g + y * rn, (size_t)(rn < 34 ? rn : 34));
        free(g);
    }
    uint8_t *o = malloc(20 + 64 * 34);
    if (!o)
        { fail("screen", NL_ENOMEM); return; }
    long n = nl_grob_obj(131, 64, rows, o);
    SDL_LockMutex(W.mu);
    free(W.scr);
    W.scr = o, W.nscr = n;
    W.scr_seq++;
    SDL_UnlockMutex(W.mu);
    setst(0, "screen read");
}

static void run(const wreq_t *q)
{
    nl_t *hp = &W.hp;
    int r;
    Uint64 t0 = SDL_GetTicks();
    if (q->op != OP_CONNECT && q->op != OP_DISCONNECT && q->op != OP_PRINT && !(q->op == OP_KINSTALL && W.kermit) && !W.connected) {
        setst(1, "not connected");
        return;
    }
    if (W.dbs.live && q->op != OP_DBG && q->op != OP_DISCONNECT) {
        setst(1, "the debugger holds the HP: Go or Abort first");
        return;
    }
    /* asleep (Z), or the HP went DEEP by itself (5 min without a command): wake it first (a debug
       start too; a live session is in the engine, which never sleeps) */
    if (q->op != OP_CONNECT && q->op != OP_DISCONNECT && q->op != OP_SLEEP && !W.dbs.live &&
        (W.asleep || SDL_GetTicks() - W.last > 270000)) {
        const char *how;
        opname("wake");
        setst(0, "waking the HP (next beacon, <= 8 s) ... Esc = cancel");
        wake_ui();
        if ((r = nl_wake(hp, 15, &how))) {
            fail("wake", r);
            return;
        }
        if (W.want_rate && hp->rate != W.want_rate && (r = nl_baud(hp, W.want_rate))) {
            fail("rate", r);
            return;
        }
        SDL_LockMutex(W.mu);
        W.asleep = 0;
        W.rate = hp->rate;
        SDL_UnlockMutex(W.mu);
        nl_draw(hp);                    /* DEEP left the screen dark */
    }
    if (q->op == OP_DBG) {          /* the engine never sleeps and answers no W */
        long q0 = W.hp.st_req, o0 = W.hp.st_out, i0 = W.hp.st_in;
        Uint64 t0 = SDL_GetTicksNS();
        nl_tlog("dbg %d", q->sub);
        do_dbg(q);
        nl_tlog("dbg %d done", q->sub);
        if (getenv("NL_DBGLOG"))        /* tests: what a request cost (the view included) */
            fprintf(stderr, "dbgstat: sub=%d req=%ld out=%ld in=%ld ms=%.1f\n", q->sub, W.hp.st_req - q0,
                    W.hp.st_out - o0, W.hp.st_in - i0, (double)(SDL_GetTicksNS() - t0) / 1e6);
        return;
    }
    long d0 = -1;                       /* stack depth before a helper program */
    if (q->op == OP_CD || q->op == OP_RCL || q->op == OP_PURGE || q->op == OP_VGET || q->op == OP_PGET ||
        q->op == OP_PMOVE || q->op == OP_XFER || q->op == OP_ORD || q->op == OP_RESTORE || (q->op == OP_PEEK && q->src) ||
        q->op == OP_VPUT)
        d0 = depth_now();
    if (q->op != OP_PEEK && q->op != OP_STACK && q->op != OP_LIST && q->op != OP_TREE && q->op != OP_PLIST)
        pv_flush();                     /* the HP may change: the previews read before are old */
    switch (q->op) {
    case OP_CONNECT: {
        const char *how = "";
        int kermit = 0;
        opname("connect");
        if (hp->fd > 0)
            nl_close(hp);                /* (the virtual cable stays open: nl_vport_name) */
        SDL_LockMutex(W.mu);
        W.connected = W.lost = 0;
        W.depth = -1;
        W.dir_valid = 0;
        W.pathn = -1;
        W.port = -1;
        hpdir_free(&W.dir);
        hpports_free(&W.ports);
        W.ports_valid = 0;
        SDL_UnlockMutex(W.mu);
        setst(0, "connecting to %s ...", q->dev);
        wake_ui();
        r = nl_open(hp, q->dev, q->baud);
        SDL_LockMutex(W.mu);
        snprintf(W.vname, sizeof W.vname, "%s", nl_vport_name());
        W.emu = hp->vname[0] != 0;
        SDL_UnlockMutex(W.mu);
        if (r)
            { fail("connect", r); break; }
        if (hp->vname[0]) {             /* the virtual cable: the emulator connects to it now */
            setst(0, "virtual serial cable: %s: set it as Emu48's wire, start NLSRV; waiting for the HP ... "
                  "(Cancel stops)", hp->vname);
            wake_ui();
        }
        if (!q->kermit) {               /* tests, auto connect: NIBLINK only, as always */
            if ((r = nl_wake(hp, hp->vname[0] ? 300 : 30, &how)))
                { fail("connect", r); break; }
            connected(q, how);
            break;
        }
        /* a Connect click, quickest first: NIBLINK awake at this rate, the Kermit server running;
           then at once the prompt (the user starts the server: right-shift + right arrow) while
           nl_connect_any also takes NIBLINK at any rate (asleep: its beacon, every 8 s) */
        if ((r = nl_ping(hp, 0.3, &how)) == NL_ETIMEOUT) {
            int k = nl_kermit_probe(hp);
            if (k < 0)
                { fail("connect", k); break; }
            if (k == 1)
                kermit = 1, how = "Kermit server", r = NL_OK;
            else if ((k = nl_xserv_probe(hp)) < 0)
                { fail("connect", k); break; }
            else if (k == 1)
                kermit = 2, how = "XModem server", r = NL_OK;
            else                        /* the prompt at once: its wait takes NIBLINK's beacon too */
                r = NL_ETIMEOUT;
        }
        if (r == NL_ETIMEOUT) {
            SDL_LockMutex(W.mu);
            W.kprompt = 1;              /* the GUI asks for right-shift + right arrow */
            SDL_UnlockMutex(W.mu);
            setst(0, "no NIBLINK: start the server on the HP (right-shift + right arrow)");
            wake_ui();
            r = nl_connect_any(hp, 180, &kermit, &how);
            SDL_LockMutex(W.mu);
            W.kprompt = 0;
            SDL_UnlockMutex(W.mu);
            wake_ui();
        }
        if (r)
            { fail("connect", r); break; }
        if (!kermit) {
            connected(q, how);
            break;
        }
        kermit_go(q, kermit == 2);
        break;
    }
    case OP_KINSTALL:                   /* the user picked the port: install, then start */
        opname("install");
        SDL_LockMutex(W.mu);
        W.kask = 0;
        SDL_UnlockMutex(W.mu);
        {
            int xs = W.xserv;
            setst(0, "installing NIBLINK into port %ld (%s, 9600 baud) ...", q->level, xs ? "XModem" : "Kermit");
            wake_ui();
            if ((r = xs ? nl_xserv_install(hp, (int)q->level) : nl_kermit_install(hp, (int)q->level, q->to)))
                { fail("install", r); break; }
            kermit_up(q, 1, xs);
        }
        break;
    case OP_DISCONNECT:
        if (W.kermit && hp->fd >= 0)    /* the port dialog was canceled: the server ends */
            W.xserv ? nl_xserv_quit(hp) : nl_kermit_finish(hp);
        SDL_LockMutex(W.mu);
        W.kermit = W.xserv = W.kask = W.lost = 0;
        SDL_UnlockMutex(W.mu);
        W.dbs.live = 0;
        dbg_ended();
        nl_close(hp);
        SDL_LockMutex(W.mu);
        W.connected = 0;
        SDL_UnlockMutex(W.mu);
        setst(0, "disconnected");
        break;
    case OP_SLEEP:
    case OP_QUIT:
        opname(q->op == OP_SLEEP ? "sleep" : "quit server");
        if ((r = q->op == OP_SLEEP ? nl_sleep(hp) : nl_quit(hp))) {
            fail(W.opname, r);
            break;
        }
        SDL_LockMutex(W.mu);
        if (q->op == OP_SLEEP)
            W.asleep = 1;       /* stays connected: the next request wakes it (beacon) */
        else {
            nl_close(hp);       /* the server is gone */
            W.connected = 0;
        }
        SDL_UnlockMutex(W.mu);
        setst(0, q->op == OP_SLEEP ? "HP asleep (Z): the next command wakes it (<= 8 s)"
                                   : "server quit (Q)");
        break;
    case OP_BAUD:
        opname("rate");
        if ((r = nl_baud(hp, q->baud)))
            fail("rate", r);
        else {
            SDL_LockMutex(W.mu);
            W.rate = hp->rate;
            W.want_rate = q->baud;
            SDL_UnlockMutex(W.mu);
            setst(0, "rate %d", hp->rate);
        }
        break;
    case OP_STACK:
        if (!do_stack())
            setst(0, "stack: depth %ld", W.depth);
        break;
    case OP_VIEWS:                      /* the stack and the directory (or port) in one batch */
        if (!do_refresh(1, 0, 1, q->flags, NULL, 0, NULL)) {
            const hpport_t *p = W.port >= 0 ? hpport_find(&W.ports, W.port) : NULL;
            if (p)
                setst(0, "stack: depth %ld; port %d: %d objects", W.depth, p->num, p->n);
            else
                setst(0, "stack: depth %ld; directory: %d entries", W.depth, W.dir.n);
        }
        break;
    case OP_LIST:
        if (!do_list(q->flags)) {
            const hpport_t *p = W.port >= 0 ? hpport_find(&W.ports, W.port) : NULL;
            if (p)
                setst(0, "port %d: %d objects, %.1f s", p->num, p->n, (double)(SDL_GetTicks() - t0) / 1000);
            else
                setst(0, "directory: %d entries, %.1f s", W.dir.n, (double)(SDL_GetTicks() - t0) / 1000);
        }
        break;
    case OP_PORT:                       /* the PC's path only: no command to the HP */
        SDL_LockMutex(W.mu);
        W.port = (int)q->level;
        SDL_UnlockMutex(W.mu);
        if (!do_list(q->flags)) {
            const hpport_t *p = W.port >= 0 ? hpport_find(&W.ports, W.port) : NULL;
            if (p)
                setst(0, "port %d: %d objects", p->num, p->n);
            else
                setst(0, "directory: %d entries", W.dir.n);
        }
        break;
    case OP_CD:
        SDL_LockMutex(W.mu);
        W.port = -1;                    /* HOME / UPDIR from a port: out of it */
        SDL_UnlockMutex(W.mu);
        if (q->level == CD_UP && W.pathn == 0) {
            do_list(q->flags);
            break;
        }
        opname("directory");
        pb_t b;                         /* the CD, then PATH (when not known) and the list: one batch */
        b.n = 0;
        if (q->level == CD_ENTER && !q->idlen) {   /* HOME's hidden directory */
            pb_a(&b, a_home);
            pb_a(&b, a_sethidden);
            pb_a(&b, a_sysstop);
        } else if (q->level == CD_ENTER)
            b.n = id_body(q->id, q->idlen, 2, 0, b.p);     /* evaluating a directory's name enters it */
        else if (q->level == CD_TO)     /* a breadcrumb: UPDIR as often as needed */
            for (int i = q->to; i < W.pathn; i++)
                pb_a(&b, a_updir);
        else
            pb_a(&b, q->level == CD_UP ? a_updir : a_home);
        if (b.n > (long)sizeof b.p)
            { setst(1, "directory: too deep"); break; }
        static char oldv[WPATH_MAX][130];   /* the path as before: back if the CD fails */
        SDL_LockMutex(W.mu);
        int oldn = W.pathn;
        memcpy(oldv, W.pathv, sizeof oldv);
        if (q->level == CD_HOME)        /* the new path where the PC knows it, else read (PATH) */
            W.pathn = 0;
        else if (q->level == CD_TO && q->to < W.pathn)
            W.pathn = q->to;
        else if (q->level == CD_UP && W.pathn > 0)
            W.pathn--;
        else if (q->level == CD_ENTER && !q->idlen)
            W.pathn = 1, W.pathv[0][0] = 0;
        else if (q->level == CD_ENTER && W.pathn >= 0 && W.pathn < WPATH_MAX) {
            char *u = hp_to_utf8(q->id, q->idlen);
            snprintf(W.pathv[W.pathn++], sizeof W.pathv[0], "%s", u ? u : "?");
            free(u);
        } else
            W.pathn = -1;
        int newpath = W.pathn < 0, prerr;
        SDL_UnlockMutex(W.mu);
        r = do_refresh(0, newpath, 1, q->flags, b.p, b.n, &prerr);
        if (prerr) {
            SDL_LockMutex(W.mu);
            W.pathn = oldn;
            memcpy(W.pathv, oldv, sizeof oldv);
            SDL_UnlockMutex(W.mu);
            hpfail("directory", prerr);
            if (prerr == NL_EHP)
                unjunk(d0);
            break;
        }
        if (!r)
            setst(0, "directory: %d entries", W.dir.n);
        break;
    case OP_RCL:
    case OP_PURGE: {
        char *u = hp_to_utf8(q->id, q->idlen);
        const char *nm = u ? u : "?";
        opname(q->op == OP_RCL ? "recall" : "purge");
        W.hp.loud = q->op == OP_RCL;    /* the recalled object shows on the HP */
        uint8_t pre[5 * 6 + 4 + 4 * 128 + 6];   /* the action, then its view (stack / list): one batch */
        long npre = id_body(q->id, q->idlen, 1, q->op == OP_RCL ? a_rcl : 0, pre);
        if (q->op == OP_PURGE) {        /* ?PURGE_HERE passes a missing name silently (a stale listing):
                                           DUP SAFE@_HERE NOTcase SETNONEXTERR DROP ?PURGE_HERE */
            static const unsigned long ck[] = { 0x03188, 0x1853B, 0x619AD, 0x18C92, 0x03244, 0x1854F };
            for (size_t k = 0; k < sizeof ck / sizeof *ck; k++, npre += 5)
                nl_num_nibs(RA(ck[k]), pre + npre);
        }
        int prerr, rcl = q->op == OP_RCL;
        r = do_refresh(rcl, 0, !rcl, q->flags, pre, npre, &prerr);
        if (prerr) {
            hpfail(nm, prerr);
            if (prerr == NL_EHP)
                unjunk(d0);
            if (rcl)
                nl_draw(hp);
            do_refresh(rcl, 0, !rcl, q->flags, NULL, 0, NULL);
        } else if (!r)
            setst(0, rcl ? "%s recalled to level 1" : "%s purged", nm);
        free(u);
        break;
    }
    case OP_VGET: {                 /* RCL, get level 1, DROP */
        uint8_t *o;
        long n;
        struct stat st;
        opname("download");
        if (!q->over && !stat(q->path, &st)) {
            setst(1, "%s exists: rename or move it first", base(q->path));
            break;
        }
        if ((r = run_id_get(q->id, q->idlen, 1, a_rcl, &o, &n)) && n < 0) {
            hpfail("download", r);
            if (r == NL_EHP)
                unjunk(d0);
            break;
        }
        int r2 = nl_drop_later(hp, 1);
        if (r || r2) {
            if (!r)
                free(o);
            hpfail("download", r ? r : r2);
            do_stack();
            break;
        }
        r = nl_write_hpfile(q->path, o, n, hp->wmodel, hp->msg);
        free(o);
        if (r)
            fail(base(q->path), r);
        else
            setst(0, "saved as %s: %ld nibbles, %.1f s", base(q->path), n,
                  (double)(SDL_GetTicks() - t0) / 1000);
        break;
    }
    case OP_UPLOAD: {
        uint8_t *o;
        long n, sent = 0;
        opname("upload");
        if ((r = load_file(q->path, q->flags ? 1 : -1, &o, &n)))
            break;
        r = nl_upload(hp, o, n, 1, &sent);
        free(o);
        if (!r && lf_text && (r = compile_text())) {
            hpfail(base(q->path), r);
            if (r == NL_EHP)
                unjunk(d0);
            do_stack();
            break;
        }
        if (r) {
            fail("upload", r);
            break;
        }
        setst(0, "uploaded %s: %ld nibbles, %ld sent, %.1f s", base(q->path), n, sent,
              (double)(SDL_GetTicks() - t0) / 1000);
        W.hp.loud = 1;                  /* p alone doesn't redraw: the table's DROP does */
        do_stack();
        break;
    }
    case OP_RUN:
        opname(q->label);
        hp->loud = 1;                   /* the user's own action: the HP shows the result */
        if (!q->local && q->nprog >= 10 && (nl_nibs_num(q->prog) == 0x02D9D || nl_nibs_num(q->prog) == 0x02DCC)) {
            int prerr;                  /* the program and the views in one batch */
            uint8_t *wp = NULL;
            long wn = q->user ? user_wrap(q->prog, q->nprog, &wp) : -1;
            r = do_refresh(1, q->relist == 2, q->relist, q->flags, wp ? wp : q->prog, wp ? wn : q->nprog, &prerr);
            free(wp);
            if (prerr == NL_EHP) {      /* its error: the text, the screen, the views */
                setst(1, "%s: %s", q->label, hperrtext());
                nl_draw(hp);
            } else if (prerr)
                fail(q->label, prerr);
            else if (!r)
                setst(0, "%s", q->label);
            if (prerr)
                do_refresh(1, q->relist == 2, q->relist, q->flags, NULL, 0, NULL);
            break;
        }
        if ((r = nl_exec(hp, q->prog, q->nprog, 86400.0))) {      /* a user program: no time limit */
            if (r == NL_EHP)
                setst(1, "%s: %s", q->label, hperrtext());
            else
                fail(q->label, r);
        } else {
            setst(0, "%s", q->label);
            if (q->local && apply_local(q)) {   /* known effect: no re-read */
                if (q->relist == 2)
                    do_path();
                if (q->relist)
                    do_list(q->flags);
                break;
            }
        }
        do_refresh(1, q->relist == 2, q->relist, q->flags, NULL, 0, NULL);   /* after an error too */
        break;
    case OP_TIM: {                  /* level 1 run and timed on the HP; its results stay */
        double ms;
        opname("tim");
        hp->loud = 1;
        if ((r = nl_tim(hp, 86400.0, &ms))) {
            if (r == NL_EHP)
                setst(1, "tim: %s", hperrtext());
            else
                fail("tim", r);
        } else
            setst(0, "tim: %.2f ms", ms);
        do_refresh(1, 1, 2, q->flags, NULL, 0, NULL);   /* as EVAL: the directory may change */
        break;
    }
    case OP_COPY: {                 /* # level PICK DUPTYPECSTR? ?SKIP DO>STR, get it, DROP held */
        uint8_t prog[64], *o;
        long np = 0, n;
        opname("copy");
        long dep = depth_now();
        if (q->level < 1 || q->level > dep) {   /* PICK has no depth check */
            if (dep >= 0) setst(1, "copy: no level %ld", q->level);
            else fail("copy", NL_ERR);
            break;
        }
        nl_num_nibs(0x02911, prog + np); nl_num_nibs((unsigned long)q->level, prog + np + 5); np += 10;
        nl_num_nibs(0x032E2, prog + np); np += 5;          /* PICK */
        /* a string: its characters as they are (->STR would give C$ n for one with " in it) */
        nl_num_nibs(RA(0x62154), prog + np); np += 5;          /* DUPTYPECSTR? */
        nl_num_nibs(0x0712A, prog + np); np += 5;          /* ?SKIP */
        nl_num_nibs(RA(0x14088), prog + np); np += 5;          /* DO>STR (x->STR without its CK) */
        if ((r = nl_get_body(hp, prog, np, 1, 60.0, &o, &n)) && n < 0) {
            if (r == NL_EHP) setst(1, "copy: %s", hperrtext());
            else fail("copy", r);
            break;
        }
        int r2 = nl_drop_later(hp, 1);
        if (r || r2) { fail("copy", r ? r : r2); break; }
        if (n < 10 || nl_nibs_num(o) != 0x02A2C) { free(o); setst(1, "copy: not a string"); break; }
        long k = (n - 10) / 2;
        unsigned char *b = malloc((size_t)k + 1);
        for (long i = 0; b && i < k; i++)
            b[i] = (unsigned char)(o[10 + 2 * i] | o[11 + 2 * i] << 4);
        free(o);
        char *t = b ? hp_to_utf8(b, k) : NULL;
        free(b);
        SDL_LockMutex(W.mu);
        free(W.clip);
        W.clip = t;
        SDL_UnlockMutex(W.mu);
        setst(0, "level %ld copied (%ld characters)", q->level, k);
        break;
    }
    case OP_PASTE: {                /* the text as a string, then STR-> (like the command line) */
        long n = 10 + 2 * q->ndata;
        uint8_t *o = malloc((size_t)n);
        opname("paste");
        if (!o) { setst(1, "paste: no memory"); break; }
        nl_num_nibs(0x02A2C, o);
        uint8_t h[6];
        nl_num_nibs((unsigned long)(n - 5), h); memcpy(o + 5, h, 5);
        for (long i = 0; i < q->ndata; i++) {
            o[10 + 2 * i] = q->data[i] & 15;
            o[11 + 2 * i] = q->data[i] >> 4;
        }
        const char *what = q->to ? "command line" : "paste";
        SDL_LockMutex(W.mu);
        long d0 = W.depth;
        SDL_UnlockMutex(W.mu);
        uint8_t *pre = realloc(o, (size_t)n + 6);       /* "text" STR->, then the views: one batch */
        if (!pre) { free(o); setst(1, "paste: no memory"); break; }
        nl_num_nibs(RA(0x1CB26), pre + n);
        uint8_t *wp;
        long wn = user_wrap(pre, n + 5, &wp);
        free(pre);
        if (wn < 0) { setst(1, "paste: no memory"); break; }
        hp->loud = 1;
        int prerr;
        r = do_refresh(1, 0, 0, 0, wp, wn, &prerr);     /* STR-> runs the text: no time limit */
        free(wp);
        if (prerr) {
            r = prerr;
            do_stack();
            int syn = r == NL_EHP && W.hp.hperr == 0x106;   /* Invalid Syntax: nothing ran */
            if (r != NL_EHP)
                fail(what, r);
            else if (q->to && syn) {    /* the command line: the string goes, the text comes back */
                char t[200];
                snprintf(t, sizeof t, "%s", hperrtext());
                SDL_LockMutex(W.mu);
                int str = d0 >= 0 && W.depth == d0 + 1 && W.stack[0].prolog == 0x02A2C;
                SDL_UnlockMutex(W.mu);
                if (str) {              /* the string: dropped, the view without it */
                    nl_drop_later(hp, 1);
                    do_stack();
                }
                SDL_LockMutex(W.mu);
                W.cmd_back = 1;
                SDL_UnlockMutex(W.mu);
                setst(1, "command line: %s", t);
            } else if (r == NL_EHP) {
                setst(1, q->to ? "command line: %s" : syn ? "paste: %s (the text stays as a string)" : "paste: %s",
                      hperrtext());        /* (Invalid Syntax: nothing ran; else the text ran up to the error) */
                nl_draw(hp);
            }
        } else if (r)
            fail(what, r);
        else if (q->to)
            setst(0, "command line: %ld characters run", q->ndata);
        else
            setst(0, "pasted %ld characters", q->ndata);
        break;
    }
    case OP_VPUT: {                 /* a PC file into the current directory: upload, ' name STO */
        uint8_t *o;
        long n;
        unsigned char id[64];
        opname("upload");
        if (load_file(q->path, -1, &o, &n))
            break;
        if (!lf_text) {                 /* ' obj ' name STO, then the list: one batch */
            int idl = file_id(q->path, id), prerr;
            uint8_t *pre = malloc((size_t)n + 5 * 6 + 4 + 4 * 64 + 6);
            if (!pre) { free(o); setst(1, "upload: no memory"); break; }
            nl_num_nibs(0x06E97, pre);  /* ' : the object as it is (a program isn't run) */
            memcpy(pre + 5, o, (size_t)n);
            long np = 5 + n + id_body(id, idl, 1, a_sto, pre + 5 + n);
            free(o);
            r = do_refresh(0, 0, 1, q->flags, pre, np, &prerr);
            free(pre);
            if (prerr) {
                hpfail(base(q->path), prerr);
                if (prerr == NL_EHP)
                    unjunk(d0);
                do_refresh(1, 0, 1, q->flags, NULL, 0, NULL);
            } else if (!r)
                setst(0, "%s stored in the directory, %.1f s", base(q->path), (double)(SDL_GetTicks() - t0) / 1000);
            break;
        }
        r = nl_upload(hp, o, n, 1, NULL);
        free(o);
        if (!r)
            r = compile_text();
        if (!r)
            r = run_id(id, file_id(q->path, id), 1, a_sto);
        if (r) {
            hpfail(base(q->path), r);
            if (r == NL_EHP)
                unjunk(d0);
            do_stack();
        } else
            setst(0, "%s stored in the directory, %.1f s", base(q->path), (double)(SDL_GetTicks() - t0) / 1000);
        do_list(q->flags);
        break;
    }
    case OP_PINST: {                /* a PC file into a port: P straight behind its EOS (port >= 1;
                                       libraries + nllib, other objects wrapped as backups here);
                                       port 0: nlinst / :0:name STO in main RAM */
        uint8_t *o, *b = NULL;
        long n;
        int k = (int)q->level, direct = 0;
        const char *why = NULL;
        opname("install");
        if (load_file(q->path, -1, &o, &n))
            break;
        if (lf_text) {                  /* (it would need compiling first: a directory takes it) */
            free(o);
            setst(1, "%s: a text file goes into a directory, not a port", base(q->path));
            break;
        }
        unsigned long pro = n >= 5 ? nl_nibs_num(o) : 0;
        unsigned char id[64];
        int l = file_id(q->path, id);
        if (k >= 1) {
            long need = n;
            int lid = -1;
            if (pro == 0x02B40 && n > 15) {
                int t = o[10] | o[11] << 4;
                long off = 12 + (t ? 2 * t + 2 : 0);
                if (off + 3 <= n)
                    lid = o[off] | o[off + 1] << 4 | o[off + 2] << 8;
            } else if (pro != 0x02B62)
                need = 10 + 4 + 2 * l + n + 10;
            SDL_LockMutex(W.mu);
            const hpport_t *p = W.ports_valid ? hpport_find(&W.ports, k) : NULL;
            if (NL_HAS(hp, NL_CAP_PARTS))       /* HP49G: the ROM's STO (room, flash) */
                ;
            else if (!p || !p->ram)
                why = "not a RAM port";
            else if (p->freen < need + 5)
                why = "no room";
            for (int i = 0; !why && lid >= 0 && i < W.ports.no; i++)
                if (W.ports.o[i].libnum == lid)
                    why = "this library number is in a port already: purge it first";
            if (!why && pro != 0x02B40) {       /* a backup: its name (the file's when wrapped) */
                unsigned char bn[256];
                int bl = l;
                memcpy(bn, id, (size_t)l);
                if (pro == 0x02B62 && n > 12) {
                    bl = o[10] | o[11] << 4;
                    for (int i = 0; i < bl && 13 + 2 * i < n; i++)
                        bn[i] = (unsigned char)(o[12 + 2 * i] | o[13 + 2 * i] << 4);
                }
                for (int i = 0; p && i < p->n && !why; i++) {
                    const hpent_t *e = &W.ports.o[p->first + i];
                    if (e->libnum < 0 && e->idlen == bl && !memcmp(e->id, bn, (size_t)bl))
                        why = "the name is in this port already";
                }
            }
            SDL_UnlockMutex(W.mu);
            direct = !why && !NL_HAS(hp, NL_CAP_PARTS);
        }
        if (why)
            r = -1;
        else if (direct && pro == 0x02B40)
            r = nl_install_p(hp, o, n, k, 1);
        else if (direct && pro == 0x02B62)
            r = nl_upload_port(hp, o, n, 1, k, NULL);
        else if (direct) {
            long nb;
            if (!(r = nl_backup(id, l, o, n, &b, &nb)))
                r = nl_upload_port(hp, b, nb, 1, k, NULL);
            else
                why = "not a variable name";
        } else if (pro == 0x02B62)
            r = bak_store(o, n, k);
        else if (pro == 0x02B40)
            r = nl_install(hp, o, n, k, 1);
        else if (!(r = nl_upload(hp, o, n, 1, NULL)))
            r = run_tagged(k, -1, id, l, a_sto);
        free(o);
        free(b);
        if (why)
            setst(1, "%s: port %d: %s", base(q->path), k, why);
        else if (r) {
            hpfail(base(q->path), r);
            do_stack();
        } else
            setst(0, "%s stored in port %d, %.1f s%s", base(q->path), k,
                  (double)(SDL_GetTicks() - t0) / 1000, direct ? " (direct)" : "");
        do_ports();
        break;
    }
    case OP_PGET: {                 /* a port object: :n:x RCL, then to the PC (get + DROP) or stays */
        uint8_t *o;
        long n;
        struct stat st;
        opname(q->path[0] ? "download" : "recall");
        if (q->path[0] && !q->over && !stat(q->path, &st)) {
            setst(1, "%s exists: rename or move it first", base(q->path));
            break;
        }
        if (q->path[0]) {               /* to the PC: straight from the port */
            r = port_direct(q, &o, &n, 0, NULL);
            if (r == NL_OK) {
                r = nl_write_hpfile(q->path, o, n, hp->wmodel, hp->msg);
                free(o);
                if (r)
                    fail(base(q->path), r);
                else
                    setst(0, "saved as %s: %ld nibbles, %.1f s (direct)", base(q->path), n,
                          (double)(SDL_GetTicks() - t0) / 1000);
                break;
            }
            if (r != PD_STALE) {
                hpfail("download", r);
                break;
            }
        }
        W.hp.loud = !q->path[0];        /* to the stack: the HP shows it */
        if ((r = run_tagged((int)q->level, q->libnum, q->id, q->idlen, a_rcl))) {
            hpfail("recall", r);
            if (r == NL_EHP)
                unjunk(d0);
            break;
        }
        if (!q->path[0]) {
            setst(0, "recalled from port %ld", q->level);
            do_stack();
            break;
        }
        r = nl_get(hp, 1, &o, &n);
        int r2 = nl_drop_later(hp, 1);
        if (r || r2) {
            if (!r)
                free(o);
            hpfail("download", r ? r : r2);
            do_stack();
            break;
        }
        r = nl_write_hpfile(q->path, o, n, hp->wmodel, hp->msg);
        free(o);
        if (r)
            fail(base(q->path), r);
        else
            setst(0, "saved as %s: %ld nibbles, %.1f s", base(q->path), n,
                  (double)(SDL_GetTicks() - t0) / 1000);
        break;
    }
    case OP_PMOVE: {                /* a port object into another port: nlcopy on the HP (+ purge) */
        long off = 0, size = -1, addr;
        unsigned prolog = 0;
        int k = (int)q->level, m = q->to, clash = 0, roomok = 0, part = k;
        uint8_t h[12];
        opname(q->move ? "move" : "copy");
        SDL_LockMutex(W.mu);
        const hpport_t *p = W.ports_valid ? hpport_find(&W.ports, k) : NULL;
        const hpport_t *pm = W.ports_valid ? hpport_find(&W.ports, m) : NULL;
        for (int i = 0; p && i < p->n; i++) {
            const hpent_t *e = &W.ports.o[p->first + i];
            if (q->libnum >= 0 ? e->libnum == q->libnum
                               : e->libnum < 0 && e->idlen == q->idlen && !memcmp(e->id, q->id, (size_t)q->idlen)) {
                size = e->size;
                prolog = e->prolog;
                part = e->part;
                off = e->off;
                break;
            }
        }
        for (int i = 0; pm && i < pm->n; i++) {     /* same library number / backup name there */
            const hpent_t *e = &W.ports.o[pm->first + i];
            if (q->libnum >= 0 ? e->libnum == q->libnum
                               : e->libnum < 0 && e->idlen == q->idlen && !memcmp(e->id, q->id, (size_t)q->idlen))
                clash = 1;
        }
        roomok = pm && pm->ram && pm->freen >= size + 5;
        SDL_UnlockMutex(W.mu);
        if (size < 10 || !pm) {
            setst(1, "the port listing is out of date: open the port again");
            do_ports();
            break;
        }
        if (clash) {
            setst(1, "port %d already holds %s", m, q->libnum >= 0 ? "this library number" : "this name");
            break;
        }
        if (NL_HAS(hp, NL_CAP_PARTS)) {    /* HP49G: the ROM's port RCL, STO, PURGE (room, flash);
                                              a library: purged first (one library number), then nlinst */
            pb_t b;
            int lib = q->libnum >= 0;
            pb_init(&b);
            b.n += tagged_body(k, q->libnum, q->id, q->idlen, a_rcl, b.p + b.n);
            if (q->move && lib)
                b.n += tagged_body(k, q->libnum, q->id, q->idlen, a_purge, b.p + b.n);
            if (!lib)
                b.n += tagged_body(m, -1, q->id, q->idlen, a_sto, b.p + b.n);
            if (q->move && !lib)
                b.n += tagged_body(k, -1, q->id, q->idlen, a_purge, b.p + b.n);
            if (!(r = pb_run(&b)) && lib)
                r = nl_install_top(hp, m);
            goto pm_fail;
        }
        if (!roomok) {
            setst(1, "port %d has no room for %ld nibbles", m, size);
            break;
        }
        if ((r = part_base(part, &addr)))
            goto pm_fail;
        addr += off;
        if ((r = nl_read_port(hp, addr, 12, part, h)))
            goto pm_fail;
        if (nl_nibs_num(h) != prolog || (long)nl_nibs_num(h + 5) + 5 != size) {
            setst(1, "the port listing is out of date: open the port again");
            do_ports();
            break;
        }
        if ((r = nl_copy_port(hp, addr, size, k, m)))
            goto pm_fail;
        if (q->move && q->libnum >= 0) {            /* library: purge (detaches), then in use there */
            int t = h[10] | h[11] << 4;
            if (!(r = nl_purge(hp, q->libnum)))
                r = nl_lib_use(hp, q->libnum, 12 + (t ? 2 * t + 2 : 0), m);
        } else if (q->move)
            r = run_tagged(k, -1, q->id, q->idlen, a_purge);
    pm_fail:
        if (r) {
            hpfail(q->move ? "move" : "copy", r);
            if (r == NL_EHP)
                unjunk(d0);
        } else
            setst(0, "%s port %d -> port %d: %ld nibbles, %.1f s", q->move ? "moved" : "copied", k, m,
                  size, (double)(SDL_GetTicks() - t0) / 1000);
        do_ports();
        break;
    }
    case OP_TREE: {                 /* HOME's whole tree, for the Move/Copy to ... picker */
        hplist_t l = { NULL, 0 };
        opname("tree");
        if ((r = hpdir_provider->list(hp, HPDIR_TREE | HPDIR_HOME | (q->flags & (HPDIR_HIDDEN | HPDIR_CRC)), &l))) {
            fail("tree", r);
            break;
        }
        SDL_LockMutex(W.mu);
        hpdir_free(&W.tree);
        W.tree = l;
        W.tree_valid = 1;
        SDL_UnlockMutex(W.mu);
        if ((!W.ports_valid || q->to) && !do_ports() && q->to && (q->flags & HPDIR_CRC))
            port_crcs();                /* (Restore: what is the same in a port stays) */
        setst(0, "%d entries in HOME's tree", l.n);
        break;
    }
    case OP_XFER: {                 /* one object into a directory or a port (Move/Copy to ...) */
        unsigned char id[128];
        int l = 0;
        char *u = NULL;
        pb_t b;
        opname(q->src == XS_PC ? "upload" : q->move ? "move" : "copy");
        /* 1. the object on level 1 */
        if (q->src == XS_PC) {
            uint8_t *o;
            long n;
            if (load_file(q->path, -1, &o, &n))
                break;
            l = file_id(q->path, id);
            r = nl_upload(hp, o, n, 1, NULL);
            free(o);
            if (!r && lf_text)
                r = compile_text();
        } else {
            l = q->idlen;
            memcpy(id, q->id, (size_t)l);
            r = q->src == XS_DIR ? run_id(id, l, 1, a_rcl)
                                 : run_tagged((int)q->level, -1, id, l, a_rcl);
        }
        u = hp_to_utf8(id, l);
        /* 2. stored in the target (an existing name purged first: Overwrite) */
        if (!r && q->tport >= 0) {
            pb_init(&b);
            if (q->over) {
                pb_tag(&b, q->tport, id, l);
                pb_a(&b, a_xpurge);
            }
            pb_tag(&b, q->tport, id, l);
            pb_a(&b, a_xsto);
            r = pb_run(&b);
        } else if (!r) {
            pb_init(&b);                /* :: xPATH SWAP {target} xEVAL ['n' purge] 'n' xSTO xEVAL ; */
            int hid = in_hidden();      /* PATH can't lead back into the hidden directory */
            if (!hid) {
                pb_a(&b, a_path);
                pb_a(&b, 0x03223);      /* SWAP */
            }
            pb_go(&b, (unsigned char (*)[128])q->tid, q->tidl, q->tn);
            if (q->over) {
                pb_a(&b, 0x06E97);
                pb_id(&b, id, l);
                pb_a(&b, q->over == 2 ? a_pgdir : a_purge);
            }
            pb_a(&b, 0x06E97);
            pb_id(&b, id, l);
            pb_a(&b, a_sto);
            if (hid) {                  /* back: the hidden directory (and below) as the PC knows it */
                unsigned char cid[WPATH_MAX][128], cl[WPATH_MAX];
                pb_go(&b, cid, cl, cur_ids(cid, cl));
            } else
                pb_a(&b, a_eval);       /* back: the saved PATH */
            r = pb_run(&b);
            if (r == NL_EHP) {          /* stopped in between: back to the directory in view */
                int e = W.hp.hperr;
                unjunk(d0);
                do_path();
                W.hp.hperr = e;
            }
        }
        /* 3. a move: the source goes */
        if (!r && q->move && q->src == XS_DIR)
            r = run_id(id, l, 1, q->isdir ? a_pgdir : a_purge);
        else if (!r && q->move && q->src == XS_PORT)
            r = run_tagged((int)q->level, -1, id, l, a_purge);
        if (r) {
            hpfail(u ? u : "?", r);
            if (r == NL_EHP)
                unjunk(d0);
        } else {
            char where[300];
            int k = 0;
            if (q->tport >= 0)
                snprintf(where, sizeof where, "port %d", q->tport);
            else {
                k = snprintf(where, sizeof where, "/");
                for (int i = 0; i < q->tn && k < (int)sizeof where - 2; i++) {
                    char *v = hp_to_utf8(q->tid[i], q->tidl[i]);
                    k += snprintf(where + k, sizeof where - (size_t)k, "%s%s", i ? "/" : "",
                                  !q->tidl[i] && !i ? "-" : v ? v : "?");     /* /- = hidden */
                    free(v);
                }
            }
            setst(0, "%s %s to %s, %.1f s", q->src == XS_PC ? "uploaded" : q->move ? "moved" : "copied",
                  u ? u : "?", where, (double)(SDL_GetTicks() - t0) / 1000);
        }
        free(u);
        SDL_LockMutex(W.mu);
        W.tree_valid = 0;
        SDL_UnlockMutex(W.mu);
        if (q->src == XS_PORT || q->tport >= 0)
            do_ports();
        do_list(q->flags);
        break;
    }
    case OP_PEEK:
        do_peek(q, d0);
        break;
    case OP_LIBCMDS:
        do_libcmds(q);
        break;
    case OP_BACKUP:
        do_backup(q);
        break;
    case OP_IBACKUP:
        do_ibackup(q);
        break;
    case OP_RESTORE:
        do_restore(q, d0);
        break;
    case OP_PLIST:                  /* the ports only (Backup dialog) */
        opname("ports");
        if (!do_ports())
            setst(0, "%d ports listed", W.ports.np);
        break;
    case OP_ORD: {                  /* :: { names } nlord ; (these first, the rest behind) */
        uint8_t *code, *o;
        long nc, n = 0, k = 0;
        opname("reorder");
        if ((r = nl_code(hp->wmodel, "nlord", -1, -1, &code, &nc, hp->msg))) {
            fail("reorder", r);
            break;
        }
        for (long i = 0; i < q->ndata; i += 1 + q->data[i], k++)
            ;
        if (!(o = malloc((size_t)(25 + nc + 7 * k + 2 * q->ndata)))) {
            free(code);
            fail("reorder", NL_ENOMEM);
            break;
        }
        nl_num_nibs(0x02D9D, o);
        nl_num_nibs(0x02A74, o + 5);
        n = 10;
        for (long i = 0; i < q->ndata; i += 1 + q->data[i]) {
            int l = q->data[i];
            nl_num_nibs(0x02E48, o + n);
            n += 5;
            o[n++] = (uint8_t)(l & 15);
            o[n++] = (uint8_t)(l >> 4);
            for (int j = 0; j < l; j++) {
                o[n++] = q->data[i + 1 + j] & 15;
                o[n++] = q->data[i + 1 + j] >> 4;
            }
        }
        nl_num_nibs(0x0312B, o + n);
        n += 5;
        memcpy(o + n, code, (size_t)nc);
        n += nc;
        nl_num_nibs(0x0312B, o + n);
        n += 5;
        free(code);
        r = nl_exec(hp, o, n, 120.0);
        free(o);
        if (r) {
            hpfail("reorder", r);
            if (r == NL_EHP)
                unjunk(d0);
        } else
            setst(0, "reordered (%ld names sent), %.1f s", k, (double)(SDL_GetTicks() - t0) / 1000);
        do_list(q->flags);
        break;
    }
    case OP_REN: {                  /* :: ' new ' old nlren ; (in place, keeps its position) */
        uint8_t *code, *o;
        long nc, n = 0;
        char *u = hp_to_utf8(q->id, q->idlen), *v = hp_to_utf8(q->data, q->ndata);
        opname("rename");
        if ((r = nl_code(hp->wmodel, "nlren", -1, -1, &code, &nc, hp->msg))) {
            fail("rename", r);
        } else if (!(o = malloc((size_t)(35 + nc + 2 * (q->ndata + q->idlen))))) {   /* :: 2 x (' id) code ; +1 */
            free(code);
            fail("rename", NL_ENOMEM);
        } else {
            const unsigned char *id[2] = { q->data, q->id };
            long l[2] = { q->ndata, q->idlen };
            nl_num_nibs(0x02D9D, o);
            n = 5;
            for (int k = 0; k < 2; k++) {
                nl_num_nibs(0x06E97, o + n);        /* ' */
                nl_num_nibs(0x02E48, o + n + 5);
                n += 10;
                o[n++] = (uint8_t)(l[k] & 15);
                o[n++] = (uint8_t)(l[k] >> 4);
                for (long j = 0; j < l[k]; j++) {
                    o[n++] = id[k][j] & 15;
                    o[n++] = id[k][j] >> 4;
                }
            }
            memcpy(o + n, code, (size_t)nc);
            n += nc;
            nl_num_nibs(0x0312B, o + n);
            n += 5;
            free(code);
            r = nl_exec(hp, o, n, 60.0);
            free(o);
            if (r) {
                hpfail(u ? u : "rename", r);
                if (r == NL_EHP)
                    unjunk(d0);
            } else
                setst(0, "%s renamed to %s", u ? u : "?", v ? v : "?");
        }
        free(u);
        free(v);
        do_list(q->flags);
        break;
    }
    case OP_NLSWITCH:                   /* a GX: full <-> light (HP menu) */
        opname("switch NIBLINK");
        if (hp->wmodel != 'G')
            break;
        setst(0, "replacing NIBLINK by the %s one ...", hp->wlite ? "full" : "light");
        wake_ui();
        niblink_check(!hp->wlite, 1);
        break;
    case OP_CLOCK: {                /* :: %time xSETTIME # 2A TestSysFlag ITE %dmy %mdy xSETDATE ; */
        uint8_t o[5 * 8 + 3 * 21 + 1];  /* 8 words, 3 reals (+1: nl_num_nibs writes 6) */
        long n = 0;
        struct timespec ts;
        struct tm tm;
        opname("clock");
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += CLOCK_LEAD_MS * 1000000L;     /* the HP takes it this much later */
        if (ts.tv_nsec >= 1000000000L)
            ts.tv_sec++, ts.tv_nsec -= 1000000000L;
        localtime_r(&ts.tv_sec, &tm);
        long long hms = tm.tm_hour * 1000000LL + tm.tm_min * 10000 + tm.tm_sec * 100 + ts.tv_nsec / 10000000L,
                  y = tm.tm_year + 1900, dmy = tm.tm_mday * 1000000LL + (tm.tm_mon + 1) * 10000 + y,
                  mdy = (tm.tm_mon + 1) * 1000000LL + tm.tm_mday * 10000 + y;
        nl_num_nibs(0x02D9D, o);
        n = 5;
        nl_real_scaled(hms, 6, o + n);              /* HH.MMSSss */
        n += 21;
        nl_num_nibs(RA(0x0CD53), o + n);                /* SETTOD* (xSETTIME's real branch) */
        nl_num_nibs(0x02911, o + n + 5);            /* # 2A: flag -42 set = DD.MMYYYY */
        nl_num_nibs(0x0002A, o + n + 10);
        nl_num_nibs(RA(0x53784), o + n + 15);           /* TestSysFlag */
        nl_num_nibs(RA(0x61AD8), o + n + 20);           /* ITE */
        n += 25;
        nl_real_scaled(dmy, 6, o + n);
        n += 21;
        nl_real_scaled(mdy, 6, o + n);
        n += 21;
        nl_num_nibs(RA(0x0CD2B), o + n);                /* SETDATE* (xSETDATE's real branch) */
        nl_num_nibs(0x0312B, o + n + 5);
        n += 10;
        if ((r = nl_exec(hp, o, n, 20.0))) {
            hpfail("clock", r);
            if (r == NL_EHP)
                unjunk(d0);
        } else
            setst(0, "HP clock set to %04lld-%02d-%02d %02d:%02d:%02d", y, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
        break;
    }
    case OP_PRINT: {                /* listen for the HP's prints (ON+1, flag -34: 82240B data at 9600) */
        nl_prt_t p;
        uint8_t b[256], g[20 + 64 * 34];
        double last = 0;
        opname("capture");
        if (W.connected) {              /* NLSRV holds the HP: quit it, the port stays for listening */
            nl_quit(hp);
            SDL_LockMutex(W.mu);
            W.connected = 0;
            SDL_UnlockMutex(W.mu);
        }
        if (hp->fd > 0)
            nl_close(hp);
        if ((r = nl_open(hp, q->dev, 9600))) {
            fail("capture", r);
            break;
        }
        nl_prt_init(&p);
        SDL_LockMutex(W.mu);
        W.cap_listen = 1;
        SDL_UnlockMutex(W.mu);
        setst(0, "waiting for a print: ON+1 on the HP (flag -34 set: printing over the wire)");
        wake_ui();
        while (!hp->cancel) {
            int k = nl_raw_read(hp, b, sizeof b, 200);
            if (k < 0) {
                setst(1, "capture: the serial line failed");
                break;
            }
            double t = (double)SDL_GetTicks() / 1000;
            if (k == 0) {
                if (p.band && t - last > 20)    /* a print that never ended: the next one starts new */
                    nl_prt_init(&p);
                continue;
            }
            last = t;
            for (int i = 0; i < k; i++) {
                if (!nl_prt_feed(&p, b[i]))
                    continue;
                long n = nl_grob_obj(131, 64, p.g, g);
                uint8_t *c = malloc((size_t)n);
                SDL_LockMutex(W.mu);
                if (c) {
                    memcpy(c, g, (size_t)n);
                    free(W.cap);
                    W.cap = c, W.ncap = n;
                }
                W.cap_bands = p.band;
                W.cap_seq++;
                snprintf(W.cap_src, sizeof W.cap_src, "print");
                SDL_UnlockMutex(W.mu);
                if (p.band == 8) {
                    setst(0, "screen received; the next print replaces it (Cancel or closing the window stops)");
                    nl_prt_init(&p);
                } else
                    setst(0, "receiving the print: band %d of 8", p.band);
                wake_ui();
            }
        }
        nl_close(hp);
        SDL_LockMutex(W.mu);
        W.cap_listen = 0;
        SDL_UnlockMutex(W.mu);
        if (hp->cancel)
            setst(0, "capture: stopped listening (start NLSRV on the HP, then Connect)");
        break;
    }
    case OP_MEM:
        do_mem(q);
        break;
    case OP_SCREEN:
        do_screen();
        break;
    case OP_PICT: {                 /* :: xPICT xRCL ; then get level 1, DROP */
        static const uint8_t prog[] = { 0x6, 0x3, 0x4, 0xE, 0x1, 0x0, 0x4, 0xB, 0x0, 0x2 };   /* #1E436 #20B40 */
        uint8_t *o;
        long n;
        opname("PICT");
        if ((r = nl_get_body(hp, prog, sizeof prog, 1, 30.0, &o, &n)) && n < 0) {
            hpfail("PICT", r);
            if (r == NL_EHP)
                unjunk(d0);
            break;
        }
        int r2 = nl_drop_later(hp, 1);
        if (r || r2) {
            fail("PICT", r ? r : r2);
            if (!r)
                free(o);
            break;
        }
        SDL_LockMutex(W.mu);
        free(W.cap);
        W.cap = o, W.ncap = n;
        W.cap_bands = 8;
        W.cap_seq++;
        snprintf(W.cap_src, sizeof W.cap_src, "PICT");
        SDL_UnlockMutex(W.mu);
        setst(0, "PICT read (%ld nibbles)", n);
        break;
    }
    case OP_TGET: {                 /* the flags, then ' id XEQRCL | # level PICK  DECOMP$ get, DROP held */
        uint8_t p[300], fl[16], *o = NULL;
        long np, n;
        char *nm = q->idlen ? hp_to_utf8(q->id, q->idlen) : NULL;
        opname("download as text");
        np = 0;
        if ((r = nl_read(hp, nl_ram(hp, 0x80843), 16, fl))) {  /* system flags: -17 -18 angle, -51 radix */
            fail("download as text", r);
            free(nm);
            break;
        }
        if (q->idlen) {
            nl_num_nibs(0x06E97, p + np);       /* ' id XEQRCL */
            nl_num_nibs(0x02E48, p + np + 5);
            np += 10;
            p[np++] = (uint8_t)(q->idlen & 15);
            p[np++] = (uint8_t)(q->idlen >> 4);
            for (int i = 0; i < q->idlen; i++)
                p[np++] = q->id[i] & 15, p[np++] = q->id[i] >> 4;
            nl_num_nibs(RA(0x20B81), p + np);
        } else {
            long dep = depth_now();
            if (q->level < 1 || q->level > dep) {   /* PICK: no depth check */
                if (dep >= 0) setst(1, "download as text: no level %ld", q->level);
                else fail("download as text", NL_ERR);
                free(nm);
                break;
            }
            nl_num_nibs(0x02911, p + np);       /* # level PICK */
            nl_num_nibs((unsigned long)q->level, p + np + 5);
            np += 10;
            nl_num_nibs(0x032E2, p + np);
        }
        nl_num_nibs(RA(0x15B13), p + np + 5);       /* DECOMP$: STD, the whole object */
        np += 10;
        if ((r = nl_get_body(hp, p, np, 1, 120.0, &o, &n)) && n < 0) {
            hpfail(nm ? nm : "text", r);
            if (r == NL_EHP)
                unjunk(d0);
            free(nm);
            break;
        }
        int r2 = nl_drop_later(hp, 1);
        if (r || r2 || n < 10 || nl_nibs_num(o) != 0x02A2C) {
            fail("download as text", r ? r : r2 ? r2 : NL_ERR);
            free(o);
            free(nm);
            break;
        }
        long k = (n - 10) / 2, m;
        unsigned char *t = malloc((size_t)k + 1), *e;
        for (long i = 0; t && i < k; i++)
            t[i] = (unsigned char)(o[10 + 2 * i] | o[11 + 2 * i] << 4);
        free(o);
        e = t ? hp_to_kermit(t, k, 3, &m) : NULL;
        free(t);
        FILE *f = e && (q->over || access(q->path, F_OK)) ? fopen(q->path, "wb") : NULL;
        if (!f) {
            setst(1, !e ? "download as text: out of memory" : "%s: %s", base(q->path),
                  access(q->path, F_OK) ? "cannot write" : "exists");
            free(e);
            free(nm);
            break;
        }
        fprintf(f, "%%%%HP: T(3)A(%c)F(%c);\r\n", fl[4] & 1 ? 'R' : fl[4] & 2 ? 'G' : 'D', fl[12] & 4 ? ',' : '.');
        fwrite(e, 1, (size_t)m, f);
        int bad = fclose(f) != 0;
        free(e);
        if (bad)
            setst(1, "%s: cannot write", base(q->path));
        else
            setst(0, "%s saved as text (%ld characters)", base(q->path), k);
        free(nm);
        break;
    }
    case OP_DOWNLOAD: {
        uint8_t *o;
        long n;
        struct stat st;
        opname("download");
        if (!q->over && !stat(q->path, &st)) {
            setst(1, "%s exists: choose another name", base(q->path));
            break;
        }
        if ((r = nl_get(hp, q->level, &o, &n))) {
            fail("download", r);
            break;
        }
        r = nl_write_hpfile(q->path, o, n, hp->wmodel, hp->msg);
        free(o);
        if (r)
            fail(base(q->path), r);
        else
            setst(0, "saved level %ld as %s: %ld nibbles, %.1f s", q->level, base(q->path), n,
                  (double)(SDL_GetTicks() - t0) / 1000);
        break;
    }
    }
}

/* idle: NLSRV's beacons "?" come every 8 s asleep (Z, or DEEP by itself 5 min after the last
   command), every 8 s awake (newer NIBLINK: counted once one was seen on this connection); none for
   BEACON_LOST ms -> NIBLINK is gone (ON on the HP, off, cable): disconnected.
   Called with W.mu held; returns with it held, 0 = nothing to do (wait for a request) */
#define NL_IDLE_MS 300000               /* NLSRV's nlIDLE: AWAKE without a command -> DEEP */
#define BEACON_LOST 12000               /* one beacon (8 s) + slack */
static Uint64 last_beacon;
static int beacon_watch(void)
{
    Uint64 t = SDL_GetTicks();
    if (!W.connected || W.dbs.live || W.cap_listen || nl_busy(&W.hp) || W.hp.fd < 0)
        return 0;
    /* since when it sends beacons: asleep or awake-beaconing at once, else from its DEEP on */
    Uint64 deep = W.asleep || awake_beacons ? W.last : W.last + NL_IDLE_MS;
    SDL_UnlockMutex(W.mu);
    int b = nl_beacon(&W.hp, 0.02);     /* (short: the line buffers a beacon; a request submitted
                                           meanwhile waits for it) */
    t = SDL_GetTicks();
    if (b > 0) {
        last_beacon = t;
        if (!W.asleep && t < W.last + NL_IDLE_MS)
            awake_beacons = 1;
    }
    if (t < deep) {
        SDL_LockMutex(W.mu);
        return 0;
    }
    Uint64 since = last_beacon > deep ? last_beacon : deep;
    if (b >= 0 && t - since < BEACON_LOST) {
        SDL_LockMutex(W.mu);
        return 0;
    }
    W.dbs.live = 0;
    nl_close(&W.hp);
    SDL_LockMutex(W.mu);
    W.connected = 0;
    W.lost = 1;
    W.asleep = 0;
    W.kermit = W.xserv = W.kask = 0;
    SDL_UnlockMutex(W.mu);
    if (b < 0)
        setst(1, "the line failed while the HP slept: disconnected");
    else
        setst(1, "no beacon from the HP for %d s (NIBLINK quit, HP off, cable?): disconnected",
              BEACON_LOST / 1000);
    wake_ui();
    SDL_LockMutex(W.mu);
    return 0;
}

static int thread_main(void *arg)
{
    (void)arg;
    for (;;) {
        wreq_t q;
        SDL_LockMutex(W.mu);
        while (!W.qn && !W.quit && !beacon_watch() && !W.qn)   /* (a request submitted while
                                                                  beacon_watch listened: its signal is gone) */
            SDL_WaitConditionTimeout(W.cv, W.mu, 1000);
        if (W.quit) {
            SDL_UnlockMutex(W.mu);
            break;
        }
        q = W.q[W.qh];
        W.qh = (W.qh + 1) % WQ;
        W.qn--;
        W.hp.cancel = 0;        /* under mu: a Cancel from now on hits this request */
        W.cur = q.tk;
        SDL_UnlockMutex(W.mu);
        int was_late = nl_busy(&W.hp);
        long q0 = W.hp.st_req, o0 = W.hp.st_out, i0 = W.hp.st_in;
        Uint64 t0 = SDL_GetTicksNS();
        nl_tlog("op %d", q.op);
        run(&q);
        nl_tlog("op %d done", q.op);
        if (getenv("NL_OPLOG"))         /* tests: what a request cost */
            fprintf(stderr, "opstat: op=%d req=%ld out=%ld in=%ld ms=%.1f\n", q.op, W.hp.st_req - q0,
                    W.hp.st_out - o0, W.hp.st_in - i0, (double)(SDL_GetTicksNS() - t0) / 1e6);
        free(q.data);
        free(q.bp);
        free(q.ro);
        free(q.skip);
        if (W.hp.cancel) {              /* the refreshes after it were skipped */
            SDL_LockMutex(W.mu);
            W.stk_stale = W.dir_stale = 1;
            SDL_UnlockMutex(W.mu);
        } else if (was_late && !nl_busy(&W.hp) && W.connected) {
            /* a canceled program ended meanwhile: it may have changed stack, path, variables */
            int had_list = q.op == OP_LIST || q.op == OP_CD || q.op == OP_PURGE || q.op == OP_PORT;
            pv_flush();
            do_refresh(1, 1, !had_list, last_flags, NULL, 0, NULL);
        }
        SDL_LockMutex(W.mu);
        int idle = !W.qn && W.connected;
        SDL_UnlockMutex(W.mu);
        if (idle && W.hp.drops && !W.hp.cancel)  /* nothing queued: the held drops now (the HP may */
            nl_flush(&W.hp), nl_tlog("flushed");  /*   sleep, ON leaves NLSRV) */
        W.last = SDL_GetTicks();
        SDL_LockMutex(W.mu);
        W.busy = W.qn > 0;
        W.total = 0;
        W.tkdone = q.tk > W.dropto ? q.tk : W.dropto;  /* (the queue holds only later ones) */
        W.cur = 0;
        SDL_UnlockMutex(W.mu);
        wake_ui();
    }
    nl_close(&W.hp);
    return 0;
}

void w_start(void)
{
    W.mu = SDL_CreateMutex();
    W.cv = SDL_CreateCondition();
    W.wake_event = SDL_RegisterEvents(1);
    W.depth = -1;
    W.pathn = -1;
    W.port = -1;
    W.hp.fd = -1;
    W.hp.progress = progress;
    snprintf(W.status, sizeof W.status, "not connected");
    W.th = SDL_CreateThread(thread_main, "hp", NULL);
}

void w_stop(void)
{
    SDL_LockMutex(W.mu);
    W.quit = 1;
    W.hp.cancel = 1;
    SDL_SignalCondition(W.cv);
    SDL_UnlockMutex(W.mu);
    SDL_WaitThread(W.th, NULL);
    hpdir_free(&W.dir);
    hpports_free(&W.ports);
    pv_flush();
    free(W.pv.nibs);
    W.pv.nibs = NULL;
}

long w_submit_tk(const wreq_t *r)
{
    long rc = -1;
    SDL_LockMutex(W.mu);
    if (r->op == OP_PEEK) {             /* a new preview replaces the queued ones (arrow keys) */
        int k = 0;
        for (int i = 0; i < W.qn; i++) {
            wreq_t *e = &W.q[(W.qh + i) % WQ];
            if (e->op != OP_PEEK)
                W.q[(W.qh + k++) % WQ] = *e;
        }
        W.qn = k;
    }
    if (W.qn < WQ) {
        W.q[(W.qh + W.qn) % WQ] = *r;
        W.q[(W.qh + W.qn) % WQ].tk = rc = ++W.ntk;
        W.qn++;
        W.busy = 1;
        SDL_SignalCondition(W.cv);
    }
    SDL_UnlockMutex(W.mu);
    return rc;
}

int w_submit(const wreq_t *r)
{
    return w_submit_tk(r) < 0 ? -1 : 0;
}

int w_done(long tk)
{
    SDL_LockMutex(W.mu);
    int d = tk <= W.tkdone || (tk > W.cur && tk <= W.dropto);
    SDL_UnlockMutex(W.mu);
    return d;
}

void w_cancel(void)
{
    SDL_LockMutex(W.mu);
    W.qn = 0;
    W.hp.cancel = 1;
    W.dropto = W.ntk;           /* the queued ones; the running one (cur) ends by itself */
    SDL_UnlockMutex(W.mu);
}

int w_busy(void)
{
    SDL_LockMutex(W.mu);
    int b = W.busy;
    SDL_UnlockMutex(W.mu);
    return b;
}
