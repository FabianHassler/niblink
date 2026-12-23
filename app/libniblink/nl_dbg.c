/* nl_dbg.c: remote debugger, PC side (port of srv/nldbg.py). The engine (srv/obj/nldbg.a) keeps
 * the HP frozen and runs what the PC puts into its buffer: ordinary instructions + D0=(5) block
 * + GOVLNG dbSave (D0 computed here), or GOVLNG target with dbCatch pushed on the loaded RSTK (a
 * call or the rest of a routine at full speed), or RPL up to a marker (GOVLNG dbMark). Only
 * dbCatch borrows an RSTK level, the one its RTN freed. Everything that touches PC or RSTK is
 * emulated here on the model d->r; valid code keeps <= 8 levels, <= 6 with interrupts on. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "niblink.h"
#include "nl_int.h"

/* register block (nibble offsets, srv/obj/nldbg.a) */
enum { O_R0 = 0, O_ST = 80, O_D1 = 84, O_A = 89, O_B = 105, O_D = 121, O_RS = 137, O_C = 177,
       O_D0 = 193, O_PC = 198, O_P = 203, O_CY = 204, O_MD = 205, O_HS = 206, O_XB = 223,
       O_CTX = 271 };   /* O_CTX: the entry D1 B D D0 Abort restores */
#define AINRTN 0x0115A
#define CINRTN 0x01160
#define M20 0xFFFFFUL
#define ROM(d, gx) ((unsigned long)nl_rom((d)->hp, (long)(gx)))  /* a GX ROM entry on the model (NL_NOROM: none) */
/* a GX RAM cell on the connected model (nl_model.c); its =RAMSTART */
#define RAMC(d, gx) ((unsigned long)nl_ram((d)->hp, (gx)))
#define RAM0(d) ((unsigned long)NL_RAM0((d)->hp))
#define CATCH_MARK 2    /* nldbg.a: dbMark - dbCatch */
#define CATCH_SAVE 12   /* dbSave - dbCatch */
#define HELLO_CATCH 1636        /* dbPx - dbCatch (the hello sends dbPx; checked at the start) */
#define HELLO_BASE 7    /* dbB - dbPx */
#define HOOKP(d) (((unsigned long)(d)->catchp - 4) & 0xFFFFFUL)   /* dbHook: RTN, NOP4 for a Go */
#define STUBP(d, i) (((unsigned long)(d)->catchp - 14 - (10 * NL_DBG_HOOKN + 1) + 10UL * (unsigned)(i)) & 0xFFFFFUL)
                        /* nldbg.a dbHk: hook i's stub (RSTK=C  C=PC  GOTO dbStb), dbStb = dbCatch - 14 */
#define VEC(d) (NL_MODEL((d)->hp)->id == 'S' ? 0x70520UL : 0x806A0UL)   /* =nlHOOK: Jazz DB's RAM vector */
#define DB_END 807      /* the engine's end - dbB (dbDATN + the shadow, BSS to its end) */

static int err(nl_dbg_t *d, int code, const char *m)
{
    snprintf(d->hp->msg, NL_MSGLEN, "%s", m);
    return code;
}

/* an RPL error number as text: the common ones by name, else "#n" (hex, as the HP numbers them) */
static const char *err_name(unsigned long e)
{
    static const struct { unsigned long n; const char *t; } tab[] = {
        { 0x001, "Insufficient Memory" }, { 0x009, "Object In Use" }, { 0x106, "Invalid Syntax" },
        { 0x201, "Too Few Arguments" }, { 0x202, "Bad Argument Type" }, { 0x203, "Bad Argument Value" },
        { 0x204, "Undefined Name" }, { 0x304, "Undefined Result" }, { 0x305, "Infinite Result" },
        { 0x501, "Invalid Dimension" },
    };
    static char b[48];
    for (size_t i = 0; i < sizeof tab / sizeof *tab; i++)
        if (tab[i].n == e)
            return snprintf(b, sizeof b, "%s (#%lX)", tab[i].t, e), b;
    return snprintf(b, sizeof b, "error #%lX", e), b;
}

static uint64_t get(const uint8_t *b, int o, int k)
{
    uint64_t v = 0;
    while (k--)
        v = v << 4 | b[o + k];
    return v;
}
static void put(uint8_t *b, int o, int k, uint64_t v)
{
    for (int i = 0; i < k; i++, v >>= 4)
        b[o + i] = (uint8_t)(v & 15);
}

/* caught: a dbCatch (or the entry): the debuggee's C.A is RSTK level 1, its D0 the block's C.A */
static void unpack(nl_regs_t *r, const uint8_t *b, int caught)
{
    for (int i = 0; i < 5; i++)
        r->r[i] = get(b, O_R0 + 16 * i, 16);
    r->st = (unsigned)get(b, O_ST, 4);
    r->d1 = (unsigned long)get(b, O_D1, 5);
    r->a = get(b, O_A, 16);
    r->b = get(b, O_B, 16);
    r->d = get(b, O_D, 16);
    for (int k = 1; k <= 8; k++)
        r->rstk[k - 1] = (unsigned long)get(b, O_RS + 5 * (8 - k), 5);
    r->c = get(b, O_C, 16);
    r->d0 = (unsigned long)get(b, O_D0, 5);
    r->pc = (unsigned long)get(b, O_PC, 5);
    r->p = b[O_P];
    r->cy = b[O_CY] & 1;
    r->dec = !b[O_MD];                  /* (0 = DEC, A = HEX) */
    r->hst = b[O_HS];
    if (caught) {
        r->d0 = (unsigned long)(r->c & M20);
        r->c = (r->c & ~(uint64_t)M20) | r->rstk[0];
        memmove(r->rstk, r->rstk + 1, 7 * sizeof *r->rstk);
        r->rstk[7] = 0;
    }
}
static void pack(const nl_regs_t *r, uint8_t *b)
{
    memset(b, 0, NL_DBG_BLKN);
    for (int i = 0; i < 5; i++)
        put(b, O_R0 + 16 * i, 16, r->r[i]);
    put(b, O_ST, 4, r->st);
    put(b, O_D1, 5, r->d1);
    put(b, O_A, 16, r->a);
    put(b, O_B, 16, r->b);
    put(b, O_D, 16, r->d);
    for (int k = 1; k <= 8; k++)
        put(b, O_RS + 5 * (8 - k), 5, r->rstk[k - 1]);
    put(b, O_C, 16, r->c);
    put(b, O_D0, 5, r->d0);
    put(b, O_PC, 5, r->pc);
    b[O_P] = (uint8_t)(r->p & 15);
    b[O_CY] = (uint8_t)(r->cy & 1);
    b[O_MD] = (uint8_t)(r->dec & 1 ? 0 : 10);
    b[O_HS] = (uint8_t)(r->hst & 15);
}

/* the debuggee's own RSTK levels: the deepest nonzero level minus the leftovers below them (d->rjunk,
   clamped: the user may have edited the RSTK) */
static int rown(nl_dbg_t *d)
{
    int n = 8;
    while (n && !d->r.rstk[n - 1])
        n--;
    if (d->rjunk > n)
        d->rjunk = n;
    return n - d->rjunk;
}
static void push(nl_dbg_t *d, unsigned long a)
{
    nl_regs_t *r = &d->r;
    int own = rown(d) + 1;
    if (own + d->rjunk > 8)
        d->rjunk = 8 - own;             /* the deepest leftover drops out */
    memmove(r->rstk + 1, r->rstk, 7 * sizeof *r->rstk);
    r->rstk[0] = a & M20;
}
static unsigned long pop(nl_dbg_t *d)
{
    nl_regs_t *r = &d->r;
    unsigned long a = r->rstk[0];
    if (!rown(d) && d->rjunk) {
        d->rjunk--;                     /* a leftover taken (maybe passed on by earlier code) */
        d->jtaken++;
        d->jlast = a;
    }
    memmove(r->rstk, r->rstk + 1, 7 * sizeof *r->rstk);
    r->rstk[7] = 0;
    return a;
}
static uint64_t seta(uint64_t reg, unsigned long v)
{
    return (reg & ~(uint64_t)M20) | (v & M20);
}

/* ---- wire ---- */
static int dbg_read_raw(void *dv, long addr, long n, uint8_t *out);

/* ROM that stays the same for the session: below RAM0, on the HP49G not in view 2 (#40000-#7FFFF:
   the flash bank there changes) */
static int rom_fixed(const nl_dbg_t *d, unsigned long a, unsigned long n)
{
    return a + n <= RAM0(d) && (NL_MODEL(d->hp)->id != '9' || a + n <= 0x40000UL);
}

/* the read cache: code ran (RAM may have changed), ROM entries stay */
static void rc_ram_gone(nl_dbg_t *d)
{
    int k = 0;
    for (int i = 0; i < d->rcn; i++)
        if (d->rc[i].rom)
            d->rc[k++] = d->rc[i];
    d->rcn = k;
    d->rcnext = k % 12;
}

/* keeprc 2 (interrupts on): only the system RAM page the interrupt handler writes is gone */
static void rc_sys_gone(nl_dbg_t *d)
{
    int k = 0;
    for (int i = 0; i < d->rcn; i++)
        if (d->rc[i].a >= RAM0(d) + 0x1000 || d->rc[i].a + (unsigned long)d->rc[i].n <= RAM0(d))
            d->rc[k++] = d->rc[i];
    d->rcn = k;
    d->rcnext = k % 12;
}

/* uncached: a system cell read once (a cached 64-nibble block of system RAM would go stale) */
int nl_dbg_read_nc(nl_dbg_t *d, long addr, long n, uint8_t *out)
{
    if (!d->live)
        return err(d, NL_ERR, "no debug session");
    return dbg_read_raw(d, addr, n, out);
}

int nl_dbg_read(nl_dbg_t *d, long addr, long n, uint8_t *out)
{
    if (!d->live)
        return err(d, NL_ERR, "no debug session");
    unsigned long a = (unsigned long)addr;
    if (d->cn && a >= d->ca && a + (unsigned long)n <= d->ca + (unsigned long)d->cn) {
        memcpy(out, d->cache + (a - d->ca), (size_t)n);
        return NL_OK;
    }
    for (int i = 0; i < d->rcn; i++)
        if (a >= d->rc[i].a && a + (unsigned long)n <= d->rc[i].a + (unsigned long)d->rc[i].n) {
            memcpy(out, d->rc[i].v + (a - d->rc[i].a), (size_t)n);
            return NL_OK;
        }
    if (nl__guarded(NL_MODEL(d->hp)->nguard, addr, n))
        return nl__read_guarded(NL_MODEL(d->hp)->nguard, dbg_read_raw, d, addr, n, out);
    long m = n < 64 && addr + 64 <= 0x100000 && !nl__guarded(NL_MODEL(d->hp)->nguard, addr, 64) ? 64 : n;  /* a small read: 64 */
    if (m > NL_DBG_CACHE)
        return dbg_read_raw(d, addr, n, out);
    int i = d->rcnext, r;
    if ((r = dbg_read_raw(d, addr, m, d->rc[i].v)))
        return r;
    d->rc[i].a = a, d->rc[i].n = (int)m, d->rc[i].rom = rom_fixed(d, a, (unsigned long)m);
    if (d->rcn < 12)
        d->rcn++;
    d->rcnext = (i + 1) % 12;
    memcpy(out, d->rc[i].v, (size_t)n);
    return NL_OK;
}

static int pw_over(const nl_dbg_t *d, long addr, long n);
static int pw_flush(nl_dbg_t *d);

static int dbg_read_raw(void *dv, long addr, long n, uint8_t *out)
{
    nl_dbg_t *d = dv;
    uint8_t p[12];
    int r;
    if (pw_over(d, addr, n) && (r = pw_flush(d)))   /* the HP must have them first */
        return r;
    nl_num_nibs((unsigned long)addr, p);
    nl_num_nibs((unsigned long)n, p + 6);
    if ((r = nl__frame(d->hp, 'R', p, 12)) || (r = nl__status(d->hp, 2.0)))
        return r;
    return nl__data(d->hp, n, out);
}

static int w_raw(nl_dbg_t *d, long addr, const uint8_t *data, long n)
{
    uint8_t *p = malloc((size_t)n + 12);
    int r;
    if (!p)
        return err(d, NL_ENOMEM, "out of memory");
    nl_num_nibs((unsigned long)addr, p);
    nl_num_nibs((unsigned long)n, p + 6);
    memcpy(p + 12, data, (size_t)n);
    r = nl__frame(d->hp, 'W', p, (size_t)n + 12);
    free(p);
    return r ? r : nl__status(d->hp, 2.0 + (double)n / 1000);
}

/* the nibble at a as the HP has it, when the PC knows it: the block, the buffer, a cached read */
static int known(const nl_dbg_t *d, unsigned long a, uint8_t *v)
{
    unsigned long b = a - (unsigned long)d->base;
    if (b < NL_DBG_BLKN)
        return *v = d->hb[b], 1;
    if (b - NL_DBG_BLKN < (unsigned long)d->xbn)
        return *v = d->xb[b - NL_DBG_BLKN], 1;
    if (d->cn && a - d->ca < (unsigned long)d->cn)
        return *v = d->cache[a - d->ca], 1;
    for (int k = 0; k < d->rcn; k++)
        if (a - d->rc[k].a < (unsigned long)d->rc[k].n)
            return *v = d->rc[k].v[a - d->rc[k].a], 1;
    return 0;
}

/* the held writes out: by address, neighbours closer than a W's cost (64 nibbles) whose gap the
 * PC knows as one W */
static int pw_flush(nl_dbg_t *d)
{
    uint8_t w[8 * 256 + 8 * 64];
    int r = NL_OK;
    while (d->npw && !r) {
        int i0 = 0;                             /* the lowest first */
        for (int i = 1; i < d->npw; i++)
            if (d->pw[i].a < d->pw[i0].a)
                i0 = i;
        long a = d->pw[i0].a, n = d->pw[i0].n;
        memcpy(w, d->pw[i0].v, (size_t)n);
        d->pw[i0] = d->pw[--d->npw];
        for (int more = 1; more;) {             /* the next one up, if the gap is known */
            more = 0;
            for (int i = 0; i < d->npw; i++) {
                long g = d->pw[i].a - (a + n), k;
                if (g < 0 || g > 64 || n + g + d->pw[i].n > (long)sizeof w)
                    continue;
                for (k = 0; k < g && known(d, (unsigned long)(a + n + k), w + n + k); k++)
                    ;
                if (k < g)
                    continue;
                memcpy(w + n + g, d->pw[i].v, (size_t)d->pw[i].n);
                n += g + d->pw[i].n;
                d->pw[i] = d->pw[--d->npw];
                more = 1;
                break;
            }
        }
        r = w_raw(d, a, w, n);
    }
    d->npw = 0;
    return r;
}

static int pw_over(const nl_dbg_t *d, long addr, long n)    /* a held write in [addr, addr+n) */
{
    for (int i = 0; i < d->npw; i++)
        if (d->pw[i].a < addr + n && addr < d->pw[i].a + d->pw[i].n)
            return 1;
    return 0;
}

/* a write held (pw) until the next X, G, A or an R over it */
static int wq(nl_dbg_t *d, long addr, const uint8_t *data, long n)
{
    int r = NL_OK;
    if (!d->live)
        return err(d, NL_ERR, "no debug session");
    int i;
    for (i = 0; i < d->npw; i++) {              /* onto a held one it touches */
        long a = d->pw[i].a < addr ? d->pw[i].a : addr;
        long e = d->pw[i].a + d->pw[i].n > addr + n ? d->pw[i].a + d->pw[i].n : addr + n;
        if (addr <= d->pw[i].a + d->pw[i].n && d->pw[i].a <= addr + n && e - a <= 256) {
            if (a < d->pw[i].a)
                memmove(d->pw[i].v + (d->pw[i].a - a), d->pw[i].v, (size_t)d->pw[i].n);
            memcpy(d->pw[i].v + (addr - a), data, (size_t)n);
            d->pw[i].a = a, d->pw[i].n = e - a;
            break;
        }
    }
    if (i == d->npw) {
        if (n > 256 || d->npw == 8)
            r = pw_flush(d);
        if (!r && n > 256)
            r = w_raw(d, addr, data, n);
        else if (!r) {
            d->pw[d->npw].a = addr, d->pw[d->npw].n = n;
            memcpy(d->pw[d->npw++].v, data, (size_t)n);
        }
    }
    if (r)
        return r;
    for (long i = 0; i < n; i++) {          /* the copies follow: the HP's block, the caches */
        long b = addr + i - d->base;
        unsigned long c = (unsigned long)(addr + i) - d->ca;
        if (b >= 0 && b < (long)sizeof d->hb)
            d->hb[b] = data[i];
        if (c < (unsigned long)d->cn)
            d->cache[c] = data[i];
        for (int k = 0; k < d->rcn; k++) {
            unsigned long e = (unsigned long)(addr + i) - d->rc[k].a;
            if (e < (unsigned long)d->rc[k].n)
                d->rc[k].v[e] = data[i];
        }
    }
    if (addr < d->base + NL_DBG_BLKN + 64 && addr + n > d->base + NL_DBG_BLKN)
        d->xbn = 0;                         /* over the buffer: xrun writes it again */
    if (addr + n <= d->base || addr >= d->base + O_XB + 64)
        d->memgen++;                        /* not the engine's own block or buffer */
    return NL_OK;
}

/* the user's edits: at once */
int nl_dbg_write(nl_dbg_t *d, long addr, const uint8_t *data, long n)
{
    int r = wq(d, addr, data, n);
    return r ? r : pw_flush(d);
}

/* the registers d->r to the HP: only the nibbles that differ from its block (PC: never read
 * there); ranges closer than a W's overhead go in one W */
static int sync(nl_dbg_t *d)
{
    uint8_t nb[NL_DBG_BLKN];
    int r;
    pack(&d->r, nb);
    memcpy(nb + O_D0, d->hb + O_D0, O_HS - O_D0);   /* D0 PC P CY mode: the trampoline's, not loaded */
    for (int i = 0; i < NL_DBG_BLKN; i++) {
        if (nb[i] == d->hb[i])
            continue;
        int last = i;
        for (int j = i + 1; j < NL_DBG_BLKN && j - last <= 22; j++)
            if (nb[j] != d->hb[j])
                last = j;
        if ((r = wq(d, d->base + i, nb + i, last - i + 1)))
            return r;
        i = last;
    }
    return NL_OK;
}

/* X's reply: the mask (10 nibbles, bit g: the block's 6 nibbles at 6g changed, g < XGROUPS), those
   groups, then the read */
#define XGROUPS 35
static uint64_t xmask(const uint8_t *m)
{
    uint64_t v = 0;
    for (int i = 0; i < 10; i++)
        v |= (uint64_t)(m[i] & 15) << 4 * i;
    return v & ((1ULL << XGROUPS) - 1);
}

static long xrest(const uint8_t *m, void *ud)
{
    uint64_t v = xmask(m);
    long k = 0;
    for (; v; v &= v - 1)
        k++;
    return 6 * k + *(long *)ud;
}

/* the 16 nibbles before the buffer: P= p, ?P# p / ?P= p GOYES +2 (sets CY), SETHEX / SETDEC,
   D0=(5) d0 (nldbg.a dbRun loads the block, then jumps here) */
static void tramp(const nl_regs_t *g, uint8_t *o)
{
    static const uint8_t t[11] = { 2, 0, 8, 8, 0, 2, 0, 0, 4, 1, 0xB };
    memcpy(o, t, sizeof t);
    o[1] = o[4] = (uint8_t)(g->p & 15);
    o[3] = (uint8_t)(8 + (g->cy & 1));
    o[8] = (uint8_t)(4 + (g->dec & 1));
    for (int i = 0; i < 5; i++)
        o[11 + i] = (uint8_t)(g->d0 >> (4 * i) & 15);
}

int nl_dbg_setregs(nl_dbg_t *d)
{
    int r = sync(d);
    return r ? r : pw_flush(d);
}

/* block + code into the buffer, X: the HP runs it until the catch; the new registers (PC stays) */
/* run the buffer code (n nibbles): the changed registers to the HP first, the trampoline and the
 * code, then X; the reply has the block and d->pre nibbles at next (cached: the next fetch) */
