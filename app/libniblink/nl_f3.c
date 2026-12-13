/* nl_f3.c: F3 nibble LZ (format: link/f3.py). Encoder = link/f3opt.c (optimal-parse DP),
 * decoder = link/f3.py Decoder as a state machine. */
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include "niblink.h"

typedef uint8_t u8;
static int v3len(long v) { int k = 1; while (v >= 8) { v >>= 3; k++; } return k; }
static int cnt(long v) { return v < 15 ? 1 : 1 + v3len(v - 15); }

/* NICE: a match this long is taken as is: no searches at the positions it covers (keeps
 * long runs, e.g. zeros, linear instead of quadratic) */
enum { NICE = 256 };

typedef struct { long cost, from, last, run; int fs; long off, len; } St;
/* L[i]: at i, literal run of length run ending here (count included), came from fs state
 * B[i]: after a match ending at i (or start); off/len = the match (off 0 = rep) */

static void out3(u8 *o, long *k, long v) { while (v >= 8) { o[(*k)++] = 8 | (v & 7); v >>= 3; } o[(*k)++] = (u8)v; }
static void outc(u8 *o, long *k, long v) { if (v < 15) o[(*k)++] = (u8)v; else { o[(*k)++] = 15; out3(o, k, v - 15); } }

int nl_f3_encode(const u8 *d, long n, u8 **outp, long *outn, int chain)
{
    const long INF = LONG_MAX / 4;      /* (long: 32 bits on Windows) */
    St *L = malloc((size_t)(n + 1) * sizeof(St)), *B = malloc((size_t)(n + 1) * sizeof(St));
    long hsz = 1L << 16, *head = malloc((size_t)hsz * sizeof(long)), *prev = malloc((size_t)(n + 1) * sizeof(long));
    long *tk = malloc((size_t)(3 * n + 6) * sizeof(long)), nt = 0, i;
    u8 *o = malloc((size_t)(4 * n + 64));
    long k = 0;
    if (!L || !B || !head || !prev || !tk || !o) {
        free(L); free(B); free(head); free(prev); free(tk); free(o);
        return NL_ENOMEM;
    }
    for (i = 0; i <= n; i++) L[i].cost = B[i].cost = INF;
    for (long j = 0; j < hsz; j++) head[j] = -1;
    long skip = 0;     /* a match >= NICE was taken at an earlier i: no searches inside it */
    B[0] = (St){ 0, -1, 0, 0, 1, 0, 0 };
#define K4(i) ((unsigned)(d[i] | d[(i) + 1] << 4 | d[(i) + 2] << 8 | (unsigned)d[(i) + 3] << 12))
#define RELAXB(j, c, fr, lst, of, ln) do { if ((c) < B[j].cost) B[j] = (St){ c, fr, lst, 0, 0, of, ln }; } while (0)
    for (i = 0; i <= n; i++) {
        /* literal state at i: start a run here (count 0) or extend the run ending at i-1 */
        if (B[i].cost < INF) {
            long c = B[i].cost + 1;
            if (c < L[i].cost) L[i] = (St){ c, i, B[i].last, 0, 1, 0, 0 };
        }
        if (i > 0 && L[i - 1].cost < INF) {
            St *p = &L[i - 1];
            long c = p->cost + 1 + cnt(p->run + 1) - cnt(p->run);
            if (c < L[i].cost) L[i] = (St){ c, i - 1, p->last, p->run + 1, 0, 0, 0 };
        }
        if (i == n) break;
        St *s = &L[i];
        int kk = i + 4 <= n;
        if (s->cost < INF && i > 0 && i >= skip) {
            long last = s->last, repl = 0;
            if (last && last <= i) {           /* rep: offset code 0 = 1 nibble */
                while (i + repl < n && d[i + repl - last] == d[i + repl]) repl++;
                for (long m = 4; m <= repl; m++) {
                    if (m > 64 && m != repl) continue;
                    RELAXB(i + m, s->cost + cnt(m - 3) + 1, i, last, 0, m);
                }
                if (repl >= NICE) skip = i + repl;
            }
            if (kk && i >= skip) {
                long best = 3; int kc = 0;
                for (long c = head[K4(i)]; c >= 0 && kc < chain; c = prev[c], kc++) {
                    long l = 0; while (i + l < n && d[c + l] == d[i + l]) l++;
                    if (l <= best) continue;
                    long off = i - c; int oc = v3len(off);
                    if (off == last) { best = l; continue; }   /* covered by rep */
                    for (long m = best + 1; m <= l; m++) {
                        if (m > 64 && m != l) continue;
                        RELAXB(i + m, s->cost + cnt(m - 3) + oc, i, off, off, m);
                    }
                    best = l;
                    if (l >= NICE) { skip = i + l; break; }
                }
            }
        }
        if (kk) { unsigned h = K4(i); prev[i] = head[h]; head[h] = i; }
    }
    /* backtrack from L[n]: records (type, a, b) newest first; 0 = literal run a..b,
     * 1 = match len a, offset code b */
    i = n;
    for (;;) {
        long e = i;
        while (L[i].fs == 0) i = L[i].from;
        tk[nt++] = 0; tk[nt++] = i; tk[nt++] = e;
        if (i == 0) break;
        tk[nt++] = 1; tk[nt++] = B[i].len; tk[nt++] = B[i].off;
        i = B[i].from;
    }
    for (long t = nt - 3; t >= 0; t -= 3) {
        long a = tk[t + 1], b = tk[t + 2];
        if (tk[t] == 0) { outc(o, &k, b - a); for (long j = a; j < b; j++) o[k++] = d[j]; }
        else { outc(o, &k, a - 3); out3(o, &k, b); }
    }
    free(L); free(B); free(head); free(prev); free(tk);
    *outp = o;
    *outn = k;
    return NL_OK;
}