static int xrun(nl_dbg_t *d, const uint8_t *code, int n, unsigned long next)
{
    uint8_t p[12], b[10 + 6 * XGROUPS + NL_DBG_CACHE], x[16 + 48], blk[6 * XGROUPS];
    long pre = d->pre < 0 ? 0 : d->pre < 22 ? 22 : d->pre > NL_DBG_CACHE ? NL_DBG_CACHE : d->pre;
    int r, cmode = d->cmode;            /* (set by the code's builder: tosave, tomark) */
    int own = cmode == 2 ? 0 : rown(d) - !cmode;   /* the debuggee's levels after it: RPL none, dbSave
                                                      as now, dbCatch one less (its RTN popped it) */
    d->cmode = 0;
    d->cn = 0;                          /* the code may write anywhere */
    if (d->keeprc == 2)
        rc_sys_gone(d);
    else if (!d->keeprc)
        rc_ram_gone(d);
    d->keeprc = 0;
    tramp(&d->r, x);
    memcpy(x + 16, code, (size_t)n);
    if ((r = sync(d)))
        return r;
    if (d->xbn != 16 + n || memcmp(d->xb, x, (size_t)(16 + n))) {     /* the buffer as before: no W */
        if ((r = wq(d, d->base + NL_DBG_BLKN, x, 16 + n)))
            return r;
        memcpy(d->xb, x, (size_t)(16 + n));
        d->xbn = 16 + n;
    }
    nl_num_nibs(next & M20, p);
    nl_num_nibs((unsigned long)pre, p + 6);
    if ((r = pw_flush(d)) || (r = nl__frame(d->hp, 'X', p, 12)))
        return r;
    if ((r = nl__status(d->hp, 3600.0)) || (r = nl__datav(d->hp, 10, xrest, &pre, b, sizeof b))) {
        if (r == NL_EHP)            /* NLSRV's reply to the start: the debuggee raised an error at full speed,
                                       nldbgs trapped it (nlDBG purged): the session is over */
            d->live = 0;
        if (r == NL_ECANCEL || r == NL_ETIMEOUT) {
            d->live = 0;            /* the HP runs on in the debuggee: only ON can stop it */
            snprintf(d->hp->msg, NL_MSGLEN, "the HP still runs the debuggee: session lost (ON on the HP)");
        }
        return r;
    }
    uint64_t v = xmask(b);              /* the block: as the PC had it, the changed groups over it */
    const uint8_t *g = b + 10;
    memcpy(blk, d->hb, NL_DBG_BLKN);
    for (int i = 0; i < XGROUPS; i++)
        if (v >> i & 1)
            memcpy(blk + 6 * i, g, 6), g += 6;
    memcpy(d->hb, blk, NL_DBG_BLKN);
    d->ca = next & M20;
    d->cn = pre;
    memcpy(d->cache, g, (size_t)pre);
    unsigned long pc = d->r.pc;
    unpack(&d->r, d->hb, !cmode);
    d->r.pc = pc;
    d->rjunk = 0;                       /* the rest are leftovers (the HP's code may have left new ones) */
    int depth = rown(d);
    d->rjunk = depth > own ? depth - own : 0;
    if (cmode == 1)
        d->r.d0 = d->d0k & M20;
    else if (cmode == 2)
        d->r.d0 = (unsigned long)(d->r.c & M20);
    d->steps++;
    return NL_OK;
}

static int jump(uint8_t *o, int op, unsigned long a)      /* GOVLNG / GOSBVL a */
{
    o[0] = 8;
    o[1] = (uint8_t)op;
    for (int i = 0; i < 5; i++)
        o[2 + i] = (uint8_t)(a >> (4 * i) & 15);
    return 7;
}

/* a step's end: D0=(5) block + oC, GOVLNG dbSave (no RSTK level); d0 = D0 after the step, which
   the engine doesn't save. Run it at once (xrun takes d->cmode). */
static int tosave(nl_dbg_t *d, uint8_t *o, unsigned long d0)
{
    o[0] = 1, o[1] = 0xB;
    put(o, 2, 5, (uint64_t)(d->base + O_C) & M20);
    jump(o + 7, 0xD, (unsigned long)(d->catchp + CATCH_SAVE) & M20);
    d->cmode = 1;
    d->d0k = d0 & M20;
    return 14;
}

/* the end of our own code (C.A free): GOVLNG dbMark, D0 comes back in C.A (no RSTK level); the
   run that ends there sets d->cmode = 2 right before its xrun */
static int tomark(nl_dbg_t *d, uint8_t *o)
{
    return jump(o, 0xD, (unsigned long)(d->catchp + CATCH_MARK) & M20);
}

/* D0 after the plain instruction c, from the registers before it (all instructions that write D0:
   13x D0 forms, D0=D0+/-, D0=(2)/(4)/(5)) */
static int d0_from_reg(const uint8_t *c)        /* D0=A/C, AD0EX, CD0EX and their XS forms */
{
    return c[0] == 1 && c[1] == 3 && !(c[2] & 1);
}
static unsigned long d0_after(const uint8_t *c, unsigned long d0, uint64_t a, uint64_t cr)
{
    if (c[0] != 1)
        return d0;
    switch (c[1]) {
    case 3:
        if (c[2] & 1)
            return d0;                          /* (D1) */
        else {
            unsigned long s = (unsigned long)((c[2] & 4 ? cr : a) & M20);
            return c[2] & 8 ? (d0 & 0xF0000UL) | (s & 0xFFFFUL) : s;
        }
    case 6:
        return (d0 + c[2] + 1UL) & M20;
    case 8:
        return (d0 - c[2] - 1UL) & M20;
    case 9:
        return (d0 & ~0xFFUL) | (unsigned long)get(c, 2, 2);
    case 0xA:
        return (d0 & ~0xFFFFUL) | (unsigned long)get(c, 2, 4);
    case 0xB:
        return (unsigned long)get(c, 2, 5);
    }
    return d0;
}

/* valid code: <= 8 RSTK levels, <= 6 with interrupts on (ST15: the handler needs 2). add = the
   levels the next step pushes. Checked before it runs: the session stays as it was. */
static int rstk_ok(nl_dbg_t *d, int add)
{
    int n = rown(d) + add;
    if (n > 8)
        return err(d, NL_ERR, "RSTK overflow: a 9th level (level 8 would be lost)");
    if (d->r.st >> 15 & 1 && n > 6) {
        snprintf(d->hp->msg, NL_MSGLEN, "RSTK: %d levels with interrupts on (at most 6: the interrupt "
                 "handler needs 2)", n);
        return NL_ERR;
    }
    return NL_OK;
}

/* run target at full speed with dbCatch as its return address: its RTN frees the level the catch
 * borrows. The catch address counts as the call's return (rstk_ok). */
static int over(nl_dbg_t *d, unsigned long target, unsigned long ret)
{
    uint8_t code[7];
    int r = rstk_ok(d, 1);
    if (r)
        return r;
    push(d, (unsigned long)d->catchp);
    d->memgen++;                        /* a whole routine at full speed */
    d->tmoved = 1;
    if ((r = xrun(d, code, jump(code, 0xD, target), ret)))
        return r;
    d->r.pc = ret & M20;
    return NL_OK;
}

/* 22 nibbles at PC, decoded; a miss reads d->pre nibbles there into the cache (the view's code) */
static int fetch(nl_dbg_t *d, nl_ins_t *in, uint8_t code[22])
{
    int r = NL_OK;
    long pre = d->pre < 22 ? 22 : d->pre > NL_DBG_CACHE ? NL_DBG_CACHE : d->pre;
    unsigned long pc = d->r.pc;
    if (!(d->cn && pc >= d->ca && pc + 22 <= d->ca + (unsigned long)d->cn)) {
        d->cn = 0;
        if ((r = nl_dbg_read(d, (long)pc, pre, d->cache)))
            return r;
        d->ca = pc;
        d->cn = pre;
    }
    memcpy(code, d->cache + (pc - d->ca), 22);
    nl_sat_decode(code, pc, in);
    return r;
}

static uint64_t *areg(nl_regs_t *r, int reg)
{
    return reg ? &r->c : &r->a;
}

/* the cycles of the instruction code at pc (registers before it: p, A[A], C[A]) to the counters */
static void cyc_add(nl_dbg_t *d, const uint8_t *code, unsigned long pc, int p, uint64_t a, uint64_t c,
                    unsigned long d0, unsigned long d1, int taken)
{
    if (!d->cyc_on)
        return;
    int q = nl_sat_cycles(code, pc, p, (unsigned long)(a & M20), (unsigned long)(c & M20), d0, d1, taken);
    d->cyc += q;
    d->cyc_last += q;
}

static int ml_done(nl_dbg_t *d, int r);

static int step(nl_dbg_t *d, int deep)
{
    nl_regs_t *g = &d->r;
    uint8_t code[22 + 14], w[3 + 22 + 14];
    nl_ins_t in;
    int r = fetch(d, &in, code);
    if (r)
        return r;
    if (in.cls == NL_I_CALL && (in.target == (long)HOOKP(d) || in.target == (long)VEC(d))) {   /* a hook
                                                   (dbHook, or the vector to it: RTN outside a Go) */
        g->pc = (g->pc + (unsigned long)in.len) & M20;
        d->steps++;
        return NL_OK;
    }
    if ((r = rstk_ok(d, in.cls == NL_I_CALL || in.cls == NL_I_RSTKC)))
        return r;
    unsigned long next = (g->pc + (unsigned long)in.len) & M20, pc0 = g->pc;
    int p0 = g->p;
    uint64_t a0 = g->a, c0 = g->c;
    unsigned long d00 = g->d0, d10 = g->d1;
    uint8_t orig[22];
    memcpy(orig, code, sizeof orig);    /* (a test's GOYES is patched below) */
    if (!memcmp(code, (const uint8_t[]){ 1, 4, 2, 1, 6, 4, 8, 0, 8, 0xC }, 10))
        d->mli = g->d0, d->mlafter = 1;         /* an inline LOOP: the object after this slot is next */
    switch (in.cls) {
    case NL_I_PLAIN:
        if (in.in) {                    /* A=IN / C=IN: at an even address (hardware), so a NOP3 first */
            int k = (d->base + O_XB) & 1 ? 3 : 0;   /* (the buffer starts at O_XB) */
            w[0] = 4, w[1] = 2, w[2] = 0;
            memcpy(w + k, code, (size_t)in.len);
            k += in.len;
            k += tosave(d, w + k, g->d0);
            if ((r = xrun(d, w, k, next)))
                return r;
            cyc_add(d, orig, pc0, p0, a0, c0, d00, d10, 0);
            g->pc = next;
            return NL_OK;
        }
        tosave(d, code + in.len, d0_after(code, g->d0, g->a, g->c));
        if (!strncmp(in.text, "DAT", 3) && in.text[4] == '=')
            d->memgen++, d->tmoved = 1; /* DAT0=A ...: a write (TEMPTOP too, maybe) */
        if ((r = xrun(d, code, in.len + 14, next)))
            return r;
        cyc_add(d, orig, pc0, p0, a0, c0, d00, d10, 0);
        g->pc = next;
        return NL_OK;
    case NL_I_TEST:
        code[in.yy] = 2;
        code[in.yy + 1] = 0;
        tosave(d, code + in.len, g->d0);
        if ((r = xrun(d, code, in.len + 14, next)))
            return r;
        cyc_add(d, orig, pc0, p0, a0, c0, d00, d10, g->cy);
        g->pc = !g->cy ? next : in.target < 0 ? pop(d) : (unsigned long)in.target;
        return NL_OK;
    case NL_I_JUMP:
        g->pc = (unsigned long)in.target;
        break;
    case NL_I_JUMPC:
        if (g->cy == in.cy)
            g->pc = in.target < 0 ? pop(d) : (unsigned long)in.target;
        else
            g->pc = next;
        break;
    case NL_I_CALL:
        if (!deep) {
            d->cyc_part |= d->cyc_on;   /* (counting: the caller steps calls instead) */
            return over(d, (unsigned long)in.target, next);
        }
        push(d, next);
        g->pc = (unsigned long)in.target;
        break;
    case NL_I_RET:
        g->pc = pop(d);
        if (in.cy >= 0)
            g->cy = in.cy;
        if (in.xm)
            g->hst |= 1;
        break;
    case NL_I_RSTKC:
        push(d, (unsigned long)(g->c & M20));
        g->pc = next;
        break;
    case NL_I_CRSTK:
        g->c = seta(g->c, pop(d));
        g->pc = next;
        break;
    case NL_I_PCR:
        g->pc = (unsigned long)(*areg(g, in.reg) & M20);
        break;
    case NL_I_RPC:
        *areg(g, in.reg) = seta(*areg(g, in.reg), next);
        g->pc = next;
        break;
    case NL_I_PCEX: {
        unsigned long t = (unsigned long)(*areg(g, in.reg) & M20);
        *areg(g, in.reg) = seta(*areg(g, in.reg), next);
        g->pc = t;
        break;
    }
    case NL_I_PCIND: {
        uint8_t a[5];
        if ((r = nl_dbg_read(d, (long)(*areg(g, in.reg) & M20), 5, a)))
            return r;
        g->pc = (unsigned long)get(a, 0, 5);
        break;
    }
    default:
        return err(d, NL_ERR, "unknown instruction: not stepped");
    }
    cyc_add(d, orig, pc0, p0, a0, c0, d00, d10, in.cls == NL_I_JUMPC && g->cy == in.cy);
    d->steps++;
    return NL_OK;
}

int nl_dbg_into(nl_dbg_t *d)
{
    return ml_done(d, step(d, 1));
}

/* 22 nibbles at a from what the PC already has (the step cache, the read cache): no request */
static int have(const nl_dbg_t *d, unsigned long a, uint8_t *out)
{
    if (d->cn && a >= d->ca && a + 22 <= d->ca + (unsigned long)d->cn)
        return memcpy(out, d->cache + (a - d->ca), 22), 1;
    for (int i = 0; i < d->rcn; i++)
        if (a >= d->rc[i].a && a + 22 <= d->rc[i].a + (unsigned long)d->rc[i].n)
            return memcpy(out, d->rc[i].v + (a - d->rc[i].a), 22), 1;
    return 0;
}

static const uint8_t LOOPI[10] = { 1, 4, 2, 1, 6, 4, 8, 0, 8, 0xC };   /* A=DAT0 A D0=D0+5 PC=(A) */

/* ML: PC at the inner loop, =Loop or an inline copy (A=DAT0 A  D0=D0+5  PC=(A)): the latter moved
   to =Loop (the same three instructions), so RPL can take over there */
int nl_dbg_rown(nl_dbg_t *d)
{
    return rown(d);
}

int nl_dbg_atloop(nl_dbg_t *d)
{
    const unsigned long R_LOOP_ = ROM(d, 0x2D564UL);    /* =Loop */
    uint8_t b[10];
    if (d->rpl)
        return 0;
    if (d->r.pc == R_LOOP_)
        return 1;
    if (nl_dbg_read(d, (long)d->r.pc, 10, b) || memcmp(b, LOOPI, 10))
        return 0;
    d->r.pc = R_LOOP_;
    return 1;
}

/* Run's step: plain instructions back to back (a test may end them) in one X, as far as the
 * buffer and the nibbles the PC has reach; it ends before a breakpoint, A/C=IN, an inline LOOP
 * or anything that touches PC/RSTK (the PC emulates those as in Into). *n = instructions. */
int nl_dbg_block(nl_dbg_t *d, const unsigned long *bp, int nbp, long *n)
{
    nl_regs_t *g = &d->r;
    uint8_t code[48 + 22], b[22];
    nl_ins_t in, t = { 0 };
    unsigned long pc = g->pc, tpc = 0;
    int len = 0, k = 0, wr = 0, r, cp = g->p, tp = 0;
    long long cq = 0;                   /* counting: the plain instructions' quarter cycles */
    uint8_t tc[22];                     /* the closing test as it is in memory */
    unsigned long bd0 = g->d0;          /* D0 after the block (dbSave doesn't save it) */
    *n = 1;
    if ((r = rstk_ok(d, 0)))
        return r;
    for (;;) {
        if (k) {
            for (int i = 0; i < nbp; i++)
                if (bp[i] == pc)
                    goto done;
            if (!have(d, pc, b))
                break;
        } else {
            if ((r = fetch(d, &in, b)))
                return r;
            if (!memcmp(b, LOOPI, 10))
                break;
        }
        nl_sat_decode(b, pc, &in);
        if (!(in.cls == NL_I_PLAIN && !in.in) && in.cls != NL_I_TEST)
            break;
        if (k && !memcmp(b, LOOPI, 10))
            break;
        if (len + in.len + 14 > 48)
            break;
        if (k && in.cls == NL_I_PLAIN && d0_from_reg(b))
            break;                      /* (D0 from A or C as the block left them: unknown here) */
        int pfrom = !strncmp(in.text, "P=C", 3) || !strncmp(in.text, "CPEX", 4) ||   /* P, D0, D1 changed: */
                    ((strstr(in.text, "D0") || strstr(in.text, "D1")) && !strstr(in.text, "DAT"));  /* the block ends */
        if (d->cyc_on && k && pfrom)
            break;                      /* (P from a register: the block ends with it, P known after) */
        if (d->cyc_on) {
            if (in.cls == NL_I_TEST)
                memcpy(tc, b, sizeof tc), tpc = pc, tp = cp;
            else
                cq += nl_sat_cycles(b, pc, cp, (unsigned long)(g->a & M20), (unsigned long)(g->c & M20), g->d0, g->d1, 0);
            if (!strncmp(in.text, "P=P+1", 5))
                cp = (cp + 1) & 15;
            else if (!strncmp(in.text, "P=P-1", 5))
                cp = (cp - 1) & 15;
            else if (!strncmp(in.text, "P=", 2) && !pfrom)
                cp = (int)(strtol(in.text + 2, NULL, 10) & 15);
        }
        if (in.cls == NL_I_PLAIN)
            bd0 = d0_after(b, bd0, g->a, g->c);
        memcpy(code + len, b, (size_t)in.len);
        if (in.cls == NL_I_TEST) {
            code[len + in.yy] = 2;              /* GOYES +2: on, CY tells */
            code[len + in.yy + 1] = 0;
        } else if (!strncmp(in.text, "DAT", 3) && in.text[4] == '=')
            wr = 1;
        len += in.len;
        pc = (pc + (unsigned long)in.len) & M20;
        k++;
        if (d->cyc_on && pfrom)
            break;
        if (in.cls == NL_I_TEST) {
            t = in;
            break;
        }
    }
done:
    if (k < 2)
        return ml_done(d, step(d, 1));
    if (wr)
        d->memgen++, d->tmoved = 1;
    d->keeprc = wr ? 0 : g->st >> 15 & 1 ? 2 : 1;  /* no DAT write: RAM as before (but the interrupt
                                                   handler's page when they are on) */
    tosave(d, code + len, bd0);
    long pre = d->pre;
    if (d->keeprc && have(d, pc, b))    /* the next code is still here: no nibbles at next */
        d->pre = -1;                    /* (a block ends where the PC's copy ends) */
    r = xrun(d, code, len + 14, pc);
    d->pre = pre;
    if (r)
        return r;
    if (d->cyc_on) {
        if (t.len)
            cq += nl_sat_cycles(tc, tpc, tp, 0, 0, 0, 0, g->cy);
        d->cyc += cq;
        d->cyc_last += cq;
    }
    g->pc = !t.len || !g->cy ? pc : t.target < 0 ? pop(d) : (unsigned long)t.target;
    d->steps += k - 1;
    *n = k;
    return ml_done(d, NL_OK);
}

int nl_dbg_over(nl_dbg_t *d)
{
    return ml_done(d, step(d, 0));
}

int nl_dbg_out(nl_dbg_t *d)
{
    nl_regs_t *g = &d->r;
    unsigned long ret = g->rstk[0];
    if (!rown(d))
        return err(d, NL_ERR, ret ? "step out: no return address (only leftovers of earlier code on the RSTK)"
                                  : "step out: the return stack is empty");
    uint8_t code[7];
    int r = rstk_ok(d, 0);
    if (r)
        return r;
    g->rstk[0] = (unsigned long)d->catchp;      /* its RTN lands in the catch */
    d->memgen++;
    d->tmoved = 1;
    if ((r = xrun(d, code, jump(code, 0xD, g->pc), ret)))
        return r;
    g->pc = ret;                                /* RSTK: levels 2-8 + 0, as after a real RTN */
    return ml_done(d, NL_OK);
}

/* ---- RPL mode: object steps, the HP runs each object at full speed in a probe ----
 * I = r.d0 (the next object), the RPL return stack at r.b (level 1 at B-5), D = free memory / 5.
 * The probe (nlDBG oPRB, written once): a marker PCO (its code GOVLNG catch), level 0
 * [ob][M x8][SEMI], levels 1-4 [M x8][SEMI] standing for the real return levels C1-C4, the error
 * level [ERRTRAP][M]. A step pushes the real stream after ob, the error level and levels 4..1 on
 * the return stack (GC-safe as in SDB), runs ob from level 0, and reads where it came back: the
 * marker (D0) and the probe levels left; from those the real stream and levels are rebuilt. */
#define R_LOOP(d) ROM(d, 0x2D564UL)        /* =Loop: A=DAT0 A  D0=D0+5  PC=(A) */
#define R_PRLG 0x028FCUL        /* an embedded object's prolog reads as this */
/* ---- HP49G flash banks. A FLASHPTR runs FLASHPSEC: the caller's bank (CurROMBank2, a switcher
   address) pushed under the stream after it, view 2 (#40000-#7FFFF) switched to the command's bank,
   its object run with the tail #02753 as the stream (ERRTRAP: bank back + the error again, bank back
   #0B334, SEMI). A redirect stub (prolog #11111, view 1) runs one through RUNID1. */
#define R49_DOFLASHP 0x026ACUL
#define R49_STUB 0x11111UL
#define R49_FLASHRET 0x02753UL
#define R49_BANKPOP 0x0B347UL   /* the level under the top one popped, view 2 switched to it (D+1) */
#define R49_SORTED 0x8605EUL    /* switcher address by logical bank */
#define R49_CURBANK2 0x860B8UL  /* view 2's switcher address */
#define M49(d) (NL_MODEL((d)->hp)->id == '9')
#define R_SEMI 0x0312BUL
#define R_DOCOL 0x02D9DUL
#define R_DOCODE 0x02DCCUL
#define R_ERRTRAP 0x04EB8UL
#define R_ERRJMP 0x04ED1UL
#define R_SKIPOB 0x03019UL
#define R_PCA 0x56DBDUL          /* PC=A (the probe's marker) */
#define R_ERROR(d) RAMC(d, 0x807F2UL)      /* =ERROR: the error number */
enum { P_BASE = 308, P_L0 = 19, P_L1 = 69, P_LEV = 45, P_LE = 249, P_N = 259 };

static unsigned long plevel(const nl_dbg_t *d, int j)  /* probe level j (0-4), 5 = the error level */
{
    long o = j == 0 ? P_L0 : j == 5 ? P_LE : P_L1 + P_LEV * (j - 1);
    return (unsigned long)(d->base + P_BASE + o) & M20;
}

static int rd5(nl_dbg_t *d, unsigned long a, unsigned long *v)
{
    uint8_t b[5];
    int r = nl_dbg_read(d, (long)(a & M20), 5, b);
    *v = r ? 0 : (unsigned long)get(b, 0, 5);
    return r;
}

static int wr5(nl_dbg_t *d, unsigned long a, unsigned long v)
{
    uint8_t b[5];
    put(b, 0, 5, v);
    return wq(d, (long)(a & M20), b, 5);
}

static uint64_t addd(uint64_t reg, long k)              /* D's A field (free memory) + k */
{
    return seta(reg, (unsigned long)((long)(reg & M20) + k));
}

/* RPL mode only (stopped at the inner loop, D = RPL's free memory / 5; in ML mode D is the user's
   register): room for k pushes BEFORE anything is written above B or below D1, as the ROM checks
   (DOCOL: D=D-1 GOC -> GC); this side can't GC, Next runs the real code (it does) */
static int room(nl_dbg_t *d, long k, const char *m)
{
    return (long)(d->r.d & M20) >= k ? NL_OK : err(d, NL_ERR, m);
}

static int probe_init(nl_dbg_t *d)
{
    uint8_t b[P_N];
    unsigned long m = plevel(d, 0) - P_L0;
    /* the marker: a ROM PC=A's address read as code + 2 nibbles, GOVLNG dbMark (a run that ends there: d->cmode 2). Run as a
       stream (I = m: a GOTO took a marker as its address) the inner loop takes (m + 5) as code: the PC=A, A = m + 5, the same
       code with D0 = m + 5. Only C and CY change: GX #56DBD (rev R) = C=D C=A GONC +2, SX #28A6D = C=A C=0 P
       C=C+A, HP49G #18E7A = C=C-1 W C=PC */
    static const struct { unsigned long a; uint8_t x, y; } marks[] = {
        { R_PCA, 2, 0 }, { 0x28A6DUL, 0xC, 2 }, { 0x18E7AUL, 0xB, 5 } };
    unsigned long pca = ROM(d, R_PCA);
    int mk = 0;
    while (mk < 2 && marks[mk].a != pca)
        mk++;
    memset(b, 0, sizeof b);
    put(b, 0, 5, m + 5);
    put(b, 5, 5, pca);
    b[10] = marks[mk].x, b[11] = marks[mk].y;
    jump(b + 12, 0xD, (unsigned long)(d->catchp + CATCH_MARK) & M20);
    for (int j = 0; j < 5; j++) {
        int o = j ? P_L1 + P_LEV * (j - 1) : P_L0 + 5;
        for (int k = 0; k < 8; k++)
            put(b, o + 5 * k, 5, m);
        put(b, o + 40, 5, R_SEMI);
    }
    put(b, P_LE, 5, R_ERRTRAP);
    put(b, P_LE + 5, 5, m);
    int r = wq(d, (long)m, b, P_N);
    if (!r)
        d->prb = 1;
    return r;
}

/* a run on the HP that must not change the debuggee: code (+ GOVLNG dbMark) with D0 = a; out = D0 after */
static int hprun(nl_dbg_t *d, const uint8_t *code, int n, unsigned long a, unsigned long *out)
{
    uint8_t c[48];
    nl_regs_t keep = d->r;
    int junk = d->rjunk;
    long pre = d->pre;
    memcpy(c, code, (size_t)n);
    n += tomark(d, c + n);
    d->r.d0 = a & M20;
    d->r.p = 0, d->r.dec = 0;
    d->pre = 22;
    d->cmode = 2;
    int r = xrun(d, c, n, a);
    d->pre = pre;
    *out = d->r.d0;
    d->r = keep;                        /* (sync writes it back with the next run) */
    d->rjunk = junk;
    d->steps--;
    return r;
}

/* addr advanced by k objects (SKIPOB on the HP; a pointer slot: + 5 here) */
static int adv(nl_dbg_t *d, unsigned long a, int k, unsigned long *out)
{
    int r = NL_OK;
    while (k > 0 && !r) {
        uint8_t c[35];
        int n = 0, m = k < 5 ? k : 5;
        for (int i = 0; i < m; i++)
            n += jump(c + n, 0xF, R_SKIPOB);
        r = hprun(d, c, n, a, &a);
        k -= m;
    }
    *out = a & M20;
    return r;
}

/* the slot at I: the object (a pointer's target or the embedded object itself) and the I after it */
static int slot(nl_dbg_t *d, unsigned long i, unsigned long *ob, unsigned long *nxt, int *emb)
{
    unsigned long v, pv;
    int r;
    if ((r = rd5(d, i, &v)) || (r = rd5(d, v, &pv)))
        return r;
    *emb = pv == R_PRLG;
    *ob = *emb ? i : v;
    if (!*emb) {
        *nxt = (i + 5) & M20;
        return NL_OK;
    }
    return adv(d, i, 1, nxt);
}

/* B's depth above TEMPTOP (TEMPOB lies right below the return stack: an allocation or a GC moves
   both by the same amount) */
#define R_TEMPTOP(d) RAMC(d, 0x806EEUL)
static int rdepth(nl_dbg_t *d, unsigned long b, unsigned long *dep)
{
    unsigned long t;
    int r = rd5(d, R_TEMPTOP(d), &t);
    *dep = (b - t) & M20;
    return r;
}

/* ---- GC anchors: TEMPOB breakpoints as return stack levels right under the start slot (depth
 * rfinb: the debuggee never reaches below it), so a GC moves them with their objects ---- */
static int anc_shift(nl_dbg_t *d, unsigned long at, long dk)  /* the levels from at to B by dk levels */
{
    unsigned long b = d->r.b & M20;
    long n = (long)(b - at);
    uint8_t *m = n > 0 ? malloc((size_t)n) : NULL;
    int r = NL_OK;
    if (n < 0 || n > 4000 || (n && !m))
        return free(m), err(d, NL_ERR, "the return stack is too deep for GC anchors");
    if (n && !(r = nl_dbg_read(d, (long)at, n, m)))
        r = wq(d, (long)(at + 5 * dk), m, n);
    free(m);
    if (r)
        return r;
    d->r.b = seta(d->r.b, b + 5 * dk);
    d->r.d = addd(d->r.d, -dk);
    d->rfinb = (d->rfinb + 5 * dk) & M20;
    return nl_dbg_setregs(d);
}

int nl_dbg_anc_in(nl_dbg_t *d, const unsigned long *a, int k)
{
    unsigned long t;
    uint8_t v[5 * 32];
    int r;
    if (!d->live || d->anck || k <= 0 || k > 32 || !d->rfin)
        return NL_OK;
    if ((r = room(d, k, "no memory for the GC anchors")) || (r = rd5(d, R_TEMPTOP(d), &t)))
        return r;
    unsigned long at = (t + d->rfinb) & M20;
    if ((r = anc_shift(d, at, k)))
        return r;
    for (int i = 0; i < k; i++)
        put(v, 5 * i, 5, a[i]);
    if ((r = wq(d, (long)at, v, 5 * k)) || (r = pw_flush(d)))
        return r;
    d->anck = k, d->ancb = (d->rfinb - 5UL * (unsigned long)k) & M20, d->anctop = t;
    return NL_OK;
}

int nl_dbg_anc_get(nl_dbg_t *d, unsigned long *a, int *moved)
{
    unsigned long t;
    uint8_t v[5 * 32];
    int r;
    *moved = 0;
    if (!d->anck)
        return NL_OK;
    if ((r = rd5(d, R_TEMPTOP(d), &t)) || t == d->anctop)
        return r;
    if ((r = nl_dbg_read(d, (long)((t + d->ancb) & M20), 5 * d->anck, v)))
        return r;
    for (int i = 0; i < d->anck; i++)
        a[i] = (unsigned long)get(v, 5 * i, 5);
    d->anctop = t;
    *moved = 1;
    return NL_OK;
}

int nl_dbg_anc_out(nl_dbg_t *d, unsigned long *a)
{
    int moved, k = d->anck, r;
    if (!k || !d->live)
        return d->anck = 0, NL_OK;
    d->anctop = ~0UL;                           /* read them whatever TEMPTOP says */
    if ((r = nl_dbg_anc_get(d, a, &moved)))
        return r;
    d->anck = 0;
    return anc_shift(d, (d->anctop + d->ancb + 5UL * (unsigned long)k) & M20, -k);
}

static void finished(nl_dbg_t *d)
{
    unsigned long dep;
    if (d->rfin && d->r.d0 == d->rfin && !rdepth(d, d->r.b & M20, &dep) && dep == d->rfinb)
        d->fin = 1;
}

static int into_ob(nl_dbg_t *d, unsigned long ob, unsigned long cont);
static int flash_ret(nl_dbg_t *d);
static int markers_back(nl_dbg_t *d);

/* the real stream position of level 0's first marker (the copied references before it come from
   the stream after ob, nx) */
static int l0first(nl_dbg_t *d, unsigned long nx, unsigned long *p)
{
    return adv(d, nx, d->dirty[0] > 1 ? d->dirty[0] - 1 : 0, p);
}

/* run from D0 = start at full speed with the probe levels above the real return stack (nxt: the
 * real stream after ob, pushed first; 0: none, start is the real stream itself), then rebuild */
static int probe_run(nl_dbg_t *d, unsigned long start, unsigned long nxt)
{
    static const uint8_t loop[10] = { 1, 4, 2, 1, 6, 4, 8, 0, 8, 0xC };
    uint8_t pb[30], rg[200];
    int r, np = 0;
    unsigned long b0 = d->r.b & M20, lo, be = b0;
    if (nxt)
        put(pb, 5 * np++, 5, nxt);
    put(pb, 5 * np++, 5, plevel(d, 5));
    for (int j = 4; j >= 1; j--)
        put(pb, 5 * np++, 5, plevel(d, j));
    if ((r = room(d, np, "no memory for the step (use Next: the HP collects garbage)")) ||
        (r = wq(d, (long)b0, pb, 5 * np)))
        return r;
    d->r.b = seta(d->r.b, b0 + 5UL * (unsigned long)np);
    d->r.d = addd(d->r.d, -np);
    d->r.d0 = start & M20;
    d->r.p = 0, d->r.dec = 0;
    long pre = d->pre;
    d->pre = 120;                       /* the reply: the return stack around b0 (no code fetch in RPL) */
    d->cmode = 2;                       /* (back through a marker) */
    r = xrun(d, loop, 10, (b0 - 40) & M20);
    d->pre = pre;
    d->memgen++;
    if (r)
        return r;
    /* where it came back: level j, marker k (j 5: an error). Two more ways, whatever the object (ROM
       or RAM): cola, D0 at a level's start: the next object was run as COLA does (case words), with
       that level as the rest; jmp, D0 = m + 5: a GOTO took the slot at I as its address (the stream
       read is the one below the topmost probe level left) */
    unsigned long c0 = d->r.d0, bc = d->r.b & M20, m0 = plevel(d, 0) - P_L0;
    int cj = -1, ck = 0, cola = 0, jmp = 0;
    for (int j = 0; j <= 5; j++) {
        long o = (long)c0 - (long)plevel(d, j) - (j == 0 ? 10 : 5);
        if (j == 5 ? o == 5 : o >= 0 && o < 40 && o % 5 == 0)
            cj = j, ck = (int)(o / 5);
        else if (j >= 1 && j <= 4 && o == -5 && nxt)
            cj = j, cola = 1;
    }
    if (c0 == m0 + 5 && nxt) {
        unsigned long t;
        if ((r = rd5(d, bc - 5, &t)))
            return r;
        for (int j = 1; j <= 5; j++)
            if (t == plevel(d, j))
                cj = j - 1, jmp = 1;
    }
    /* an allocation shifts the return stack up (TEMPOB grows below it), a GC down: b0 again from the
       error level's slot (ERRJMP took it: B is there) */
    if (cj == 5)
        b0 = (bc - (nxt ? 5 : 0)) & M20;
    else if (cj >= 0) {
        uint8_t sc[200];
        long m = bc - 200 > RAM0(d) ? 200 : 0, w = (long)bc - (long)((b0 - 40) & M20), q = -1;
        /* first the X reply's window from b0 - 40 (no read), else 200 below B */
        for (int pass = w >= 20 && w < m && w % 5 == 0 ? 0 : 1; pass < 2 && q < 0; pass++) {
            long k = pass ? m : w;
            if ((r = nl_dbg_read(d, (long)bc - k, k, sc)))
                return r;
            for (q = k / 5 - 1; q >= 0 && (unsigned long)get(sc, 5 * (int)q, 5) != plevel(d, 5); q--)
                ;
            if (q >= 0)
                b0 = (bc - (unsigned long)k + 5UL * (unsigned long)q - (nxt ? 5UL : 0)) & M20;
        }
    }
    d->tmoved |= b0 != be || cj < 0;            /* TEMPOB grew or shrank under the return stack */
    lo = (b0 - 20) & M20;
    long n = (long)bc - (long)lo;
    if (cj < 0 || n < 20 + (nxt ? 5 : 0) || n > (long)sizeof rg) {
        d->bad = 1;
        return err(d, NL_ERR, "this object changed the stream in a way the RPL steps can't follow "
                              "yet: Abort");
    }
    if ((r = nl_dbg_read(d, (long)lo, n, rg)))
        return r;
    unsigned long c[5], nx = 0;                 /* C1..C4 and the stream after ob, GC-updated */
    for (int j = 1; j <= 4; j++)
        c[j] = (unsigned long)get(rg, 20 - 5 * j, 5);
    int s = 4;                                  /* slots of rg above C1..C4 */
    if (nxt)
        nx = (unsigned long)get(rg, 20, 5), s++;
    if (cj == 5) {                              /* an error: ERRJMP took the levels up to ours */
        unsigned long e;
        if ((r = rd5(d, R_ERROR(d), &e)))
            return r;
        d->errn = (long)e;
        d->r.b = seta(d->r.b, b0);              /* the real levels; Go raises it again for real */
        d->r.d = addd(d->r.d, (long)(bc - b0) / 5);
        d->r.d0 = nx ? nx : c0;
        char m[120];                            /* (the HP's own text needs RPL: none in a session) */
        snprintf(m, sizeof m, "the object raised %s: Go raises it again, Abort", err_name((unsigned long)e));
        return err(d, NL_ERR, m);
    }
    int nl = (int)(n / 5) - s, have = 0;
    unsigned long nlv[16];
    if (nl < 1 || (unsigned long)get(rg, 5 * s, 5) != plevel(d, 5) || nl - 1 > 16) {
        d->bad = 1;
        return err(d, NL_ERR, "the object dropped the real return stack: Abort");
    }
    for (int i = 1; i < nl; i++) {              /* the probe levels left, bottom first */
        unsigned long p = (unsigned long)get(rg, 5 * (s + i), 5);
        int j = -1, o = -1;                     /* level 0 is the stream itself (DO pushes I) */
        for (int q = nxt ? 0 : 1; q <= 4; q++) {
            unsigned long l = plevel(d, q) + (q ? 0 : 5);
            if (p >= l && p <= l + 40 && (p - l) % 5 == 0)
                j = q, o = (int)((p - l) / 5);
        }
        if (j < 0 && p >= plevel(d, 0) - P_L0 && p < plevel(d, 0) - P_L0 + P_N) {
            d->bad = 1;
            return err(d, NL_ERR, "the object left a probe level the RPL steps can't follow yet: Abort");
        }
        if (j < 0)                              /* pushed by it (>R): a real one */
            nlv[have++] = p;
        else if ((r = adv(d, j ? c[j] : nx, o, &nlv[have++])))
            return r;
    }
    unsigned long ni;
    if ((r = adv(d, cj == 0 ? nx : c[cj], ck, &ni)))
        return r;
    uint8_t w[80];
    for (int i = 0; i < have; i++)
        put(w, 5 * i, 5, nlv[i]);
    if (have && (r = wq(d, (long)lo, w, 5 * have)))
        return r;
    unsigned long nb = (lo + 5UL * (unsigned long)have) & M20;
    d->r.d = addd(d->r.d, ((long)bc - (long)nb) / 5);
    d->r.b = seta(d->r.b, nb);
    d->r.d0 = ni;                               /* (xrun counted the step) */
    if (jmp) {                                  /* the address in the slot read, real */
        unsigned long a = c[cj], t;
        if ((!cj && (r = l0first(d, nx, &a))) || (r = rd5(d, a, &t)))
            return r;
        d->r.d0 = t;
    }
    finished(d);
    if (cola) {                                 /* the next object of the stream now, the rest at I */
        unsigned long xp, x, xn;
        int e;
        if ((r = l0first(d, nx, &xp)) || (r = slot(d, xp, &x, &xn, &e)) || (r = markers_back(d)))
            return r;
        d->fin = 0;
        if (d->pinto)
            return into_ob(d, x, d->r.d0);
        if ((r = wr5(d, plevel(d, 0), x)))
            return r;
        return probe_run(d, plevel(d, 0), d->r.d0);
    }
    return NL_OK;
}