/* ---- decoder ---- */
enum { S_HDR, S_A, S_AV, S_LIT, S_M, S_MV, S_OC };

void nl_f3dec_init(nl_f3dec_t *d, long n, uint8_t *buf)
{
    memset(d, 0, sizeof *d);
    d->n = n;
    d->out = buf;
    if (n < 0) {
        d->st = S_HDR;
        d->sh = 0;
    } else
        d->st = S_A;
}

void nl_f3dec_free(nl_f3dec_t *d)
{
    if (d->own)
        free(d->out);
    d->out = NULL;
    d->own = 0;
}

static int bad(nl_f3dec_t *d, const char *e) { d->err = e; return NL_ERR; }

/* a literal count is known */
static int begin_lit(nl_f3dec_t *d)
{
    if (d->len + d->a > d->n)
        return bad(d, "literal run overflows");
    if (d->a == 0) {
        if (d->len >= d->n) { d->done = 1; return NL_OK; }
        d->st = S_M;
    } else
        d->st = S_LIT;
    return NL_OK;
}

/* v3 accumulate: returns 1 when the number is complete */
static int v3acc(nl_f3dec_t *d, unsigned x)
{
    d->val |= (unsigned long)(x & 7) << d->sh;
    d->sh += 3;
    return !(x & 8);
}

int nl_f3dec_feed(nl_f3dec_t *d, unsigned x)
{
    if (d->done)
        return NL_OK;
    if (d->err)
        return NL_ERR;
    if (d->sh > 40)
        return bad(d, "number too long");
    switch (d->st) {
    case S_HDR:
        d->val |= (unsigned long)x << (4 * d->sh);
        if (++d->sh == 5) {
            d->n = (long)d->val;
            d->out = malloc(d->n > 0 ? (size_t)d->n : 1);
            if (!d->out)
                return bad(d, "out of memory");
            d->own = 1;
            d->val = 0; d->sh = 0; d->st = S_A;
        }
        return NL_OK;
    case S_A:
        if (x == 15) { d->val = 0; d->sh = 0; d->st = S_AV; return NL_OK; }
        d->a = x;
        return begin_lit(d);
    case S_AV:
        if (v3acc(d, x)) { d->a = 15 + (long)d->val; return begin_lit(d); }
        return NL_OK;
    case S_LIT:
        d->out[d->len++] = (uint8_t)x;
        if (--d->a == 0) {
            if (d->len >= d->n) { d->done = 1; return NL_OK; }
            d->st = S_M;
        }
        return NL_OK;
    case S_M:
    case S_MV: {
        long m;
        if (d->st == S_M && x == 15) { d->val = 0; d->sh = 0; d->st = S_MV; return NL_OK; }
        if (d->st == S_MV) {
            if (!v3acc(d, x)) return NL_OK;
            m = 15 + (long)d->val;
        } else
            m = x;
        if (m) { d->ln = m + 3; d->val = 0; d->sh = 0; d->st = S_OC; }
        else d->st = S_A;
        return NL_OK;
    }
    case S_OC:
        if (!v3acc(d, x)) return NL_OK;
        if (d->val) d->last = (long)d->val;
        if (!d->last || d->last > d->len || d->len + d->ln > d->n)
            return bad(d, "bad match");
        for (long i = 0; i < d->ln; i++, d->len++)
            d->out[d->len] = d->out[d->len - d->last];
        d->st = S_A;
        return NL_OK;
    }
    return NL_OK;
}