/* SDB's tables (sdb.s SstTable, sst_dotab2), by name; nl_dbg_rpl_names resolves them. Classes:
 * NEXT n: takes the next n objects of its stream (copied into level 0 after it), PREV n: of the
 * stream above (copied into level 1), REST: the rest of the stream as one unit (dispatchers),
 * BARE: works on the real return level 1 (no probe levels pushed), GOTO / IFGOTO / NIFGOTO: done
 * here, LEV n: evaluates the next object of return level n without skipping it (copied into probe
 * level n), RSKP: 'R:RSKPEVAL (the next object here, two of the stream above).
 * DISP n: the dispatchers (n 0: CK&DISPATCH0, 1: CK&DISPATCH1/2, 2-6: CK1-5&Dispatch): Next runs the
 * rest of the stream as REST does, Into dispatches here (SDB's copy of the ROM dispatcher). ENCK n:
 * EvalNoCK / 'EvalNoCK:, RPITE n: RPITE / COLARPITE / RPIT (Into enters the object they evaluate).
 * SAVEW n: CKn / CK0ATTNABORT (0) and 'RSAVEWORD (1) store their command from D0 / return level 1,
 * which a step in the probe points at the probe: the real one written after the run.
 * WRAP: a wrapper :: word COLA_EVAL ; with no GX address (wraps[] has those): Into as on wraps[].
 * The return stack words (RDUP RSWAP >R RROLL RDROP ...) need none: the replay follows them. */
enum { T_NEXT = 1, T_PREV, T_REST, T_BARE, T_GOTO, T_IFGOTO, T_NIFGOTO, T_LEV, T_RSKP, T_DISP, T_ENCK, T_RPITE,
       T_SAVEW, T_WRAP };
static const struct { const char *name; char cls, n; } rtab[] = {
    { "'", T_NEXT, 1 }, { "top&Cr", T_NEXT, 1 }, { "WithHidden", T_NEXT, 1 }, { "Unitversion", T_NEXT, 1 },
    { "dosepob", T_NEXT, 1 }, { "DoDelim", T_NEXT, 1 }, { "DoDelims", T_NEXT, 1 }, { "DoLevel1:", T_NEXT, 1 },
    { "Roll&Do:", T_NEXT, 1 }, { "SYMALG->", T_NEXT, 1 }, { "PassiveEval", T_NEXT, 1 },
    { "'Rswapop", T_NEXT, 1 }, { "resolwith", T_NEXT, 1 }, { "XEQMUPDN", T_NEXT, 1 }, { "DUP'", T_NEXT, 1 },
    { "SWAP'", T_NEXT, 1 }, { "OVER'", T_NEXT, 1 }, { "xSILENT'", T_NEXT, 1 }, { "DROP'", T_NEXT, 1 },
    { "STO'", T_NEXT, 1 }, { "TRUE'", T_NEXT, 1 }, { "ONEFALSE'", T_NEXT, 1 }, { "FALSE'", T_NEXT, 1 },
    { "#1+'", T_NEXT, 1 }, { "sstSILENT'", T_NEXT, 1 }, { "x'", T_NEXT, 1 }, { "xALG->", T_NEXT, 1 },
    { "xRPN->", T_NEXT, 1 }, { "COLA", T_NEXT, 1 }, { "ITE", T_NEXT, 2 },
    { "xSTARTVAR", T_NEXT, 1 },         /* FOR: its 'R takes the loop variable's name (not in SDB's table) */
    { "AEQ1stcase", T_NEXT, 1 }, { "AEQopscase", T_NEXT, 1 }, { "REQcase", T_NEXT, 1 },
    { "REQcasedrop", T_NEXT, 1 }, { "?CaseKeyDef", T_NEXT, 1 }, { "?CaseRomptr@", T_NEXT, 1 },
    { "'R'Rpsh2&rev", T_NEXT, 2 }, { "LinSerRHS", T_NEXT, 2 }, { "LinSetRHStrg", T_NEXT, 2 },
    { "LinSetRHSitg", T_NEXT, 2 }, { "adjustRwhich", T_NEXT, 2 }, { "adjustLwhich", T_NEXT, 2 },
    { "Echo3Macros", T_NEXT, 3 }, { "CnLn?RHS", T_NEXT, 3 }, { "LnCn?RHS", T_NEXT, 3 },
    { "Echo4Macros", T_NEXT, 4 }, { "CnLnSetRHS", T_NEXT, 4 },
    { "cknumdsptch1", T_REST, 0 }, { "MDISPATCH2A", T_REST, 0 }, { "G_MDISPA2A", T_REST, 0 },
    { "MDISPATCH1+", T_REST, 0 }, { "G_MDISPA1+", T_REST, 0 }, { "MDISPATCH2+", T_REST, 0 },
    { "G_MDISPA2+", T_REST, 0 }, { "Do1st/1st+:", T_REST, 0 }, { "Do1st/2nd+:", T_REST, 0 },
    { "symdispatch1", T_REST, 0 }, { "applyinv1", T_REST, 0 }, { "nssymdsptch", T_REST, 0 },
    { "snsymdsptch", T_REST, 0 }, { "sssymdsptch", T_REST, 0 }, { "sscknum2", T_REST, 0 },
    { "sncknum2", T_REST, 0 }, { "nscknum2", T_REST, 0 }, { "cknum2", T_REST, 0 },
    { "'RRDstdsolve", T_REST, 0 }, { "G_'RRDstdsol", T_REST, 0 }, { "shiftmerge", T_REST, 0 },
    { "caseout", T_REST, 0 }, { "CK&DISPATCH0", T_DISP, 0 }, { "CK&DISPATCH1", T_DISP, 1 },
    { "CK&DISPATCH2", T_DISP, 1 }, { "CK1&Dispatch", T_DISP, 2 }, { "CK2&Dispatch", T_DISP, 3 },
    { "CK3&Dispatch", T_DISP, 4 }, { "CK4&Dispatch", T_DISP, 5 }, { "CK5&Dispatch", T_DISP, 6 },
    { "EvalNoCK", T_ENCK, 0 }, { "'EvalNoCK:", T_ENCK, 1 },
    { "RPITE", T_RPITE, 0 }, { "COLARPITE", T_RPITE, 1 }, { "RPIT", T_RPITE, 2 },
    { "CK0", T_SAVEW, 0 }, { "CK1", T_SAVEW, 0 }, { "CK2", T_SAVEW, 0 }, { "CK3", T_SAVEW, 0 },
    { "CK4", T_SAVEW, 0 }, { "CK5", T_SAVEW, 0 }, { "CKN", T_SAVEW, 0 }, { "CK0ATTNABORT", T_SAVEW, 0 },
    { "'RSAVEWORD", T_SAVEW, 1 }, { "FREECOVEVAL", T_WRAP, 0 },   /* (SX: PTR>OB COLA_EVAL) */
    { "backtoit", T_NEXT, 2 },
    { "'R", T_PREV, 1 }, { "ifeclause", T_PREV, 1 }, { "'RRDROP", T_PREV, 1 }, { "'R'R", T_PREV, 2 },
    { "'REVAL", T_PREV, 1 }, { "2@REVAL", T_LEV, 2 }, { "3@REVAL", T_LEV, 3 }, { "'R:RSKPEVAL", T_RSKP, 0 },
    { "R>", T_BARE, 0 }, { "R@", T_BARE, 0 },
    { "GOTO", T_GOTO, 0 }, { "?GOTO", T_IFGOTO, 0 }, { "NOT?GOTO", T_NIFGOTO, 0 },
};
#define R_TRUE 0x03A81UL
#define R_TICK 0x06E97UL
#define R_DOIDNT 0x02E48UL
#define R_DOROMP 0x02E92UL
#define R_SAFEAT(d) ROM(d, 0x62A34UL)      /* SAFE@ ( id -> ob TRUE | FALSE ) */
#define R_ROMPTRAT 0x07E99UL    /* ROMPTR@ ( romp -> ob TRUE | FALSE ) */
#define R_EVAL 0x06F8EUL
#define R_COLAEVAL(d) ROM(d, 0x61A6DUL)
#define R_REVAL 0x06F66UL
#define R_COMPEVAL(d) ROM(d, 0x18EBAUL)
#define R_DOLIST 0x02A74UL
#define R_2ATREVAL(d) ROM(d, 0x61B45UL)    /* 2@REVAL / 3@REVAL: return level 2 / 3's next object, not skipped */
#define R_3ATREVAL(d) ROM(d, 0x61B55UL)
#define R_RSKPEVAL(d) ROM(d, 0x217A9UL)    /* 'R:RSKPEVAL  :: 'RRDROP 'R RSKIP COLA_EVAL ; */
#define R_SAVPTR 0x0679BUL
#define R_PUSHNUM 0x06537UL     /* PUSH# */
#define R_DOBINT 0x02911UL
#define R_DOSYMB 0x02AB8UL
#define R_DOLAM 0x02E6DUL
#define R_DOTAG 0x02AFCUL
#define R_DOINT 0x02614UL        /* HP49G: ZINT */
#define R_DOARRY 0x029E8UL
#define R_DOMATRIX 0x02686UL     /* HP49G: symbolic matrix */
#define R_MTCHTBL(d) ROM(d, 0x19128UL)     /* the dispatchers' prologs by type nibble (two halves) */
#define R_LASTROMWDOB(d) RAMC(d, 0x807D9UL)/* the command named by errors (!lastckcmd, 'RSAVEWORD) */
#define R_CK1DISP(d) ROM(d, 0x18ECEUL)     /* CK1&Dispatch .. CK5&Dispatch: the range EvalNoCK checks */
#define R_CK5DISP(d) ROM(d, 0x18F12UL)
static const unsigned long cknolastwd[5] = { 0x18AB2UL, 0x18A8DUL, 0x18A68UL, 0x18B9FUL, 0x18B7AUL };
/* :: word EVAL ; / :: word COLA_EVAL ; (SDB's sst_reval:) */
static const unsigned long wraps[] = { 0x632D1UL /* ::NEVAL */, 0x632E5UL /* 2GETEVAL */,
                                       0x5D036UL /* 1GETEVAL */, 0x5CDA7UL /* 1GETCOLAEVAL */ };

int nl_dbg_rpl_names(nl_dbg_t *d, nl_syms_t *s)
{
    int miss = 0;
    d->ntab = 0;
    for (size_t i = 0; i < sizeof rtab / sizeof *rtab && d->ntab < NL_DBG_TABN; i++) {
        long a = nl_syms_addr(s, rtab[i].name);
        if (a < 0) {
            miss++;
            continue;
        }
        d->tab[d->ntab].addr = (unsigned long)a;
        d->tab[d->ntab].cls = rtab[i].cls, d->tab[d->ntab].n = rtab[i].n;
        d->ntab++;
    }
    return miss;
}

static int tab_find(const nl_dbg_t *d, unsigned long ob, int *n)
{
    for (int i = 0; i < d->ntab; i++)
        if (d->tab[i].addr == ob) {
            *n = d->tab[i].n;
            return d->tab[i].cls;
        }
    return 0;
}

/* the references of the next k objects from stream address a (a pointer slot: its value, an
   embedded object: its address) into out[], into probe level j's slots from slot first on */
static int copy_refs(nl_dbg_t *d, unsigned long a, int k, int j, int first)
{
    uint8_t w[40];
    int r;
    for (int i = 0; i < k; i++) {
        unsigned long ob, nx;
        int emb;
        if ((r = slot(d, a, &ob, &nx, &emb)))
            return r;
        put(w, 5 * i, 5, ob);
        a = nx;
    }
    d->dirty[j] = first + k;
    return wq(d, (long)(plevel(d, j) + 5UL * (unsigned long)first), w, 5 * k);
}

/* the markers back where copy_refs wrote */
static int markers_back(nl_dbg_t *d)
{
    uint8_t w[40];
    unsigned long m = plevel(d, 0) - P_L0;
    int r;
    for (int j = 0; j < 5; j++)
        if (d->dirty[j]) {
            int first = j == 0 ? 1 : 0, n = d->dirty[j] - first;
            for (int i = 0; i < n; i++)
                put(w, 5 * i, 5, m);
            if ((r = wq(d, (long)(plevel(d, j) + 5UL * (unsigned long)first), w, 5 * n)))
                return r;
            d->dirty[j] = 0;
        }
    return NL_OK;
}

/* R> R@: ob runs from level 0 with only the real return stack (they make an object from its level
   1); the stream after it is kept by the PC (no allocation but theirs: a GC then would move it) */
static int bare_run(nl_dbg_t *d, unsigned long nxt)
{
    static const uint8_t loop[10] = { 1, 4, 2, 1, 6, 4, 8, 0, 8, 0xC };
    d->r.d0 = plevel(d, 0);
    d->r.p = 0, d->r.dec = 0;
    long pre = d->pre;
    d->pre = 22;
    d->cmode = 2;                       /* (back through a marker) */
    int r = xrun(d, loop, 10, plevel(d, 0));
    d->pre = pre;
    d->memgen++;
    d->tmoved = 1;                              /* (no probe levels to tell) */
    if (r)
        return r;
    if (d->r.d0 != plevel(d, 0) + 10) {
        d->bad = 1;
        return err(d, NL_ERR, "R> / R@ didn't come back: Abort");
    }
    d->r.d0 = nxt;
    return NL_OK;
}

/* a marker on the data stack (levels 1-4): the object took a following one as an object (a word
   missing in the tables) */
static int marker_taken(nl_dbg_t *d)
{
    uint8_t t[20];
    unsigned long m = plevel(d, 0) - P_L0;
    if (nl_dbg_read(d, (long)d->r.d1, 20, t))
        return 0;
    for (int i = 0; i < 4; i++) {
        unsigned long v = (unsigned long)get(t, 5 * i, 5);
        if (!v)
            break;
        if (v == m)
            return 1;
    }
    return 0;
}

static int rpl_ok(nl_dbg_t *d)
{
    if (!d->live)
        return err(d, NL_ERR, "no debug session");
    if (!d->rpl || d->bad || d->errn || d->fin)
        return err(d, NL_ERR, d->bad ? "the RPL state is lost: Abort" : d->errn ? "an error is pending: Go or Abort"
                              : d->fin ? "finished: Go" : "not in RPL mode");
    return d->prb ? NL_OK : probe_init(d);     /* (first: a step writes level 0's slot after it) */
}

static int rpl_next(nl_dbg_t *d)
{
    unsigned long ob, nxt, i = d->r.d0, v;
    int emb, r;
    if ((r = rpl_ok(d)) || (r = rd5(d, i, &v)))
        return r;
    if (M49(d) && i == R49_FLASHRET)            /* FLASHPSEC's tail: back to the caller */
        return flash_ret(d);
    if (v == R_SEMI) {                          /* SEMI: done here (pop) */
        unsigned long b = d->r.b & M20;
        if ((r = rd5(d, b - 5, &d->r.d0)))
            return r;
        d->r.b = seta(d->r.b, b - 5);
        d->r.d = addd(d->r.d, 1);
        d->steps++;
        finished(d);
        return NL_OK;
    }
    if ((r = slot(d, i, &ob, &nxt, &emb)) || (r = markers_back(d)))
        return r;
    int n = 0, cls = emb ? 0 : tab_find(d, ob, &n);
    if (cls == T_GOTO || cls == T_IFGOTO || cls == T_NIFGOTO) {   /* the address after it */
        unsigned long to, f = 1;
        if (cls != T_GOTO) {                    /* the flag from level 1 */
            if ((r = rd5(d, d->r.d1, &f)))
                return r;
            f = (f == R_TRUE) == (cls == T_IFGOTO);
            d->r.d1 = (d->r.d1 + 5) & M20;
            d->r.d = addd(d->r.d, 1);
        }
        if ((r = rd5(d, i + 5, &to)))
            return r;
        d->r.d0 = f ? to : (i + 10) & M20;
        d->steps++;
        return NL_OK;
    }
    if (cls == T_REST || cls == T_DISP)         /* the rest of the stream as one unit */
        return probe_run(d, i, 0);
    if (cls == T_ENCK && n)                     /* 'EvalNoCK: takes the next object */
        cls = T_NEXT, n = 1;
    unsigned long sw = (nxt - 10) & M20;        /* SAVEW: the command it stores */
    if (cls == T_SAVEW && n && (r = rd5(d, (d->r.b & M20) - 5, &sw)))
        return r;
    if (cls == T_SAVEW && n)
        sw = (sw - 10) & M20;
    if ((r = wr5(d, plevel(d, 0), ob)))
        return r;
    if (cls == T_BARE)
        return bare_run(d, nxt);
    if (cls == T_NEXT && (ob == ROM(d, 0x234C1UL) || ob == ROM(d, 0x22FEBUL))) {  /* xRPN-> xALG->: */
        unsigned long x = nxt, xo, xn, xp;      /* every LAM name after it, then the body */
        int e1;
        for (n = 1; n < 40; n++) {
            if ((r = slot(d, x, &xo, &xn, &e1)) || (r = rd5(d, xo, &xp)))
                return r;
            if (xp != 0x02E6DUL)                /* (not a LAM: the body) */
                break;
            x = xn;
        }
        if (n > 7)                              /* (the probe level holds 8 refs): the rest as one unit */
            return probe_run(d, i, 0);
    }
    if (cls == T_NEXT && (r = copy_refs(d, nxt, n, 0, 1)))
        return r;
    if (cls == T_RSKP && (r = copy_refs(d, nxt, 1, 0, 1)))
        return r;
    if (cls == T_PREV || cls == T_LEV || cls == T_RSKP) {   /* the stream above: real level 1 (LEV: n) */
        unsigned long c;
        int j = cls == T_LEV ? n : 1;
        if ((r = rd5(d, (d->r.b & M20) - 5UL * (unsigned long)j, &c)) ||
            (r = copy_refs(d, c, cls == T_RSKP ? 2 : cls == T_LEV ? 1 : n, j, 0)))
            return r;
    }
    if ((r = probe_run(d, plevel(d, 0), nxt)))
        return r;
    if (cls == T_SAVEW && (r = wr5(d, R_LASTROMWDOB(d), sw)))
        return r;
    if ((!cls || cls == T_SAVEW || cls == T_RPITE || cls == T_WRAP) && !d->fin && marker_taken(d)) {
        d->bad = 1;
        return err(d, NL_ERR, "the object took a following object (a word the debugger doesn't know yet): Abort");
    }
    return NL_OK;
}

/* ' ref word (SAFE@ / ROMPTR@) run in probe level 0 with I and the error level on the return stack
   (GC-safe); the stack as before; *ob = the object recalled, 0: none */
static int hp_recall(nl_dbg_t *d, unsigned long ref, unsigned long word, unsigned long *ob)
{
    static const uint8_t loop[10] = { 1, 4, 2, 1, 6, 4, 8, 0, 8, 0xC };
    uint8_t w[15], pb[10], t[10];
    unsigned long b0 = d->r.b & M20, i = d->r.d0, be = b0;
    int r;
    *ob = 0;
    put(w, 0, 5, R_TICK), put(w, 5, 5, ref), put(w, 10, 5, word);
    put(pb, 0, 5, i), put(pb, 5, 5, plevel(d, 5));
    if ((r = room(d, 2, "no memory to recall it (use Next: the HP collects garbage)")) ||
        (r = wq(d, (long)plevel(d, 0), w, 15)) || (r = wq(d, (long)b0, pb, 10)))
        return r;
    d->dirty[0] = 3;                            /* (slots 1-2 hold ref and word) */
    d->r.b = seta(d->r.b, b0 + 10);
    d->r.d = addd(d->r.d, -2);
    d->r.d0 = plevel(d, 0);
    d->r.p = 0, d->r.dec = 0;
    long pre = d->pre;
    d->pre = 22;
    d->cmode = 2;                       /* (back through a marker) */
    r = xrun(d, loop, 10, plevel(d, 0));
    d->pre = pre;
    d->memgen++;
    d->steps--;
    if (r)
        return r;
    if (d->r.d0 != plevel(d, 0) + 20) {
        d->bad = 1;
        return err(d, NL_ERR, "the recall for Into didn't come back: Abort");
    }
    b0 = ((d->r.b & M20) - 10) & M20;           /* (an allocation or a GC moves the return stack) */
    d->tmoved |= b0 != be;
    if ((r = rd5(d, b0, &d->r.d0)) || (r = nl_dbg_read(d, (long)d->r.d1, 10, t)))
        return r;                               /* (I: a GC may have moved the stream) */
    d->r.b = seta(d->r.b, b0);
    d->r.d = addd(d->r.d, 2);
    int ok = (unsigned long)get(t, 0, 5) == R_TRUE;
    if (ok)
        *ob = (unsigned long)get(t, 5, 5);
    d->r.d1 = (d->r.d1 + (ok ? 10 : 5)) & M20;  /* the flag (and the object) off the stack again */
    d->r.d = addd(d->r.d, ok ? 2 : 1);
    return markers_back(d);
}

/* the secondary ob entered: cont pushed as DOCOL does */
static int enter(nl_dbg_t *d, unsigned long ob, unsigned long cont)
{
    unsigned long b = d->r.b & M20;
    int r = room(d, 1, "Into: no memory to enter the secondary (use Next: the HP collects garbage)");
    if (r || (r = wr5(d, b, cont)))
        return r;
    d->r.b = seta(d->r.b, b + 5);
    d->r.d = addd(d->r.d, -1);
    d->r.d0 = (ob + 5) & M20;
    d->steps++;
    return NL_OK;
}

/* ob run in the probe as the next object, cont the stream after it (as Next) */
static int run_ob(nl_dbg_t *d, unsigned long ob, unsigned long cont)
{
    int r = wr5(d, plevel(d, 0), ob);
    return r ? r : probe_run(d, plevel(d, 0), cont);
}

/* view 2 switched to the bank of switcher sw by the ROM (BANKPOP on [sw, I] pushed at b), the
   return stack as before (the caller made room: 2 levels) */
static int hp_bank(nl_dbg_t *d, unsigned long sw, unsigned long b)
{
    uint8_t c[16], pb[10];
    unsigned long i = d->r.d0, b0 = d->r.b & M20;
    int n = jump(c, 0xF, R49_BANKPOP), r;
    n += tomark(d, c + n);
    put(pb, 0, 5, sw), put(pb, 5, 5, i);
    if ((r = wq(d, (long)b, pb, 10)))
        return r;
    d->r.b = seta(d->r.b, b + 10);
    d->r.d = addd(d->r.d, -2);
    d->r.p = 0, d->r.dec = 0;
    d->cmode = 2;
    r = xrun(d, c, n, i);
    d->memgen++;
    d->steps--;
    if (r)
        return r;
    d->r.b = seta(d->r.b, b0);
    d->r.d = addd(d->r.d, 1);
    d->r.d0 = i;
    return NL_OK;
}

/* at FLASHPSEC's tail: the caller's bank (under the stream on the return stack) back, the stream
   popped: the program's return in one step */
static int flash_ret(nl_dbg_t *d)
{
    unsigned long b = d->r.b & M20, c0, sw;
    int r;
    if ((r = rd5(d, b - 5, &c0)) || (r = rd5(d, b - 10, &sw)))
        return r;
    d->r.b = seta(d->r.b, b - 10);
    d->r.d = addd(d->r.d, 2);
    if ((r = hp_bank(d, sw, b - 10)))
        return r;
    d->r.d0 = c0;
    d->steps++;
    finished(d);
    return NL_OK;
}

/* a step that ends at FLASHPSEC's tail goes on to the caller (the tail can't run in the probe:
   BANKPOP takes the level under the top one) */
static int landed(nl_dbg_t *d, int r)
{
    if (r || !d->live || !d->rpl || d->bad || d->errn || d->fin || !M49(d) || d->r.d0 != R49_FLASHRET)
        return r;
    return flash_ret(d);
}

/* Into on a FLASHPTR or a redirect stub ob (prolog pro), cont the stream after it: FLASHPSEC's
   frame built (caller's bank, cont, view 2 switched), a program entered with the tail as its
   return; anything else (no such bank or command, not a program) run whole, as Next */
static int into_flash(nl_dbg_t *d, unsigned long ob, unsigned long pro, unsigned long cont)
{
    uint8_t t[7];
    unsigned long bank, cmd, sw, old, tab, cnt = 0, x = 0, xp = 0, b = d->r.b & M20;
    int r;
    if (d->noin)                                /* (IN?: run whole) */
        return run_ob(d, ob, cont);
    if (pro == R49_STUB) {
        if (ob >= 0x2EE5AUL)                    /* FLASHPTR 1 (stub - #2EE59) */
            bank = 1, cmd = ob - 0x2EE59UL;
        else if (ob >= 0x25E67UL && ob < 0x25E67UL + 249) {   /* the object in the cell at #2598A */
            if ((r = rd5(d, 0x2598AUL + 5 * (ob - 0x25E67UL), &x)))
                return r;
            return into_ob(d, x, cont);
        } else
            return run_ob(d, ob, cont);
    } else {
        if ((r = nl_dbg_read(d, (long)ob + 5, 7, t)))
            return r;
        bank = (unsigned long)get(t, 0, 3), cmd = (unsigned long)get(t, 3, 4);
    }
    if (bank > 15 || (r = rd5(d, R49_SORTED + 5 * bank, &sw)) || !sw || (r = rd5(d, R49_CURBANK2, &old)))
        return r ? r : run_ob(d, ob, cont);
    if ((r = room(d, 5, "Into: no memory for the flash bank's frame (use Next: the HP collects garbage)")))
        return r;
    uint8_t pb[10];
    put(pb, 0, 5, old), put(pb, 5, 5, cont);
    if ((r = wq(d, (long)b, pb, 10)))
        return r;
    d->r.b = seta(d->r.b, b + 10);
    d->r.d = addd(d->r.d, -2);
    if ((r = hp_bank(d, sw, b + 10)))
        return r;
    tab = (bank & 15) == 15 ? 0x6021DUL : 0x4021DUL;   /* the bank's command table (count, addresses) */
    if ((r = rd5(d, tab, &cnt)) || (cmd < cnt && ((r = rd5(d, tab + 5 + 5 * cmd, &x)) || (r = rd5(d, x, &xp)))))
        return r;
    if (cmd >= cnt || xp != R_DOCOL) {
        if ((r = flash_ret(d)))                 /* (as at its tail: frame off, bank back) */
            return r;
        d->steps--;
        return run_ob(d, ob, cont);
    }
    return enter(d, x, R49_FLASHRET);
}

/* ob as the next object, cont the stream after it (SDB's "top"): a program (also an id's or a
   ROMPTR's) entered, cont pushed as DOCOL does; anything else run in the probe */
static int into_ob(nl_dbg_t *d, unsigned long ob, unsigned long cont)
{
    unsigned long pro;
    int r;
    if ((r = rd5(d, ob, &pro)))
        return r;
    if (M49(d) && (pro == R49_DOFLASHP || (pro == R49_STUB && ob < 0x40000UL)))
        return into_flash(d, ob, pro, cont);
    if (pro == R_DOIDNT || pro == R_DOROMP) {
        unsigned long c, romp = pro == R_DOROMP ? ob : 0;
        if ((r = hp_recall(d, ob, pro == R_DOIDNT ? R_SAFEAT(d) : R_ROMPTRAT, &c)) || (c && (r = rd5(d, c, &pro))))
            return r;
        if (c && pro == R_DOCOL) {
            if (romp)
                d->ent_romp = romp, d->ent_ob = c, d->entn++;
            ob = c;
        } else
            pro = 0;
    }
    return pro != R_DOCOL ? run_ob(d, ob, cont) : enter(d, ob, cont);
}

/* a wrapper (wraps[]) entered, its word run, Into on its EVAL / COLA_EVAL; the return to its SEMI
   folded away (the object returns straight to the caller, as SDB's sst_reval: does) */
static int into_wrap(nl_dbg_t *d, unsigned long w, unsigned long nxt)
{
    unsigned long v = 0, b, x;
    int r;
    if ((r = enter(d, w, nxt)))
        return r;
    for (int k = 0; k < 3; k++) {
        if ((r = rd5(d, d->r.d0, &v)))
            return r;
        if (v == R_EVAL || v == R_COLAEVAL(d))
            break;
        if ((r = nl_dbg_rpl_next(d)))
            return r;
    }
    if ((r = nl_dbg_rpl_into(d)) || d->fin)
        return r;
    if (d->r.d0 > w && d->r.d0 < w + 30) {      /* run in the probe: I at the wrapper's SEMI */
        if ((r = rd5(d, d->r.d0, &v)) || v != R_SEMI)
            return r;
        return nl_dbg_rpl_next(d);
    }
    b = d->r.b & M20;                           /* entered: level 1 = the wrapper's SEMI */
    if ((r = rd5(d, b - 5, &x)) || x <= w || x >= w + 30 || (r = rd5(d, x, &v)) || v != R_SEMI)
        return r;
    d->r.b = seta(d->r.b, b - 5);
    d->r.d = addd(d->r.d, 1);
    return NL_OK;
}

/* level 1 popped (an EVAL word's object) */
static int pop1(nl_dbg_t *d, unsigned long *ob)
{
    int r = rd5(d, d->r.d1, ob);
    if (r)
        return r;
    if (*ob < 0x200)
        return err(d, NL_ERR, "Into: the stack is empty (the word would fail: use Next)");
    d->r.d1 = (d->r.d1 + 5) & M20;
    d->r.d = addd(d->r.d, 1);
    return NL_OK;
}

/* ROM's dispatcher (CK&DISPATCH1; SDB's copy sst_dspt1) on the PC: the table at t (type, object pairs
 * up to SEMI; a type is an embedded bint or a pointer to one) against stack levels 1..: a type nibble
 * 0 takes any object, F takes MTCHTBL's second half by the next nibble, a prolog 0 there a symbolic,
 * an id or a lam. Pass 2 (two): a tagged level becomes its object (a pointer into the tag, or the ROM
 * pointer it holds) until it matches, for the rest of the pass. *dp = the matched object's slot (0:
 * none); lv / chg: the levels and the ones pass 2 changed (written by disp_apply). HP49G (#209CF,
 * table #20E76 = MTCHTBL - 10 as on the GX): class 0 also a ZINT, FFFFF an array or symbolic matrix;
 * its later passes (a ZINT for a real, lists) are left to the HP: no match here, run as a whole */
typedef struct { unsigned long lv[8]; int chg; } disp_t;

static int dispatch(nl_dbg_t *d, unsigned long t, int two, unsigned long *dp, disp_t *s)
{
    uint8_t mt[155], b[40], tb[300];
    unsigned long pr[8];
    int r;
    *dp = 0;
    int m49 = NL_MODEL(d->hp)->id == '9';
    if ((r = nl_dbg_read(d, (long)(R_MTCHTBL(d) - 5), 155, mt)) || (r = nl_dbg_read(d, (long)d->r.d1, 40, b)) ||
        (r = nl_dbg_read(d, (long)t, 300, tb)))
        return r;
#define TB5(a, v) ((a) >= t && (a) + 5 <= t + 300 ? (*(v) = (unsigned long)get(tb, (int)((a) - t), 5), 0) : rd5(d, a, v))
    for (int pass = 0; pass <= two; pass++) {
        unsigned long pos = t;
        s->chg = 0;
        for (int k = 0; k < 8; k++)
            s->lv[k] = (unsigned long)get(b, 5 * k, 5), pr[k] = ~0UL;
        for (;;) {
            unsigned long v, ty, dpos, c, e;
            if ((r = TB5(pos, &v)))
                return r;
            if (v == R_SEMI)
                break;
            if (v == R_DOBINT)
                r = TB5(pos + 5, &ty), dpos = pos + 10;
            else
                r = rd5(d, v + 5, &ty), dpos = pos + 5;
            if (r)
                return r;
            int lvl = 0, ok = 1;
            for (c = ty & M20; c && ok; lvl++, c >>= 4) {
                if (!(c & 15))                  /* any object */
                    continue;
                if ((c & 15) == 15)             /* (the ROM: C=C+1 P carries, CSR A) */
                    c >>= 4, e = (unsigned long)get(mt, 75 + 5 * (int)(c & 15), 5);
                else
                    c += 1, e = (unsigned long)get(mt, 5 * (int)(c & 15) - 5, 5);
                for (;;) {
                    if (lvl >= 8) {
                        ok = 0;
                        break;
                    }
                    if (pr[lvl] == ~0UL && (r = rd5(d, s->lv[lvl], &pr[lvl])))
                        return r;
                    unsigned long p = pr[lvl], f, x;
                    if (m49 && p == 0x11111UL)  /* (HP49G #20ADC: prolog #11111 reads as DOCOL) */
                        p = R_DOCOL;
                    if (p == e || (!e && (p == R_DOSYMB || p == R_DOIDNT || p == R_DOLAM || (m49 && p == R_DOINT))) ||
                        (m49 && e == M20 && (p == R_DOARRY || p == R_DOMATRIX)))
                        break;
                    if (!pass || p != R_DOTAG) {
                        ok = 0;
                        break;
                    }
                    uint8_t ln[2];              /* the tag: prolog, length byte, name, object */
                    if ((r = nl_dbg_read(d, (long)((s->lv[lvl] + 5) & M20), 2, ln)))
                        return r;
                    unsigned long te = (s->lv[lvl] + 7 + 2UL * (unsigned long)(ln[0] | ln[1] << 4)) & M20;
                    if ((r = rd5(d, te, &f)) || (r = rd5(d, f, &x)))
                        return r;
                    s->lv[lvl] = x == R_PRLG ? te : f;
                    pr[lvl] = ~0UL, s->chg |= 1 << lvl;
                }
            }
            if (ok) {
                *dp = dpos & M20;
                return NL_OK;
            }
            if ((r = TB5(dpos, &v)))            /* past the object: a pointer, or SKIPOB */
                return r;
            if (v < 0x03000UL) {
                unsigned long ob;
                int emb;
                if ((r = slot(d, dpos, &ob, &pos, &emb)))
                    return r;
            } else
                pos = (dpos + 5) & M20;
        }
    }
#undef TB5
    return NL_OK;
}

static int disp_apply(nl_dbg_t *d, const disp_t *s)
{
    int r;
    for (int k = 0; k < 8; k++)
        if (s->chg >> k & 1 && (r = wr5(d, d->r.d1 + 5UL * (unsigned long)k, s->lv[k])))
            return r;
    return NL_OK;
}

/* the matched object of a dispatch evaluated as COLA does: the rest of the stream (level 1) dropped */
static int into_match(nl_dbg_t *d, unsigned long dp)
{
    unsigned long ob, nx, cont, b = d->r.b & M20;
    int emb, r;
    if ((r = slot(d, dp, &ob, &nx, &emb)) || (r = rd5(d, b - 5, &cont)))
        return r;
    d->r.b = seta(d->r.b, b - 5);
    d->r.d = addd(d->r.d, 1);
    return into_ob(d, ob, cont);
}

/* Into on a dispatcher (kind: T_DISP's n) at I, nxt its table: no match: run as a whole (the HP raises
   the error); CKn&Dispatch: its command saved (!lastckcmd) and CKnNOLASTWD run first */
static int into_disp(nl_dbg_t *d, int kind, unsigned long nxt)
{
    unsigned long dp;
    disp_t s;
    int r;
    if ((r = dispatch(d, nxt, kind != 0, &dp, &s)))
        return r;
    if (!dp)
        return probe_run(d, d->r.d0, 0);
    if (kind >= 2) {
        if ((r = wr5(d, R_LASTROMWDOB(d), (nxt - 10) & M20)) || (r = wr5(d, plevel(d, 0), ROM(d, cknolastwd[kind - 2]))) ||
            (r = probe_run(d, plevel(d, 0), nxt)))
            return r;
    }
    if ((r = disp_apply(d, &s)))
        return r;
    return into_match(d, dp);                   /* (the table is the rest of the stream: dropped) */
}

/* EvalNoCK on e, cont the stream after it (pop: e is stack level 1): a ROMPTR recalled first, a
   secondary entered; one starting with CK1-5&Dispatch dispatched without the check (EvalNoCk_gx) */
static int into_enck(nl_dbg_t *d, unsigned long e, unsigned long cont, int pop)
{
    unsigned long pro, w, dp;
    disp_t s;
    int r;
    if ((r = rd5(d, e, &pro)))
        return r;
    if (pro == R_DOROMP) {
        unsigned long c;
        if ((r = hp_recall(d, e, R_ROMPTRAT, &c)))
            return r;
        if (!c)
            return nl_dbg_rpl_next(d);          /* (the HP raises the error) */
        if ((r = rd5(d, c, &pro)))
            return r;
        e = c;
    }
    if (pro != R_DOCOL || (r = rd5(d, e + 5, &w)))
        return pro != R_DOCOL ? nl_dbg_rpl_next(d) : r;
    if (pop)
        d->r.d1 = (d->r.d1 + 5) & M20, d->r.d = addd(d->r.d, 1);
    if (w < R_CK1DISP(d) || w > R_CK5DISP(d)) {      /* its first object (the CKn) skipped */
        unsigned long f;
        if ((r = adv(d, e + 5, 1, &f)) || (r = enter(d, e, cont)))
            return r;
        d->r.d0 = f;
        return NL_OK;
    }
    if ((r = dispatch(d, e + 10, 1, &dp, &s)))
        return r;
    if (!dp) {
        if (pop)
            d->r.d1 = (d->r.d1 - 5) & M20, d->r.d = addd(d->r.d, -1);
        return nl_dbg_rpl_next(d);
    }
    if ((r = disp_apply(d, &s)))
        return r;
    unsigned long ob, nx;
    int emb;
    if ((r = slot(d, dp, &ob, &nx, &emb)))
        return r;
    return into_ob(d, ob, cont);
}

/* RPITE ( flag ob1 ob2 ), COLARPITE (the rest of the stream dropped), RPIT ( flag ob ): the object
   chosen evaluated */
static int into_rpite(nl_dbg_t *d, int kind, unsigned long nxt)
{
    uint8_t s[15];
    int k = kind == 2 ? 2 : 3, r;
    if ((r = nl_dbg_read(d, (long)d->r.d1, 15, s)))
        return r;
    unsigned long l1 = (unsigned long)get(s, 0, 5), l2 = (unsigned long)get(s, 5, 5), l3 = (unsigned long)get(s, 10, 5);
    if (l1 < 0x200 || l2 < 0x200 || (k == 3 && l3 < 0x200))
        return err(d, NL_ERR, "Into: the stack is too short (the word would fail: use Next)");
    int t = (k == 2 ? l2 : l3) == R_TRUE;
    unsigned long ob = k == 2 || !t ? l1 : l2;
    d->r.d1 = (d->r.d1 + 5UL * (unsigned long)k) & M20;
    d->r.d = addd(d->r.d, k);
    if (k == 2 && !t) {
        d->r.d0 = nxt;
        d->steps++;
        return NL_OK;
    }
    if (kind == 1) {
        unsigned long b = d->r.b & M20;
        if ((r = rd5(d, b - 5, &nxt)))
            return r;
        d->r.b = seta(d->r.b, b - 5);
        d->r.d = addd(d->r.d, 1);
    }
    return into_ob(d, ob, nxt);
}

static int rpl_next(nl_dbg_t *d);
static int rpl_into(nl_dbg_t *d)
{
    unsigned long ob, nxt, pro;
    int emb, r;
    if ((r = rpl_ok(d)) || (r = slot(d, d->r.d0, &ob, &nxt, &emb)) || (r = rd5(d, ob, &pro)))
        return r;
    int tn = 0, tc = emb ? 0 : tab_find(d, ob, &tn);
    if (!emb && ob == ROM(d, 0x2361EUL))      /* x<<: its body is ROM plumbing (CK0ATTNABORT 'RSAVEWORD
                                                CK0NOLASTWD COLA): Into lands on the program's first object */
        return rpl_next(d);
    if (tc == T_NEXT && pro == R_DOCOL)       /* xRPN-> xALG-> x' ...: its body reads the caller's stream
                                                (GETVLIST): stepped inside it runs the names as code. As
                                                Jazz's SDB: Into steps over it (COLA, ITE: Into as before) */
        return rpl_next(d);
    if (tc == T_DISP)
        return into_disp(d, tn, nxt);
    if (tc == T_RPITE)
        return into_rpite(d, tn, nxt);
    if (tc == T_ENCK && !tn) {                  /* EvalNoCK: level 1 */
        unsigned long e;
        if ((r = rd5(d, d->r.d1, &e)))
            return r;
        if (e < 0x200)
            return err(d, NL_ERR, "Into: the stack is empty (the word would fail: use Next)");
        return into_enck(d, e, nxt, 1);
    }
    if (tc == T_ENCK) {                         /* 'EvalNoCK: the next object of the stream */
        unsigned long x, xn;
        int e1;
        if ((r = slot(d, nxt, &x, &xn, &e1)))
            return r;
        return into_enck(d, x, xn, 0);
    }
    if (tc == T_WRAP)
        return into_wrap(d, ob, nxt);
    for (size_t k = 0; !emb && k < sizeof wraps / sizeof *wraps; k++)
        if (ob == ROM(d, wraps[k]))
            return into_wrap(d, ob, nxt);
    if (!emb && (ob == R_2ATREVAL(d) || ob == R_3ATREVAL(d))) {  /* return level 2 / 3's next object */
        unsigned long c, e, en;
        int emb1;
        if ((r = rd5(d, (d->r.b & M20) - (ob == R_2ATREVAL(d) ? 10 : 15), &c)) || (r = slot(d, c, &e, &en, &emb1)))
            return r;
        return into_ob(d, e, nxt);
    }
    if (!emb && ob == R_RSKPEVAL(d)) {             /* the next object X pushed, the stream dropped; the */
        unsigned long x, xn, c1, y, yn, zn, b = d->r.b & M20;  /* next Y of level 1 evaluated, */
        int e1;                                 /* Y and the object after it skipped there */
        if ((r = slot(d, nxt, &x, &xn, &e1)) || (r = rd5(d, b - 5, &c1)) || (r = slot(d, c1, &y, &yn, &e1)) ||
            (r = slot(d, yn, &xn, &zn, &e1)))
            return r;
        if ((d->r.d & M20) < 2)
            return err(d, NL_ERR, "Into: no memory to push the next object (use Next)");
        if ((r = wr5(d, d->r.d1 - 5, x)))
            return r;
        d->r.d1 = (d->r.d1 - 5) & M20;
        d->r.d = addd(d->r.d, -1);
        d->r.b = seta(d->r.b, b - 5);
        d->r.d = addd(d->r.d, 1);
        return into_ob(d, y, zn);
    }
    if (!emb && (ob == R_EVAL || ob == R_COLAEVAL(d) || ob == R_REVAL || ob == R_COMPEVAL(d))) {
        unsigned long e, b = d->r.b & M20;      /* SDB: the evaluated object is the next one */
        if (ob == R_REVAL) {                    /* the next object of the stream above, which skips it */
            unsigned long c1, c1n;
            int emb1;
            if ((r = rd5(d, b - 5, &c1)) || (r = slot(d, c1, &e, &c1n, &emb1)) || (r = wr5(d, b - 5, c1n)))
                return r;
            return into_ob(d, e, nxt);
        }
        if ((r = pop1(d, &e)))
            return r;
        if (ob == R_COMPEVAL(d)) {                 /* a composite's elements: the new stream */
            unsigned long ep;
            if ((r = rd5(d, e, &ep)))
                return r;
            if (ep != R_DOCOL && ep != R_DOLIST)
                return into_ob(d, e, nxt);
            return enter(d, e, nxt);
        }
        if (ob == R_COLAEVAL(d)) {                 /* the rest of the stream dropped first */
            if ((r = rd5(d, b - 5, &nxt)))
                return r;
            d->r.b = seta(d->r.b, b - 5);
            d->r.d = addd(d->r.d, 1);
        }
        return into_ob(d, e, nxt);
    }
    if (M49(d) && (pro == R49_DOFLASHP || (pro == R49_STUB && ob < 0x40000UL)))
        return into_flash(d, ob, pro, nxt);
    if (pro == R_DOIDNT || pro == R_DOROMP) {   /* SDB's IN: the variable's or command's program */
        unsigned long c, romp = pro == R_DOROMP ? ob : 0;
        if ((r = hp_recall(d, ob, pro == R_DOIDNT ? R_SAFEAT(d) : R_ROMPTRAT, &c)) || (c && (r = rd5(d, c, &pro))))
            return r;
        if (!c || pro != R_DOCOL)
            return nl_dbg_rpl_next(d);          /* (not a program: as Next) */
        if (romp)                               /* (a covered port's: ROMPTR@'s copy) */
            d->ent_romp = romp, d->ent_ob = c, d->entn++;
        ob = c;
    } else if (pro != R_DOCOL || d->noin)       /* a secondary is entered (IN?: never; a LAM only recalls) */
        return nl_dbg_rpl_next(d);
    return enter(d, ob, nxt);                  /* DOCOL: the stream after it on the return stack */
}

int nl_dbg_rpl_next(nl_dbg_t *d)
{
    return landed(d, rpl_next(d));
}

/* (pinto: a next object a case word runs is entered too, as Into on it would) */
int nl_dbg_rpl_into(nl_dbg_t *d)
{
    d->pinto = 1;
    int r = rpl_into(d);
    d->pinto = 0;
    return landed(d, r);
}

int nl_dbg_rpl_out(nl_dbg_t *d)
{
    int r = rpl_ok(d);
    if (!r && M49(d) && d->r.d0 == R49_FLASHRET)
        return flash_ret(d);
    return landed(d, r ? r : probe_run(d, d->r.d0, 0));
}

int nl_dbg_rpl_skip(nl_dbg_t *d)
{
    unsigned long ob, nxt;
    int emb, r;
    if ((r = rpl_ok(d)) || (r = slot(d, d->r.d0, &ob, &nxt, &emb)))
        return r;
    d->r.d0 = nxt;
    return NL_OK;
}

/* the rest of the stream skipped: as SEMI (I = level 1, popped) */
int nl_dbg_rpl_semi(nl_dbg_t *d)
{
    unsigned long b = d->r.b & M20;
    int r;
    if ((r = rpl_ok(d)) || (r = rd5(d, b - 5, &d->r.d0)))
        return r;
    d->r.b = seta(d->r.b, b - 5);
    d->r.d = addd(d->r.d, 1);
    finished(d);
    return landed(d, NL_OK);
}

/* the object on stack level 1 popped and run at full speed as the next object (SDB's SEXEC) */
int nl_dbg_rpl_exec(nl_dbg_t *d)
{
    unsigned long ob;
    int r;
    if ((r = rpl_ok(d)) || (r = rd5(d, d->r.d1, &ob)))
        return r;
    if (ob < 0x200)
        return err(d, NL_ERR, "exec: the stack is empty");
    if ((r = wr5(d, plevel(d, 0), ob)))
        return r;
    d->r.d1 = (d->r.d1 + 5) & M20;
    d->r.d = addd(d->r.d, 1);
    return probe_run(d, plevel(d, 0), d->r.d0);
}

/* bint v pushed on the HP: SAVPTR  LC(5) v  R0=C  PUSH# (a ROM constant or a new one, which may GC);
   I and the error level on the return stack (GC-safe; Insufficient Memory comes back there) */
static int push_bint(nl_dbg_t *d, unsigned long v)
{
    uint8_t c[40], pb[10];
    unsigned long b0 = d->r.b & M20, i = d->r.d0, be = b0;
    int n = jump(c, 0xF, R_SAVPTR), r;
    c[n++] = 3, c[n++] = 4;
    for (int k = 0; k < 5; k++)
        c[n++] = (uint8_t)(v >> 4 * k & 15);
    c[n++] = 1, c[n++] = 0, c[n++] = 8;
    n += jump(c + n, 0xF, R_PUSHNUM);
    n += tomark(d, c + n);
    put(pb, 0, 5, i), put(pb, 5, 5, plevel(d, 5));
    if ((r = room(d, 2, "no memory for the step (use Next: the HP collects garbage)")) ||
        (r = wq(d, (long)b0, pb, 10)))
        return r;
    d->r.b = seta(d->r.b, b0 + 10);
    d->r.d = addd(d->r.d, -2);
    d->r.p = 0, d->r.dec = 0;
    long pre = d->pre;
    d->pre = 22;
    d->cmode = 2;
    r = xrun(d, c, n, i);
    d->pre = pre;
    d->memgen++;
    d->steps--;
    if (r)
        return r;
    unsigned long b = d->r.b & M20;               /* (an allocation or a GC moves the return stack) */
    int ok = d->r.d0 != plevel(d, 5) + 10;      /* (an error: ERRJMP ran the error level's marker) */
    if (d->r.d0 == plevel(d, 5) + 10)
        b0 = (b - 5) & M20;
    else
        b0 = (b - 10) & M20;
    d->tmoved |= b0 != be;
    if ((r = rd5(d, b0, &d->r.d0)))             /* (a GC may have moved the stream) */
        return r;
    d->r.b = seta(d->r.b, b0);
    d->r.d = addd(d->r.d, (long)(b - b0) / 5);
    return ok ? NL_OK : err(d, NL_ERR, "no memory for the bint (Insufficient Memory)");
}

#define R_TEMPENV(d) RAMC(d, 0x80702UL) /* the first local frame: REL(5) next, protection, name/object pairs */
#define R_LOOPENV(d) RAMC(d, 0x80707UL) /* count, then protection index stop per loop (the first one first) */

int nl_dbg_rpl_dump(nl_dbg_t *d, int loops)
{
    uint8_t t[15], w[5 * 64];
    unsigned long e, off, prot;
    int r;
    if ((r = rpl_ok(d)) || (r = rd5(d, loops ? R_LOOPENV(d) : R_TEMPENV(d), &e)))
        return r;
    if (loops) {
        unsigned long cnt = 0;
        if (e && (r = rd5(d, e, &cnt)))
            return r;
        if (!e || !cnt)
            return err(d, NL_ERR, "no loops");
        if ((r = nl_dbg_read(d, (long)e + 5, 15, t)))
            return r;
        for (int k = 0; k < 3; k++)
            if ((r = push_bint(d, (unsigned long)get(t, 5 * k, 5))))
                return r;
        return NL_OK;
    }
    if (!e || (r = nl_dbg_read(d, (long)e, 10, t)))
        return e ? r : err(d, NL_ERR, "no local variables");
    off = (unsigned long)get(t, 0, 5), prot = (unsigned long)get(t, 5, 5);
    if (!off)
        return err(d, NL_ERR, "no local variables");
    long m = off > 10 ? (long)(off - 10) / 5 : 0;
    if (m > 64)
        return err(d, NL_ERR, "more than 32 local variables in the frame");
    if ((r = push_bint(d, prot)) || (r = rd5(d, R_TEMPENV(d), &e)))   /* (the frame may have moved) */
        return r;
    if ((d->r.d & M20) < (unsigned long)m + 2)
        return err(d, NL_ERR, "no memory to push the frame");
    if (m) {
        uint8_t f[5 * 64];
        if ((r = nl_dbg_read(d, (long)e + 10, 5 * m, f)))
            return r;
        for (long k = 0; k < m; k++)            /* the last slot pushed last: level 1 */
            memcpy(w + 5 * k, f + 5 * (m - 1 - k), 5);
        if ((r = wq(d, (long)(d->r.d1 - 5UL * (unsigned long)m), w, 5 * m)))
            return r;
        d->r.d1 = (d->r.d1 - 5UL * (unsigned long)m) & M20;
        d->r.d = addd(d->r.d, -m);
        d->memgen++;
    }
    return push_bint(d, (unsigned long)m);
}

static int at_loop(nl_dbg_t *d, int *yes)       /* PC at =Loop or the LOOP sequence */
{
    static const uint8_t lp[10] = { 1, 4, 2, 1, 6, 4, 8, 0, 8, 0xC };
    uint8_t c[10];
    int r = nl_dbg_read(d, (long)d->r.pc, 10, c);
    *yes = !r && (d->r.pc == R_LOOP(d) || !memcmp(c, lp, 10));
    return r;
}

static void to_rpl(nl_dbg_t *d)                 /* at a LOOP: I = D0 */
{
    d->rpl = 1;
    d->r.pc = R_LOOP(d), d->r.p = 0, d->r.dec = 0;
    finished(d);
}

/* ML: back at a LOOP with I at the start object's next (and the start's return depth): the
   program returned. RPL mode there, finished: going on would run the start object's tail, which
   purges nlDBG while the session still runs from it (Object In Use) */
static int ml_done(nl_dbg_t *d, int r)
{
    unsigned long dep;
    int yes;
    if (r || d->rpl || !d->rfin || d->r.d0 != d->rfin)
        return r;
    if ((r = at_loop(d, &yes)) || !yes || (r = rdepth(d, d->r.b & M20, &dep)) || dep != d->rfinb)
        return r;
    to_rpl(d);
    return NL_OK;
}

/* ML -> RPL: on until the inner loop takes the next object */
int nl_dbg_rpl_cont(nl_dbg_t *d)
{
    int r, yes;
    if (!d->live)
        return err(d, NL_ERR, "no debug session");
    if (d->rpl)
        return NL_OK;
    if ((r = at_loop(d, &yes)))
        return r;
    if (yes) {
        to_rpl(d);
        return NL_OK;
    }
    unsigned long i = d->mli, keep;
    if (d->mlafter) {                           /* (an embedded object: SKIPOB) */
        unsigned long ob;
        int emb;
        if ((r = slot(d, d->mli, &ob, &i, &emb)))
            return r;
    }
    if (i >= RAM0(d)) {                       /* I in RAM: the marker there, run at full speed */
        uint8_t code[7], old[5];
        unsigned long m = plevel(d, 0) - P_L0;
        if (!d->prb && (r = probe_init(d)))
            return r;
        if ((r = nl_dbg_read(d, (long)i, 5, old)) || (r = wr5(d, i, m)))
            return r;
        keep = (unsigned long)get(old, 0, 5);
        d->memgen++;
        d->tmoved = 1;
        d->cmode = 2;                           /* (back through the marker) */
        r = xrun(d, code, jump(code, 0xD, d->r.pc), i);
        if (r) {                                /* an error ended the session: the slot back (NLSRV), when it
                                                   still holds the marker (a GC may have moved the stream) */
            uint8_t now[5], k[5];
            int e = d->hp->hperr;
            if (!d->live && r == NL_EHP && !nl_read(d->hp, (long)i, 5, now) && get(now, 0, 5) == m) {
                put(k, 0, 5, keep);
                nl_write(d->hp, (long)i, k, 5);
            }
            d->hp->hperr = e;
            return r;
        }
        unsigned long at = (d->r.d0 - 5) & M20; /* (a GC may have moved the stream) */
        if ((r = wr5(d, at, keep)))
            return r;
        d->r.d0 = at;
        to_rpl(d);
        return NL_OK;
    }
    for (;;) {                                  /* I in ROM: Into until a LOOP (Cancel stops) */
        if (d->hp->cancel) {
            d->hp->cancel = 0;
            return err(d, NL_ECANCEL, "stopped before the inner loop (still ML)");
        }
        if ((r = step(d, 1)) || (r = at_loop(d, &yes)))
            return r;
        if (yes)
            break;
    }
    to_rpl(d);
    return NL_OK;
}

/* [a] for nl_dbg_rpl_kind: ROM words (rom_fixed) read once */
static int rd5k(nl_dbg_t *d, unsigned long a, unsigned long *v)
{
    a &= M20;
    int k = rom_fixed(d, a, 5);
    for (int i = 0; k && i < d->kcn; i++)
        if (d->kca[i] == a) {
            *v = d->kcv[i];
            return NL_OK;
        }
    int r = rd5(d, a, v);
    if (!r && k) {
        int i = d->kcn < 64 ? d->kcn++ : (int)(a % 64);
        d->kca[i] = a, d->kcv[i] = *v;
    }
    return r;
}

/* the next object: a slot holding a prolog is an embedded object; else the pointer's target, whose
   first word is a prolog ([p] = PRLG: its type) or the address of its machine code (a primitive) */
int nl_dbg_rpl_kind(nl_dbg_t *d, int *kind, unsigned long *ob)
{
    unsigned long v, pv, pp, i = d->r.d0;
    int r, n;
    *kind = NL_NK_NONE, *ob = 0;
    if (!d->live || !d->rpl || d->bad || d->errn || d->fin)
        return NL_OK;
    if ((r = rd5(d, i, &v)))
        return r;
    if (v == R_SEMI || (M49(d) && i == R49_FLASHRET)) {
        *kind = NL_NK_SEMI;
        return NL_OK;
    }
    if ((r = rd5k(d, v, &pv)))
        return r;
    if (M49(d) && (v == R49_DOFLASHP || (pv == R49_STUB && v < 0x40000UL))) {
        *kind = NL_NK_FPTR, *ob = v == R49_DOFLASHP ? i : v;
        return NL_OK;
    }
    int emb = pv == R_PRLG;
    unsigned long p = emb ? v : pv;
    *ob = emb ? i : v;
    if (!emb) {
        int c = tab_find(d, v, &n), ev = c == T_DISP || c == T_ENCK || c == T_RPITE || c == T_WRAP || v == R_EVAL ||
                v == R_COLAEVAL(d) || v == R_REVAL || v == R_COMPEVAL(d) || v == R_2ATREVAL(d) || v == R_3ATREVAL(d) ||
                v == R_RSKPEVAL(d);
        for (size_t k = 0; k < sizeof wraps / sizeof *wraps; k++)
            ev |= v == ROM(d, wraps[k]);
        if (ev) {
            *kind = NL_NK_EVAL;
            return NL_OK;
        }
        if ((r = rd5k(d, p, &pp)))
            return r;
        if (pp != R_PRLG) {
            *kind = NL_NK_PRIM;
            return NL_OK;
        }
    }
    *kind = p == R_DOCOL ? NL_NK_RPL : p == R_DOCODE ? NL_NK_CODE : p == R_DOIDNT ? NL_NK_ID :
            p == R_DOLAM ? NL_NK_LAM : p == R_DOROMP ? NL_NK_ROMP : NL_NK_DATA;
    return NL_OK;
}

/* ML -> RPL at the inner loop (PC = =Loop), RPL -> ML: PC = =Loop (the next object's LOOP); machine code
   next (a primitive, a code object): at its first instruction, as the inner loop leaves it */
int nl_dbg_rpl_mode(nl_dbg_t *d, int on)
{
    if (!d->live)
        return err(d, NL_ERR, "no debug session");
    if (on && d->r.pc != R_LOOP(d))
        return err(d, NL_ERR, "RPL steps start at the inner loop (PC = Loop)");
    if (!on && (d->bad || d->errn))
        return err(d, NL_ERR, "the RPL state is lost: Abort");
    int k = 0, r;
    unsigned long ob = 0;
    if (!on && (r = nl_dbg_rpl_kind(d, &k, &ob)))
        return r;
    unsigned long rc = 0, rpro = 0;
    if (!on && k == NL_NK_ROMP && ((r = hp_recall(d, ob, R_ROMPTRAT, &rc)) || (rc && (r = rd5(d, rc, &rpro)))))
        return r;                               /* the command (a covered port's: ROMPTR@'s copy) */
    d->rpl = on;
    if (!on)
        d->r.pc = R_LOOP(d), d->r.p = 0, d->r.dec = 0, d->mli = d->r.d0, d->mlafter = 0;
    if (!on && (k == NL_NK_PRIM || k == NL_NK_CODE)) {
        unsigned long v, nx, o, pc;             /* LOOP: A=DAT0 A  D0=D0+5  PC=(A) */
        int emb;
        if ((r = rd5(d, d->r.d0, &v)) || (r = slot(d, d->r.d0, &o, &nx, &emb)) || (r = rd5(d, v, &pc)))
            return r;
        d->r.a = seta(d->r.a, k == NL_NK_CODE ? ob : v);
        d->r.d0 = nx;                           /* (an embedded code object: PRLG skipped it) */
        d->r.pc = pc;
        if (k == NL_NK_CODE) {                  /* DOCODE done too: C=A+10, HS=0 0, its body */
            d->r.pc = (ob + 10) & M20;
            d->r.c = seta(d->r.c, (ob + 10) & M20);
            d->r.hst &= ~1;
        }
        d->mli = nx;                            /* back in RPL: the object after it */
    }
    if (rc) {                                   /* ROMPTR: as LOOP on a pointer to its command */
        unsigned long nx, o;
        int emb;
        if ((r = slot(d, d->r.d0, &o, &nx, &emb)))
            return r;
        d->r.a = seta(d->r.a, rc);
        d->r.d0 = d->mli = nx;
        d->r.pc = rpro;                         /* a secondary: DOCOL, its first object next */
        if (rpro == R_DOCOL)
            d->mli = (rc + 5) & M20;
        if (rpro == R_DOCODE) {                 /* a code object: DOCODE done too, its body */
            d->r.pc = (rc + 10) & M20;
            d->r.c = seta(d->r.c, (rc + 10) & M20);
            d->r.hst &= ~1;
        }
        d->ent_romp = ob, d->ent_ob = rc, d->entn++;
    }
    return NL_OK;
}

/* ---- hooks: full-speed stops for Go ----
 * Compiled: GOSBVL =nlHOOK = Jazz DB's RAM vector (GX, HP49G #806A0; SX #70520), anywhere (also in a
 * covered port's copy): for the session the vector is GOVLNG dbHook (dbHook = RTN, NOP4 for a Go: into
 * dbCatch; the stop is after it: 2 RSTK levels), its old 7 nibbles back at the end; added to hk[] when
 * hit. Set by the PC: RPL a pointer slot of the started object's streams (the marker, 5 nibbles), ML
 * an instruction of one of its code objects (GOVLNG to its stub, 7: no jump into them, the stop is
 * at it; 1 RSTK level, also over a compiled one of the started object once known); written in only
 * for a Go (the original code runs between). Only pointer slots: an embedded object a case word
 * skips would be skipped as 5 nibbles. */
#define HOOKN 7
typedef struct { unsigned long a; long n; } span_t;
typedef struct {
    unsigned long sl[2048]; uint8_t se[2048]; int ns;   /* stream slots (se: embedded) */
    span_t co[64]; int nco;                             /* code objects */
} tree_t;

static void walk(const uint8_t *b, long len, long o, unsigned long base, tree_t *t, int depth)
{
    while (o + 5 <= len) {
        unsigned long w = (unsigned long)get(b, (int)o, 5);
        long sz;
        int e = w != R_SEMI && !nl_obsize(b, len, o, &sz, NULL);
        if (t->ns < 2048)
            t->sl[t->ns] = (base + (unsigned long)o) & M20, t->se[t->ns++] = (uint8_t)e;
        if (w == R_SEMI)
            return;
        if (e && w == R_DOCOL && depth < 32)
            walk(b, o + sz, o + 5, base, t, depth + 1);
        if (e && w == R_DOCODE && t->nco < 64)
            t->co[t->nco].a = (base + (unsigned long)o) & M20, t->co[t->nco++].n = sz;
        o += e ? sz : 5;
    }
}

/* the program at ob, read whole (16 K nibbles at most): its slots and code objects; *b kept */
static int tree(nl_dbg_t *d, unsigned long ob, tree_t *t, uint8_t **bp, long *szp)
{
    uint8_t *b = NULL;
    long len = 256, sz = 0;
    int r = NL_OK;
    t->ns = t->nco = 0;
    *bp = NULL, *szp = 0;
    for (;;) {
        if (ob + (unsigned long)len > 0x100000UL)
            len = (long)(0x100000UL - ob);
        uint8_t *nb = realloc(b, (size_t)len + 22);
        if (!nb) {
            free(b);
            return err(d, NL_ENOMEM, "out of memory");
        }
        b = nb;
        if (len < 10 || (r = nl_dbg_read(d, (long)ob, len, b)))
            break;
        unsigned long pro = (unsigned long)get(b, 0, 5);
        if (pro != R_DOCOL && pro != R_DOCODE)
            break;
        int k = nl_obsize(b, len, 0, &sz, NULL);
        if (!k && sz > len) {               /* a code object: its length field, not yet read whole */
            if (sz > 16384 || ob + (unsigned long)sz > 0x100000UL)
                break;
            len = sz;
            continue;
        }
        if (!k) {
            memset(b + sz, 0, 22);
            if (pro == R_DOCOL)
                walk(b, sz, 5, ob, t, 0);
            else
                t->co[0].a = ob, t->co[0].n = sz, t->nco = 1;
            *bp = b, *szp = sz;
            return NL_OK;
        }
        if (k != NL_ERR || len >= 16384 || ob + (unsigned long)len >= 0x100000UL)
            break;
        len *= 2;
    }
    free(b);
    return r;
}

/* each instruction start of a code object (n nibbles at b, at address a): f(pc, in) */
static void each_ins(const uint8_t *b, unsigned long a, long n, void (*f)(void *, unsigned long, const nl_ins_t *),
                     void *u)
{
    for (unsigned long pc = a + 10; pc < a + (unsigned long)n;) {
        nl_ins_t in;
        nl_sat_decode(b + (pc - a), pc, &in);
        if (in.len < 1 || in.cls == NL_I_BAD)
            return;
        f(u, pc, &in);
        pc += (unsigned long)in.len;
    }
}

struct scan_u { nl_dbg_t *d; unsigned long a; int start, into; };
static void spanchk_f(void *u, unsigned long pc, const nl_ins_t *in)
{
    struct scan_u *s = u;
    s->start |= pc == s->a;
    if (in->target >= 0 && (in->cls == NL_I_TEST || in->cls == NL_I_JUMP || in->cls == NL_I_JUMPC ||
        in->cls == NL_I_CALL) && (unsigned long)in->target > s->a && (unsigned long)in->target < s->a + HOOKN)
        s->into = 1;
}

/* hook i's stub: RSTK=C  C=PC  GOTO dbStb (10 nibbles) */
static void stub(const nl_dbg_t *d, int i, uint8_t *o)
{
    static const uint8_t t[7] = { 0, 6, 8, 1, 0xB, 5, 6 };
    unsigned long off = ((unsigned long)d->catchp - 14 - (STUBP(d, i) + 7)) & 0xFFF;
    memcpy(o, t, 7);
    for (int k = 0; k < 3; k++)
        o[7 + k] = (uint8_t)(off >> (4 * k) & 15);
}

/* the jump written over hook i (ML): GOVLNG its stub */
static int stubjmp(const nl_dbg_t *d, int i, uint8_t *o)
{
    return jump(o, 0xD, STUBP(d, i));
}

/* the vector to dbHook for the session; at the end Jazz's GOVLNG or a return back, else a RTN */
int nl_dbg_hook_on(nl_dbg_t *d)
{
    uint8_t hk[HOOKN];
    int r;
    d->nhk = 0;
    if ((r = nl_dbg_read_nc(d, (long)VEC(d), HOOKN, d->vsave)))
        return r;
    jump(hk, 0xD, HOOKP(d));
    if (!(d->vsave[0] == 8 && d->vsave[1] == 0xD) && !(d->vsave[0] == 0 && d->vsave[1] <= 1))
        d->vsave[0] = 0, d->vsave[1] = 1;       /* neither Jazz's GOVLNG nor a return (00 RTNSXM, 01 RTN):
                                                   a RTN at the end, so a compiled hook does nothing then */
    else if (!memcmp(d->vsave, hk, HOOKN))      /* (a session that never ended) */
        d->vsave[0] = 0, d->vsave[1] = 1;
    if ((r = wq(d, (long)VEC(d), hk, HOOKN)) || (r = pw_flush(d)))
        return r;
    d->von = 1;
    return NL_OK;
}

/* a at ob's program: 0 RPL slot, 1 ML instruction, -1 not in it; *why: why it can't hold a hook */
static int hook_in(nl_dbg_t *d, unsigned long ob, unsigned long a, const char **why, int *rr)
{
    tree_t *t = malloc(sizeof *t);
    uint8_t *b;
    long sz;
    int ml = -1;
    *rr = NL_OK;
    if (!t)
        return *rr = err(d, NL_ENOMEM, "out of memory"), -1;
    if ((*rr = tree(d, ob, t, &b, &sz)) || !b || a < ob || a >= ob + (unsigned long)sz) {
        free(b);
        free(t);
        return -1;
    }
    for (int j = 0; j < t->ns && ml < 0; j++)
        if (t->sl[j] == a) {
            if (t->se[j])
                *why = "an embedded object (a case word may skip it): only a stream line holding a pointer";
            ml = 0;
        }
    for (int j = 0; j < t->nco && ml < 0; j++)
        if (a >= t->co[j].a + 10 && a + HOOKN <= t->co[j].a + (unsigned long)t->co[j].n) {
            struct scan_u s = { d, a, 0, 0 };
            each_ins(b + (t->co[j].a - ob), t->co[j].a, t->co[j].n, spanchk_f, &s);
            if (!s.start)
                *why = "not an instruction start";
            else if (s.into)
                *why = "a jump lands in the 7 nibbles the hook takes";
            ml = 1;
        }
    free(b);
    free(t);
    return ml;
}

/* a hook set by the PC: an RPL stream line holding a pointer or an ML instruction of the started
   object (not in programs it calls: compile GOSBVL =nlHOOK in there) */
int nl_dbg_hook_add(nl_dbg_t *d, unsigned long a, const char **why)
{
    int r, ml;
    *why = NULL;
    a &= M20;
    for (int i = 0; i < d->nhk; i++)
        if (d->hk[i].a == a)
            return NL_OK;
    if (d->nhk == NL_DBG_HOOKN)
        return *why = "32 hooks at most", NL_OK;
    ml = hook_in(d, d->sob, a, why, &r);
    if (r)
        return r;
    if (ml < 0 && !*why)
        *why = "not a stream line or an instruction of the debugged program (in a program it calls: "
               "compile GOSBVL =nlHOOK in)";
    for (int i = 0; ml == 1 && !*why && i < d->nhk; i++)
        if (d->hk[i].ml && !(d->hk[i].a >= a + HOOKN || d->hk[i].a + HOOKN <= a))
            *why = "too close to another hook (7 nibbles each)";
    if (*why)
        return NL_OK;
    d->hk[d->nhk].a = a, d->hk[d->nhk].ml = (uint8_t)ml, d->hk[d->nhk].comp = 0, d->hk[d->nhk].own = 0;
    d->hk[d->nhk].hits = 0;
    d->nhk++;
    return NL_OK;
}

int nl_dbg_hook_del(nl_dbg_t *d, unsigned long a)
{
    for (int i = 0; i < d->nhk; i++)
        if (d->hk[i].a == (a & M20) && !d->hk[i].comp) {
            d->hk[i] = d->hk[--d->nhk];
            return 1;
        }
    return 0;
}

static int fin_slot(nl_dbg_t *d, unsigned long *fs)    /* where the program returns to the start */
{
    unsigned long t;
    int r;
    if (!d->rpush)
        return *fs = d->rfin, NL_OK;
    if ((r = rd5(d, R_TEMPTOP(d), &t)))
        return r;
    return rd5(d, (t + d->rfinb) & M20, fs);
}

/* the set hooks and the finish slot back (raw: through NLSRV after the session ended) */
static int hgo_back(nl_dbg_t *d, int raw)
{
    uint8_t hk[HOOKN], now[HOOKN];
    unsigned long m = plevel(d, 0) - P_L0;
    int r = NL_OK, e = d->hp->hperr;
    for (int i = 0; i < d->fn && !r; i++) {
        int ml = d->fml & 1ULL << i, w = ml ? HOOKN : 5;
        if (ml)
            stubjmp(d, d->fh[i], hk);
        r = raw ? nl_read(d->hp, (long)d->fa[i], w, now) : nl_dbg_read(d, (long)d->fa[i], w, now);
        if (r || (ml ? memcmp(now, hk, HOOKN) : get(now, 0, 5) != m))
            continue;
        uint8_t o[HOOKN];
        put(o, 0, 5, d->fk[i] & M20);
        put(o, 5, 2, d->fk[i] >> 20);
        r = raw ? nl_write(d->hp, (long)d->fa[i], o, w) : wq(d, (long)d->fa[i], o, w);
    }
    d->fn = 0;
    if (raw)
        d->hp->hperr = e;
    return r || raw ? (raw ? NL_OK : r) : pw_flush(d);
}

/* Go can stop at hooks now: live, no error pending, not finished, the way back a RAM pointer slot */
int nl_dbg_hgo_can(nl_dbg_t *d)
{
    unsigned long fs, fk, pv;
    if (!d->live || d->bad || d->errn || d->fin || fin_slot(d, &fs) || rd5(d, fs, &fk) || rd5k(d, fk, &pv))
        return 0;
    return fs >= RAM0(d) && pv != R_PRLG;
}

int nl_dbg_hgo(nl_dbg_t *d, int *hit)
{
    static const uint8_t loop[10] = { 1, 4, 2, 1, 6, 4, 8, 0, 8, 0xC };  /* A=DAT0 A  D0=D0+5  PC=(A) */
    static const uint8_t nop4[4] = { 6, 3, 0, 0 }, rtn[4] = { 0, 1, 0, 0 };
    uint8_t hk[HOOKN], code[HOOKN], o[HOOKN], sb[10];
    unsigned long fs, fk, pv, m;
    int r;
    *hit = -2;
    d->hgh = -1;
    if (!d->live || d->bad || d->errn || d->fin)
        return err(d, NL_ERR, "go: not now (the RPL state is lost, an error is pending or the program finished)");
    for (int k = 0; k < 8; k++) {               /* not on or inside a set hook: its code runs first */
        unsigned long at = d->rpl ? d->r.d0 : d->r.pc;
        int in = 0;
        for (int i = 0; i < d->nhk; i++)
            in |= (!d->hk[i].comp || d->hk[i].own) && (d->hk[i].ml ? !d->rpl && at - d->hk[i].a < HOOKN : d->rpl && at == d->hk[i].a);
        if (!in)
            break;
        if ((r = d->rpl ? nl_dbg_rpl_into(d) : nl_dbg_into(d)))
            return r;
        if (d->fin || d->errn || d->bad || !d->live)
            return *hit = -1, NL_OK;
    }
    if ((r = fin_slot(d, &fs)) || (r = rd5(d, fs, &fk)) || (r = rd5k(d, fk, &pv)))
        return r;
    if (fs < RAM0(d) || pv == R_PRLG)
        return err(d, NL_ERR, "go: the program's way back is not a RAM pointer slot (Release instead)");
    if (!d->prb && (r = probe_init(d)))
        return r;
    m = plevel(d, 0) - P_L0;
    d->fn = 0, d->fml = 0;
    for (int i = 0; i < d->nhk; i++) {          /* the set hooks in (their originals kept) */
        if (d->hk[i].comp && !d->hk[i].own)
            continue;
        int w = d->hk[i].ml ? HOOKN : 5;
        if ((r = nl_dbg_read(d, (long)d->hk[i].a, w, o)))
            return r;
        d->fa[d->fn] = d->hk[i].a, d->fh[d->fn] = i;
        d->fk[d->fn] = (unsigned long)get(o, 0, 5) | (w == HOOKN ? (unsigned long)get(o, 5, 2) << 20 : 0);
        d->fml |= (unsigned long long)d->hk[i].ml << d->fn;
        d->fn++;
    }
    d->fa[d->fn] = fs, d->fh[d->fn] = -1, d->fk[d->fn++] = fk;     /* and the finish slot */
    for (int i = 0; i < d->fn && !r; i++)       /* ML: the stub, then the jump to it */
        if (d->fml & 1ULL << i) {
            stub(d, d->fh[i], sb);
            stubjmp(d, d->fh[i], hk);
            if (!(r = wq(d, (long)STUBP(d, d->fh[i]), sb, 10)))
                r = wq(d, (long)d->fa[i], hk, HOOKN);
        } else
            r = wr5(d, d->fa[i], m);
    if (r || (r = wq(d, (long)HOOKP(d), nop4, 4)))     /* dbHook armed */
        return r;
    int own0 = rown(d);
    d->memgen++;
    d->tmoved = 1;
    d->cmode = 0;                               /* (the hooks: dbCatch; the markers: dbMark, told apart below) */
    long pre = d->pre;
    d->pre = 22;
    if (d->rpl)
        d->r.p = 0, d->r.dec = 0, r = xrun(d, loop, 10, d->r.d0);
    else
        r = xrun(d, code, jump(code, 0xD, d->r.pc), d->r.pc);
    d->pre = pre;
    if (r) {
        if (!d->live && r == NL_EHP)            /* an error ended the session (nldbgs trapped it) */
            hgo_back(d, 1);
        return r;
    }
    nl_regs_t t;
    unpack(&t, d->hb, 0);                       /* as saved: a hook = C.A (then its return: the vector's) */
    int h = -1, slot = -1, sh = 0;
    unsigned long sc = (unsigned long)(t.c & M20) - STUBP(d, 0) - 6;
    for (int i = 0; i < d->fn; i++)             /* a stub's: C.A = the stub + 6, D0 at it */
        if (d->fml & 1ULL << i && sc == STUBP(d, d->fh[i]) - STUBP(d, 0))
            h = d->fh[i], sh = 1;
    for (int i = 0; h < 0 && i < d->nhk; i++)  /* the vector's (2 levels) */
        if (d->hk[i].comp && t.rstk[1] == ((d->hk[i].a + HOOKN) & M20))
            h = i;
    for (int i = 0; h < 0 && i < d->nhk; i++)
        if (!d->hk[i].ml && (t.c & M20) == ((d->hk[i].a + 5) & M20))
            h = i;
    if (h < 0 && d->nhk < NL_DBG_HOOKN && t.rstk[1] >= 7) {   /* a compiled hook: GOSBVL =nlHOOK before
                                                   the return (added; its hits counted from here) */
        uint8_t at[HOOKN], vc[HOOKN];
        unsigned long a = (t.rstk[1] - HOOKN) & M20;
        jump(vc, 0xF, VEC(d));
        if ((r = nl_dbg_read_nc(d, (long)a, HOOKN, at)))
            return r;
        if (!memcmp(at, vc, HOOKN)) {           /* own: in the started object (later Gos: its stub) */
            const char *why = NULL;
            int own = hook_in(d, d->sob, a, &why, &r) == 1 && !why;
            if (r)
                return r;
            d->hk[d->nhk].a = a, d->hk[d->nhk].ml = 1, d->hk[d->nhk].comp = 1, d->hk[d->nhk].own = (uint8_t)own;
            d->hk[d->nhk].hits = 0;
            h = d->nhk++;
        }
    }
    if (h < 0 && (t.c & M20) == ((fs + 5) & M20))
        slot = 1;
    d->rsfull = 0;
    if (h >= 0 && d->hk[h].ml) {                /* xrun took level 1 as C.A */
        d->rsfull = t.rstk[7] != 0;             /* 8 levels with the hook's: deeper ones may be lost */
        if (sh) {                               /* D0 in the stub */
            uint8_t v[5];
            if ((r = nl_dbg_read_nc(d, (long)(t.c & M20), 5, v)))
                return r;
            d->r.d0 = (unsigned long)get(v, 0, 5);
        } else {                                /* the vector's: the return next */
            memmove(d->r.rstk, d->r.rstk + 1, 7 * sizeof *d->r.rstk);
            d->r.rstk[7] = 0;
        }
        d->r.pc = d->hk[h].comp ? (d->hk[h].a + HOOKN) & M20 : d->hk[h].a;
        d->rpl = 0;
    } else if (h >= 0 || slot > 0) {            /* a marker: RPL at the inner loop, I = the slot */
        d->r = t;
        d->r.d0 = h >= 0 ? d->hk[h].a : fs;
        d->rpl = 1;
        d->r.pc = R_LOOP(d), d->r.p = 0, d->r.dec = 0;
    } else {
        d->bad = 1;
        d->fn = 0;
        return err(d, NL_ERR, "go came back in a way the debugger can't follow: Abort");
    }
    d->rjunk = 0;
    int dep = rown(d);
    d->rjunk = dep > own0 ? dep - own0 : 0;
    if (h >= 0)
        d->hk[h].hits++, d->hgh = h, d->hga = d->hk[h].a;
    *hit = h;
    return wq(d, (long)HOOKP(d), rtn, 2);       /* dbHook a no-op again */
}

int nl_dbg_hgo_end(nl_dbg_t *d)
{
    unsigned long fs;
    int r = NL_OK;
    if (d->fn && !(r = fin_slot(d, &fs)))       /* (the finish slot where it is now) */
        d->fa[d->fn - 1] = fs;
    for (int i = 0; i + 1 < d->fn; i++)         /* the hooks where they are now (anchors: a GC moved them) */
        d->fa[i] = d->hk[d->fh[i]].a;
    if (d->hgh >= 0 && d->hk[d->hgh].a != d->hga) {     /* the stop too */
        unsigned long dl = d->hk[d->hgh].a - d->hga;
        if (d->rpl)
            d->r.d0 = (d->r.d0 + dl) & M20;
        else
            d->r.pc = (d->r.pc + dl) & M20;
        d->hga = d->hk[d->hgh].a;
    }
    if (!r)
        r = hgo_back(d, 0);
    if (!r && d->rpl && !d->fin)
        finished(d);
    return r;
}

/* the vector's 7 nibbles back (raw: the session ended already, through NLSRV) */
int nl_dbg_hook_out(nl_dbg_t *d, int raw)
{
    int r = NL_OK, e = d->hp->hperr;
    if (d->von)
        r = raw ? nl_write(d->hp, (long)VEC(d), d->vsave, HOOKN) : wq(d, (long)VEC(d), d->vsave, HOOKN);
    d->von = 0;
    d->nhk = 0;
    if (raw)
        d->hp->hperr = e;
    return r || raw ? (raw ? NL_OK : r) : pw_flush(d);
}

/* ---- session ---- */
int nl_dbg_start(nl_dbg_t *d, nl_t *hp, const uint8_t *pre, long npre, int rpl)
{
    long v[4] = { -1, -1, nl__bau(hp->rate), -1 }, n;
    uint8_t *code, *obj, hello[5], b[NL_DBG_BLKN], a[5], c[20];
    int r;
    memset(d, 0, sizeof *d);
    d->hp = hp;
    if ((r = nl_code4(hp->wmodel, "nldbgs", v, &code, &n, hp->msg)))
        return r;
    obj = code;
    d->elen = 0;                                /* the engine (nldbgs' code object): its length */
    for (long k = 5; k + 10 <= n && !d->elen; k += 5)
        if (get(code + k, 0, 5) == 0x02DCC)
            d->elen = (long)get(code + k, 5, 5) + 5;
    if (npre) {                                 /* :: pre nldbgs ; */
        if (!(obj = malloc((size_t)(n + npre + 10 + 1)))) {   /* (+1: nl_num_nibs writes 6) */
            free(code);
            return err(d, NL_ENOMEM, "out of memory");
        }
        nl_num_nibs(0x02D9D, obj);
        memcpy(obj + 5, pre, (size_t)npre);
        memcpy(obj + 5 + npre, code, (size_t)n);
        nl_num_nibs(0x0312B, obj + 5 + npre + n);
        n += npre + 10;
        free(code);
    }
    nl_tlog("start: put %ld nibbles", n);
    nl_hold(hp);
    r = nl_upload(hp, obj, n, 1, NULL);         /* (compressed where it pays: the engine's data is zeros) */
    free(obj);
    if (r || (r = nl__frame(hp, 'E', NULL, 0)))
        return r;
    hp->nocancel = 0;
    if ((r = nl__status(hp, 20.0)) || (r = nl__data(hp, 5, hello)))
        return r;                               /* NL_EHP: the start object failed (no engine) */
    nl_tlog("start: engine up");
    d->base = (long)get(hello, 0, 5) + HELLO_BASE;
    d->catchp = (long)get(hello, 0, 5) - HELLO_CATCH;
    d->live = 1;
    if ((r = nl_dbg_read(d, d->base, NL_DBG_BLKN, b)))
        return r;
    unpack(&d->r, b, 1);
    memcpy(d->hb, b, NL_DBG_BLKN);
    put(c, 0, 5, d->r.d1);                      /* the entry context Abort restores; nonzero: the */
    put(c, 5, 5, d->r.b & M20);                 /* engine's later catches are no longer the first */
    put(c, 10, 5, d->r.d & M20);
    put(c, 15, 5, d->r.d0);
    if ((r = nl_dbg_write(d, d->base + O_CTX, c, 20)))
        return r;
    {                                           /* dbCatch where this build expects it (RSTK=C, 06): an
                                                   engine of another layout would make the first step
                                                   jump into the wrong code (a crash): Abort instead */
        uint8_t k[2];
        if ((r = nl_dbg_read(d, d->catchp, 2, k)))
            return r;
        if (k[0] != 0 || k[1] != 6) {
            nl_dbg_abort(d);
            return err(d, NL_ERR, "the debugger engine does not fit this NibLink (catch offset): aborted");
        }
    }
    /* entered from RPL: the RSTK holds only leftovers of earlier ML (RPL never pops it). Kept (code
       may pass values that way), but not counted by rstk_ok */
    d->rjunk = 8;
    rown(d);                                    /* (clamps it to the levels there) */
    if (M49(d) && (r = rd5(d, R49_CURBANK2, &d->sw0)))
        return r;
    d->pre = 22;
    if ((r = nl_dbg_read(d, (long)d->r.d1, 5, a)))
        return r;
    unsigned long ob = (unsigned long)get(a, 0, 5), pro;
    d->sob = ob;
    if ((r = nl_dbg_read(d, (long)ob, 5, a)))
        return r;
    pro = (unsigned long)get(a, 0, 5);
    d->r.a = seta(d->r.a, ob);                  /* EVAL: A=DAT1 A  D1=D1+5  D=D+1 A  PC=(A) */
    d->r.d1 = (d->r.d1 + 5) & M20;
    d->r.d = seta(d->r.d, (unsigned long)(d->r.d + 1));
    if (pro == 0x02DCC) {                       /* DOCODE done too: D-1 D+1, HS=0 0, C=A+10, RTN */
        d->r.pc = (ob + 10) & M20;
        d->r.c = seta(d->r.c, (ob + 10) & M20);
        d->r.hst &= ~1;
    } else if (pro == R_DOCOL && rpl) {         /* RPL mode: as DOCOL, the start object's stream pushed */
        unsigned long b = d->r.b & M20;
        if ((r = room(d, 1, "no memory to start the RPL session (a GC on the HP, then again)")) ||
            (r = wr5(d, b, d->r.d0)))
            return r;
        d->rfin = d->r.d0;
        if ((r = rdepth(d, b, &d->rfinb)))
            return r;
        d->r.b = seta(d->r.b, b + 5);
        d->r.d = addd(d->r.d, -1);
        d->r.d0 = (ob + 5) & M20;
        d->r.pc = R_LOOP(d);
        d->rpl = 1;
        d->rpush = 1;
    } else
        d->r.pc = pro;                          /* the prolog (a PCO: its body) */
    d->steps = 0;
    if (!d->rpl) {                              /* ML: its LOOP takes the start object's next, */
        d->mli = d->r.d0, d->mlafter = 0;       /* which purges nlDBG: finished there */
        d->rfin = d->r.d0;
        if ((r = rdepth(d, d->r.b & M20, &d->rfinb)))
            return r;
    }
    return nl_dbg_setregs(d);
}

int nl_dbg_go(nl_dbg_t *d)
{
    uint8_t b[O_XB + 7];
    int r;
    if (!d->live)
        return err(d, NL_ERR, "no debug session");
    if (d->rpl && d->errn) {                    /* the error again, for real: ERRJMP from level 0 */
        if ((r = wr5(d, plevel(d, 0), R_ERRJMP)))
            return r;
        d->r.d0 = plevel(d, 0);
    }
    if (d->rpl)
        d->r.pc = R_LOOP(d), d->r.p = 0, d->r.dec = 0;
    pack(&d->r, b);
    tramp(&d->r, b + NL_DBG_BLKN);
    jump(b + O_XB, 0xD, d->r.pc);
    d->cn = 0;
    rc_ram_gone(d);
    if ((r = wq(d, d->base, b, O_XB + 7)) || (r = pw_flush(d)) || (r = nl__frame(d->hp, 'G', NULL, 0)) ||
        (r = nl__status(d->hp, 2.0)))
        return r;
    d->live = 0;
    d->hp->late = 1;            /* E's reply comes when the debuggee is back in the server */
    return NL_OK;
}

int nl_dbg_abort(nl_dbg_t *d)
{
    int r;
    if (!d->live)
        return err(d, NL_ERR, "no debug session");
    /* the engine restores the entry context (oCTX: D1 B D D0); an allocation or a GC since moved the
       return stack with TEMPOB: B at its depth above TEMPTOP again, D by as much; an RPL start's I from
       the slot it pushed there (a GC updates it) */
    uint8_t c[20];
    unsigned long t;
    if ((r = nl_dbg_read(d, d->base + O_CTX, 20, c)) || (r = rd5(d, R_TEMPTOP(d), &t)))
        return r;
    unsigned long be = (unsigned long)get(c, 5, 5), bn = (t + d->rfinb) & M20, i = (unsigned long)get(c, 15, 5), sw;
    if (M49(d) && d->sw0 && !(r = rd5(d, R49_CURBANK2, &sw)) && sw != d->sw0)
        r = hp_bank(d, d->sw0, d->r.b & M20);   /* (HP49G: the start's flash bank back in view 2;
                                                   above B: bn holds the start's I) */
    if (r)
        return r;
    if (d->rpush && (r = d->fin ? (i = d->r.d0, 0) : rd5(d, bn, &i)))
        return r;
    put(c, 5, 5, bn);
    int kill = d->rpl && d->r.pc == R_LOOP(d) && !d->errn && !d->bad, drop1 = getenv("NL_DBG_DROP1") != NULL;
                                                /* (drop1, tests: level 1 taken as one into nlDBG) */
    if (kill) {                                 /* a level that points into :0:nlDBG (ROM internals stepped,
                                                   e.g. GETVLIST in ->) keeps it "in use": its purge fails
                                                   (#9). Such levels (the debugger's, not the program's
                                                   data) are dropped. (64 levels, to the 00000; the entry
                                                   stack instead left a broken stack, the program having
                                                   written over its slots) */
        uint8_t s[5 * 64], w[5 * 64];
        int n = 0, m = 0;
        if ((r = nl_dbg_read(d, (long)(d->r.d1 & M20), sizeof s, s)))
            return r;
        for (; n < 64; n++) {
            unsigned long p = (unsigned long)get(s, 5 * n, 5);
            if (!p)
                break;
            if (!((long)p >= d->base + DB_END - d->elen && (long)p < d->base + DB_END) && !(drop1 && !n))
                put(w, 5 * m++, 5, p);
        }
        if (n == 64)                            /* (no 00000 within 64 levels: not a stack we know) */
            kill = 0;
        else if (m < n) {                       /* the rest moved up to the 00000; D1, D follow */
            unsigned long d1 = (d->r.d1 + 5UL * (unsigned long)(n - m)) & M20;
            if (m && (r = wq(d, (long)d1, w, 5 * m)))
                return r;
            d->r.d1 = d1;
            d->r.d = addd(d->r.d, n - m);
        }
    }
    if (kill) {                                 /* (an error pending: half unwound,
                                                   Abort drops it: the stack as before) */
                                                /* Kill (as the HP's KILL): the data stack as the program
                                                   left it (the entry depth would show slots it overwrote:
                                                   3 DUP * -> "2: 9 1: 3"); D follows D1 and the entry B */
        put(c, 0, 5, d->r.d1 & M20);
        if (d->fin) {                           /* finished: its return popped the start slot, all of
                                                   B D D1 I are the server's again (as Go) */
            put(c, 5, 5, d->r.b & M20);
            put(c, 10, 5, d->r.d & M20);
        } else
            put(c, 10, 5, (unsigned long)((long)(d->r.d & M20) + ((long)(d->r.b & M20) - (long)bn) / 5) & M20);
        d->killed = 1;
    } else {                                    /* ML mode: D1 need not be the stack: the entry stack */
        put(c, 10, 5, (unsigned long)((long)get(c, 10, 5) - ((long)bn - (long)be) / 5) & M20);
        d->killed = 0;
    }
    put(c, 15, 5, i);
    if ((r = wq(d, d->base + O_CTX, c, 20)))
        return r;
    if ((r = pw_flush(d)) || (r = nl__frame(d->hp, 'A', NULL, 0)) || (r = nl__status(d->hp, 2.0)))
        return r;
    d->live = 0;
    return nl__status(d->hp, 30.0);     /* E done: the start object purged nlDBG */
}

int nl_dbg_bank(nl_dbg_t *d)
{
    uint8_t t[95];
    if (!d->live || !M49(d) || nl_dbg_read(d, (long)R49_SORTED, 95, t))
        return 0;
    unsigned long cur = (unsigned long)get(t, (int)(R49_CURBANK2 - R49_SORTED), 5);
    if ((unsigned long)get(t, 5, 5) == cur)     /* (1 = the default: first) */
        return 1;
    for (int b = 0; b < 16; b++)
        if ((unsigned long)get(t, 5 * b, 5) == cur)
            return b;
    return 0;
}

/* tokens (GX addresses; -1 = :0:nlDBG, -2 - k = the bint k) to o: its length */
static long cl_toks(nl_t *hp, const long *w, int nw, uint8_t *o)
{
    static const char *tag = "CFA20" "1003" "84E20" "50E6C6442474";
    long n = 0;
    for (int i = 0; i < nw; i++)
        if (w[i] == -1)
            for (const char *p = tag; *p; p++)
                o[n++] = (uint8_t)(*p <= '9' ? *p - '0' : *p - 'A' + 10);
        else if (w[i] < -1) {
            nl_num_nibs(0x02911, o + n);
            nl_num_nibs((unsigned long)(-2 - w[i]), o + n + 5);
            n += 10;
        } else
            n += nl_rom_nibs(hp, w[i], o + n);
    return n;
}

/* the data stack's level pointers (level 1 first) up to the 00000 below them, at most max */
static int cl_levels(nl_t *hp, unsigned long *lv, int max, int *n)
{
    uint8_t b[5 * 32];
    int r = nl_read(hp, nl_ram(hp, NL_DSKTOP), 5, b);
    if (r)
        return r;
    long p = (long)nl_nibs_num(b);
    for (*n = 0; *n < max; ) {
        if ((r = nl_read(hp, p + 5L * *n, 5 * 32, b)))
            return r;
        for (int i = 0; i < 32 && *n < max; i++) {
            if (!(lv[*n] = (unsigned long)nl_nibs_num(b + 5 * i)))
                return NL_OK;
            ++*n;
        }
    }
    return NL_OK;
}

/* LAM values in [lo, hi) -> NULL$. The outer loop's UNDO copy of the stack (CacheStack: a frame
 * of null-named LAMs, made before it ran NLSRV) holds what the stack held then, nlDBG in place
 * too, and keeps it in use while NLSRV runs. Frames from TEMPENV: link (to the next, 0 = end),
 * protection word, then name/value pairs */
static int cl_frames(nl_t *hp, unsigned long lo, unsigned long hi)
{
    uint8_t b[10], v[6];                         /* (nl_num_nibs writes 6) */
    int r = nl_read(hp, nl_ram(hp, 0x80702), 5, b);
    if (r)
        return r;
    unsigned long f = (unsigned long)nl_nibs_num(b);
    nl_num_nibs(0x055DF, v);                    /* NULL$ (ROM: GC-safe) */
    for (int k = 0; k < 64; k++) {
        if ((r = nl_read(hp, (long)f, 5, b)))
            return r;
        unsigned long l = (unsigned long)nl_nibs_num(b);
        if (!l || l > 8000)
            return NL_OK;
        uint8_t *fr = malloc(l);
        if (!fr)
            return NL_ERR;
        if (!(r = nl_read(hp, (long)f, (long)l, fr)))
            for (unsigned long p = 15; p + 5 <= l && !r; p += 10) {   /* the values */
                unsigned long a = (unsigned long)nl_nibs_num(fr + p);
                if (a >= lo && a < hi)
                    r = nl_write(hp, (long)(f + p), v, 5);
            }
        free(fr);
        if (r)
            return r;
        f = (f + l) & 0xFFFFF;
    }
    return NL_OK;
}

static int cl_prolog(nl_t *hp, unsigned long a, unsigned long *pro)
{
    uint8_t b[5];
    int r = nl_read(hp, (long)a, 5, b);
    *pro = r ? 0 : (unsigned long)nl_nibs_num(b);
    return r;
}

/* A stale :0:nlDBG (a session that never ended) purged. RCL gives it in place: a stack level that
 * points into its backup object keeps it in use, its PURGE fails (#9) and so does every start, so
 * those levels go first. start >= 0: after a start that failed at its STO (#9), whose leftovers are
 * (level 1 up) the stale one in place, the new backup, the tag :0:nlDBG (HP49G, FLASHPTR XEQXSTO: the
 * tag, the engine's code object, the tag) and, start 1, the debuggee the start pushed: dropped too
 * when they are there. */
int nl_dbg_clean_start(nl_t *hp, int start)
{
    /* :: DEPTH 1LAMBIND :0:nlDBG ERRSET :: XEQXRCL TRUE ; ERRTRAP :: DEPTH 1GETLAM #- NDROP FALSE ;
       ABND ;  (nlDBG's object in place, TRUE; else FALSE) */
    static const long a[] = { 0x02D9D, 0x0314C, 0x634CF, -1, 0x04E5E, 0x02D9D, 0x21761, 0x03A81, 0x0312B,
                              0x04EB8, 0x02D9D, 0x0314C, 0x613B6, 0x03DE0, 0x0326E, 0x03AC0, 0x0312B,
                              0x07497, 0x0312B };
    /* then: :: 2DROP [#k ROLL DROP ...] DEPTH 1LAMBIND :0:nlDBG ERRSET XEQXPURGE
                 ERRTRAP :: DEPTH 1GETLAM #- NDROP ; ABND ;  (a failed PURGE may leave its argument) */
    static const long z[] = { 0x0314C, 0x634CF, -1, 0x04E5E, 0x217F1, 0x04EB8,
                              0x02D9D, 0x0314C, 0x613B6, 0x03DE0, 0x0326E, 0x0312B, 0x07497, 0x0312B };
    enum { MAXL = 256, MAXD = 64 };
    uint8_t o[64 * 12 + 26 + 4 * 15 * MAXD];
    unsigned long lv[MAXL], h[3];
    long w[2 + 3 * MAXD + 16];
    int n, nw = 0, r;
    if ((r = nl_exec(hp, o, cl_toks(hp, a, (int)(sizeof a / sizeof *a), o), 10.0)) ||
        (r = cl_levels(hp, lv, MAXL, &n)))
        return r;
    if (n < 1 || (lv[0] != 0x03AC0 && (n < 2 || lv[0] != 0x03A81)))
        return NL_ERR;                          /* (not our flag on level 1) */
    w[nw++] = 0x02D9D;
    if (lv[0] == 0x03AC0) {                     /* no nlDBG */
        w[nw++] = 0x03244, w[nw++] = 0x0312B;
        return nl_exec(hp, o, cl_toks(hp, w, nw, o), 10.0);
    }
    unsigned long lo = (lv[1] - 24) & 0xFFFFF, hi;  /* the backup: prolog, size, name nlDBG (count,
                                                   5 characters, count again), the object */
    uint8_t b[10];
    if ((r = nl_read(hp, (long)lo, 10, b)))
        return r;
    if (nl_nibs_num(b) != 0x02B62)
        hi = lo;                                /* (not a backup: nothing to drop) */
    else
        hi = (lo + 5 + (unsigned long)nl_nibs_num(b + 5)) & 0xFFFFF;
    if (hi > lo && (r = cl_frames(hp, lo, hi)))
        return r;
    w[nw++] = 0x03258;                          /* 2DROP: ours; the user's level k is lv[k + 1] */
    int lead = 0;                               /* the failed start's leftovers on levels 1..lead */
    if (start >= 0 && n >= 5) {
        if ((r = cl_prolog(hp, lv[2], &h[0])) || (r = cl_prolog(hp, lv[3], &h[1])) ||
            (r = cl_prolog(hp, lv[4], &h[2])))
            return r;
        if (h[2] == 0x02AFC && ((lv[2] >= lo && lv[2] < hi && h[1] == 0x02B62) ||   /* GX, SX */
                                (h[0] == 0x02AFC && h[1] == 0x02DCC)))              /* HP49G */
            lead = 3 + (start > 0 && n >= 6);
    }
    int nd = 0;
    for (int k = n - 2; k >= 1 && nd < MAXD; k--)   /* the deepest first: the others keep their levels */
        if (k <= lead || (lv[k + 1] >= lo && lv[k + 1] < hi))
            w[nw++] = -2 - k, w[nw++] = 0x03325, w[nw++] = 0x03244, nd++;
    for (size_t i = 0; i < sizeof z / sizeof *z; i++)
        w[nw++] = z[i];
    return nl_exec(hp, o, cl_toks(hp, w, nw, o), 10.0);
}

int nl_dbg_clean(nl_t *hp)
{
    return nl_dbg_clean_start(hp, -1);
}
