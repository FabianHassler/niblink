/* objview.c: HP48 object -> preview text / bitmap.
 * Reals as the HP shows them in STD mode (12 digits, trailing zeros dropped, "3." for an integer). */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "niblink.h"
#include "hpchar.h"
#include "hpdir.h"
#include "objview.h"

#define SEMI 0x0312BUL
#define MAXBYTES (1L << 22)

/* ---- output buffer (line and byte capped) ---- */
typedef struct { char *p; size_t n, cap; int lines, full, oom; } sb_t;

static void sb_raw(sb_t *s, const char *t, size_t k)
{
    if (s->oom || s->full)
        return;
    if (s->n + k + 1 > s->cap) {
        size_t c = s->cap ? s->cap : 256;
        while (c < s->n + k + 1)
            c *= 2;
        char *q = realloc(s->p, c);
        if (!q) {
            s->oom = 1;
            return;
        }
        s->p = q;
        s->cap = c;
    }
    memcpy(s->p + s->n, t, k);
    s->n += k;
    s->p[s->n] = 0;
}

static void sb_vline(sb_t *s, const char *fmt, va_list ap)
{
    if (s->full)
        return;
    char b[512];
    va_list ap2;
    va_copy(ap2, ap);
    int k = vsnprintf(b, sizeof b, fmt, ap);
    if (k >= (int)sizeof b) {
        char *big = malloc((size_t)k + 1);
        if (!big) {
            s->oom = 1;
            va_end(ap2);
            return;
        }
        vsnprintf(big, (size_t)k + 1, fmt, ap2);
        sb_raw(s, big, (size_t)k);
        free(big);
    } else if (k > 0)
        sb_raw(s, b, (size_t)k);
    va_end(ap2);
    sb_raw(s, "\n", 1);
    if (++s->lines >= OV_MAXLINES || (long)s->n > MAXBYTES) {
        sb_raw(s, "... (output truncated)\n", 23);
        s->full = 1;
    }
}

static void sb_line(sb_t *s, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    sb_vline(s, fmt, ap);
    va_end(ap);
}

/* text with embedded newlines: one counted line each */
static void sb_text(sb_t *s, const char *t)
{
    while (*t && !s->full) {
        const char *e = strchr(t, '\n');
        size_t k = e ? (size_t)(e - t) : strlen(t);
        sb_line(s, "%.*s", (int)k, t);
        t += k + (e ? 1 : 0);
    }
}

/* ---- nibble access ---- */
static unsigned long nn(const unsigned char *n, long len, long i, int k)
{
    unsigned long v = 0;
    for (int j = 0; j < k; j++)
        if (i + j >= 0 && i + j < len)
            v |= (unsigned long)(n[i + j] & 15) << (4 * j);
    return v;
}

#define P5(n, len, i) nn(n, len, i, 5)

static int body_size(unsigned p)       /* body nibbles of the fixed numbers (without prolog) */
{
    switch (p) {
    case 0x2933: return 16;
    case 0x2955: return 21;
    case 0x2977: return 32;
    case 0x299D: return 42;
    }
    return 0;
}

/* ---- numbers ---- */
/* b: en exponent nibbles, mn mantissa digits (leading digit last), 1 sign nibble.
 * STD (checked in Emu48): plain when all digits, the zeros after the point included, fit in mn
 * places (.000000000001, 150000000000, 3, 1.5), else d.dddE±x (1.5E-12, 1.E12) */
static int fmt_num(const unsigned char *b, int en, int mn, char *o)
{
    long x = 0, pw = 1;
    char ds[16];
    for (int i = 0; i < en; i++) {
        if (b[i] > 9)
            return -1;
        x += b[i] * pw;
        pw *= 10;
    }
    if (x >= pw / 2)
        x -= pw;
    for (int i = 0; i < mn; i++) {
        int d = b[en + mn - 1 - i];
        if (d > 9)
            return -1;
        ds[i] = (char)d;
    }
    char *p = o;
    if (b[en + mn])
        *p++ = '-';
    int ns = mn;
    while (ns > 0 && ds[ns - 1] == 0)
        ns--;
    if (!ns) {
        memcpy(p, "0", 2);
        return 0;
    }
    if (x >= 0 ? x < mn : -x - 1 + ns <= mn) {
        if (x >= 0) {
            for (int i = 0; i <= x; i++)
                *p++ = (char)('0' + (i < ns ? ds[i] : 0));
            if (x + 1 < ns)
                *p++ = '.';
            for (long i = x + 1; i < ns; i++)
                *p++ = (char)('0' + ds[i]);
        } else {
            *p++ = '.';
            for (long i = 0; i < -x - 1; i++)
                *p++ = '0';
            for (int i = 0; i < ns; i++)
                *p++ = (char)('0' + ds[i]);
        }
        *p = 0;
    } else {
        *p++ = (char)('0' + ds[0]);
        *p++ = '.';
        for (int i = 1; i < ns; i++)
            *p++ = (char)('0' + ds[i]);
        snprintf(p, 12, "E%ld", x);
    }
    return 0;
}

static int fmt_body(unsigned prolog, const unsigned char *b, char *o)
{
    char a[40], c[40];
    switch (prolog) {
    case 0x2933: return fmt_num(b, 3, 12, o);
    case 0x2955: return fmt_num(b, 5, 15, o);
    case 0x2977:
    case 0x299D: {
        int lng = prolog == 0x299D, k = lng ? 21 : 16;
        if (fmt_num(b, lng ? 5 : 3, lng ? 15 : 12, a) || fmt_num(b + k, lng ? 5 : 3, lng ? 15 : 12, c))
            return -1;
        snprintf(o, 90, "(%s,%s)", a, c);
        return 0;
    }
    }
    return -1;
}

/* "# 1A2Bh" from hex-string body digits (value low nibble first) */
static void fmt_hxs(const unsigned char *b, long k, char *o, int cap)
{
    long top = k;
    while (top > 1 && (b[top - 1] & 15) == 0)
        top--;
    int p = snprintf(o, (size_t)cap, "# ");
    for (long i = (k ? top : 0) - 1; i >= 0 && p < cap - 3; i--)
        o[p++] = "0123456789ABCDEF"[b[i] & 15];
    if (!k && p < cap - 3)
        o[p++] = '0';
    o[p++] = 'h';
    o[p] = 0;
}

/* a string flattened to one line, at most m characters */
static void flat(const unsigned char *s, long k, char *o, int cap, int m)
{
    char *u = hp_to_utf8(s, k);
    int p = 0, cnt = 0;
    if (!u) {
        o[0] = 0;
        return;
    }
    for (const char *q = u; *q && p < cap - 8; q++) {
        if ((*q & 0xC0) != 0x80 && cnt++ >= m) {
            p += snprintf(o + p, (size_t)cap - (size_t)p, "...");
            break;
        }
        if (*q == '\n') {
            o[p++] = '\\';
            o[p++] = 'n';
        } else
            o[p++] = *q;
    }
    o[p] = 0;
    free(u);
}

/* ---- simple values ---- */
static long osize(const unsigned char *n, long len, long i)
{
    long s;
    return nl_obsize(n, len, i, &s, NULL) == NL_OK ? s : -1;
}

int ov_short(const unsigned char *n, long len, char *o, int cap)
{
    char t[160];
    unsigned p = (unsigned)P5(n, len, 0);
    long s = osize(n, len, 0);
    if (s < 0 || s > len)
        return 0;
    switch (p) {
    case 0x2933: case 0x2955: case 0x2977: case 0x299D:
        if (fmt_body(p, n + 5, t))
            return 0;
        break;
    case 0x2911:
        snprintf(t, sizeof t, "# %lXh (%lud)", P5(n, len, 5), P5(n, len, 5));
        break;
    case 0x2614: {                      /* HP49G ZINT: length, digits least significant first, sign 0/9 */
        long d = s - 11, k = 0;         /* (digits: from 10 to the sign nibble at s - 1) */
        if (d < 1)
            return 0;
        if (nn(n, len, s - 1, 1) == 9)
            t[k++] = '-';
        long show = d > 60 ? 60 : d;    /* (a long one: its leading digits, then ...) */
        for (long j = 0; j < show; j++)
            t[k++] = (char)('0' + nn(n, len, 10 + d - 1 - j, 1) % 10);
        if (d > show)
            k += snprintf(t + k, sizeof t - (size_t)k, "... (%ld digits)", d);
        t[k] = 0;
        break;
    }
    case 0x2A4E:
        fmt_hxs(n + 10, s - 10, t, sizeof t);
        break;
    case 0x29BF: {
        unsigned c = (unsigned)nn(n, len, 5, 2);
        if (c >= 32 && c != 127) {
            unsigned char b = (unsigned char)c;
            char *u = hp_to_utf8(&b, 1);
            snprintf(t, sizeof t, "'%s' (%u)", u ? u : "?", c);
            free(u);
        } else
            snprintf(t, sizeof t, "(%u)", c);
        break;
    }
    case 0x2A2C: {
        unsigned char sb[130];
        long k = (s - 10) / 2, m = k > 40 ? 40 : k;
        for (long i = 0; i < m; i++)
            sb[i] = (unsigned char)nn(n, len, 10 + 2 * i, 2);
        char f[400];
        flat(sb, m, f, sizeof f, 40);
        snprintf(t, sizeof t, "\"%s%s\"", f, k > m ? "..." : "");
        break;
    }
    case 0x2E48: case 0x2E6D: {
        long k = (long)nn(n, len, 5, 2);
        unsigned char sb[256];
        for (long i = 0; i < k; i++)
            sb[i] = (unsigned char)nn(n, len, 7 + 2 * i, 2);
        char f[800];
        flat(sb, k, f, sizeof f, 100);
        snprintf(t, sizeof t, p == 0x2E48 ? "'%.120s'" : "LAM %.120s", f);
        break;
    }
    case 0x2E92:
        snprintf(t, sizeof t, "ROMPTR %lu %lu", nn(n, len, 5, 3), nn(n, len, 8, 3));
        break;
    case 0x26AC:                        /* HP49G: bank (3) command (4) */
        snprintf(t, sizeof t, "FLASHPTR %lX %lX", nn(n, len, 5, 3), nn(n, len, 8, 4));
        break;
    default:
        return 0;
    }
    snprintf(o, (size_t)cap, "%s", t);
    return 1;
}

/* ---- composite walker ---- */
long ov_walk(const unsigned char *n, long len, ov_elem_fn f, void *ud, int *trunc)
{
    long pos = 5, cnt = 0;
    *trunc = 0;
    for (;;) {
        if (pos + 5 > len) {
            *trunc = 1;
            break;
        }
        unsigned long p = P5(n, len, pos);
        if (p == SEMI)
            break;
        long s = osize(n, len, pos);
        unsigned pr = (unsigned)p;
        if (s < 0) {
            s = 5;
            pr = 0;
        }
        cnt++;
        if (pos + s > len) {
            f(ud, pos, len - pos, pr, p);
            *trunc = 1;
            break;
        }
        if (f(ud, pos, s, pr, p))
            break;
        pos += s;
    }
    return cnt;
}

typedef struct { sb_t *sb; const unsigned char *n; long len; int i; } outl_t;

static int outline(void *ud, long pos, long size, unsigned pr, unsigned long ptr)
{
    outl_t *o = ud;
    char v[200];
    int i = o->i++;
    if (!pr)
        sb_line(o->sb, "%4d  PTR %05lX", i, ptr);
    else if (ov_short(o->n + pos, size, v, sizeof v))
        sb_line(o->sb, "%4d  %-10s %s", i, hp_typename(pr), v);
    else
        sb_line(o->sb, "%4d  <%s %ld nibbles>", i, hp_typename(pr), size);
    return o->sb->full;
}

/* ---- views ---- */
static void setkind(objview_t *v, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(v->title, sizeof v->title, fmt, ap);
    va_end(ap);
}

static int dec(const unsigned char *n, long len, objview_t *v, int depth);

/* a view built from text: takes the buffer */
static int fin(objview_t *v, sb_t *s, int trunc)
{
    if (trunc)
        sb_line(s, "... (truncated)");
    if (s->oom) {
        free(s->p);
        return -1;
    }
    if (s->n && s->p[s->n - 1] == '\n')
        s->p[--s->n] = 0;
    if (!s->p) {
        s->p = malloc(1);
        if (!s->p)
            return -1;
        s->p[0] = 0;
    }
    free(v->text);
    v->text = s->p;
    return 0;
}

static void ar_elems(sb_t *s, const unsigned char *n, unsigned ep, int nd,
                     const unsigned long *dim, long start, long esz, long total)
{
    long rows = nd == 2 ? (long)dim[0] : 1, cols = nd == 2 ? (long)dim[1] : total;
    long k = 0;
    for (long r = 0; r < rows && !s->full; r++) {
        sb_t row = { 0 };
        for (long c = 0; c < cols && k < total; c++, k++) {
            unsigned char tmp[60];
            char t[80];
            for (int j = 0; j < 5; j++)
                tmp[j] = (unsigned char)((ep >> (4 * j)) & 15);
            memcpy(tmp + 5, n + start + k * esz, (size_t)esz);
            if (fmt_body(ep, tmp + 5, t))
                strcpy(t, "?");
            if (c)
                sb_raw(&row, " ", 1);
            sb_raw(&row, t, strlen(t));
            if (row.n > (size_t)MAXBYTES)
                break;
        }
        sb_line(s, "%s[%s]%s", nd == 2 ? (r ? " " : "[") : "", row.p ? row.p : "",
                nd == 2 && r == rows - 1 ? "]" : "");
        free(row.p);
    }
}

static int dec_array(const unsigned char *n, long len, objview_t *v, sb_t *s, int trunc)
{
    unsigned ep = (unsigned)P5(n, len, 10);
    int nd = (int)P5(n, len, 15);
    unsigned long dim[2] = { 0, 0 };
    char dims[96] = "";
    long total = 1, esz = body_size(ep);
    if (len < 20 || nd < 1 || nd > 8) {
        setkind(v, "Array");
        sb_line(s, "(bad array header)");
        return fin(v, s, trunc);
    }
    for (int i = 0; i < nd; i++) {
        unsigned long d = P5(n, len, 20 + 5 * i);
        if (i < 2)
            dim[i] = d;
        if (i < 4)
            snprintf(dims + strlen(dims), sizeof dims - strlen(dims), "%s%lu", i ? "x" : "", d);
        total = d && total > (1L << 30) / (long)d ? (1L << 30) : total * (long)d;   /* (long: 32 bits on Windows) */
    }
    setkind(v, "Array %s %s", dims, ep == 0x2933 || ep == 0x2955 || ep == 0x2977 || ep == 0x299D ?
            hp_typename(ep) : "?");
    sb_line(s, "%s array, %s", hp_typename(ep), dims);
    long start = 20 + 5L * nd;
    if (esz && nd <= 2) {
        long have = (len - start) / esz;
        if (have < total) {
            total = have < 0 ? 0 : have;
            trunc = 1;
            if (nd == 2 && dim[1]) {            /* whole rows only */
                dim[0] = (unsigned long)(total / (long)dim[1]);
                total = (long)dim[0] * (long)dim[1];
            }
        }
        ar_elems(s, n, ep, nd, dim, start, esz, total);
    }
    return fin(v, s, trunc);
}

static int dec_dir(const unsigned char *n, long len, objview_t *v, sb_t *s, int trunc)
{
    long *ent = NULL, ne = 0, offpos = 8;
    for (int pass = 0; pass < 2; pass++) {
        unsigned long k = nn(n, len, 5, 3);
        if (pass || k == 0x7FF)
            k = 0;
        offpos = 8 + 13 * (long)k;
        free(ent);
        ent = NULL;
        ne = 0;
        int bad = 0;
        if (offpos + 5 > len) {
            bad = 1;
        } else if (P5(n, len, offpos)) {
            long cur = offpos + (long)P5(n, len, offpos);
            long cap = 0;
            for (;;) {
                if (cur < offpos + 10 || cur + 2 > len || ne > 100000) {
                    bad = 1;
                    break;
                }
                if (ne == cap) {
                    cap = cap ? cap * 2 : 16;
                    long *q = realloc(ent, (size_t)cap * sizeof *q);
                    if (!q) {
                        free(ent);
                        free(s->p);
                        return -1;
                    }
                    ent = q;
                }
                ent[ne++] = cur;
                unsigned long link = P5(n, len, cur - 5);
                if (!link)
                    break;
                if ((long)link >= cur - 5 - offpos - 5) {
                    bad = 1;
                    break;
                }
                cur = cur - 5 - (long)link;
            }
        }
        if (!bad || k == 0)
            break;
    }
    setkind(v, "Directory, %ld entr%s", ne, ne == 1 ? "y" : "ies");
    for (long i = 0; i < ne && !s->full; i++) {            /* newest first = ent order */
        long nf = ent[i], nl = (long)nn(n, len, nf, 2);
        long os = nf + 4 + 2 * nl;
        long end = i ? ent[i - 1] - 5 : len;
        char name[300] = "(null name)", ty[24] = "";
        if (nl) {
            unsigned char b[256];
            for (long j = 0; j < nl && nf + 2 + 2 * j + 2 <= len; j++)
                b[j] = (unsigned char)nn(n, len, nf + 2 + 2 * j, 2);
            flat(b, nl, name, sizeof name, 100);
        }
        if (os + 5 <= len)
            snprintf(ty, sizeof ty, "%s", hp_typename((unsigned)P5(n, len, os)));
        if (end > len)
            end = len;
        sb_line(s, "%-12s %-12s %ld", name, ty, end > os ? end - os : 0L);
    }
    free(ent);
    if (!ne)
        sb_line(s, "(empty)");
    return fin(v, s, trunc);
}

static int dec_wrap(const unsigned char *n, long len, long off, objview_t *v, sb_t *s,
                    const char *pre, int depth, int trunc)
{
    objview_t in = { 0 };
    sb_raw(s, pre, strlen(pre));
    if (off + 5 > len) {
        sb_raw(s, "\n", 1);
        return fin(v, s, 1);
    }
    long sz = osize(n, len, off);
    if (dec(n + off, sz > 0 && off + sz < len ? sz : len - off, &in, depth + 1)) {
        free(s->p);
        return -1;
    }
    char *t = in.text;
    if (t && *t) {
        sb_raw(s, t, strlen(t));
    }
    sb_raw(s, "\n", 1);
    if (in.kind == OV_GROB) {
        v->kind = OV_GROB;
        v->w = in.w;
        v->h = in.h;
        v->pix = in.pix;
        in.pix = NULL;
    }
    snprintf(v->title, sizeof v->title, "%.60s", in.title);
    ov_free(&in);
    if (s->oom) {
        free(s->p);
        return -1;
    }
    return fin(v, s, trunc);
}

static int dec_grob(const unsigned char *n, long len, objview_t *v, sb_t *s, int trunc)
{
    long h = (long)P5(n, len, 10), w = (long)P5(n, len, 15);
    long bpr = (w + 7) / 8 * 2;
    setkind(v, "Grob %ld x %ld", w, h);
    if (len < 20 || w < 1 || h < 1 || w * h > (1L << 26)) {
        sb_line(s, "%ld x %ld%s", w, h, len < 20 ? "" : " (not drawable)");
        return fin(v, s, trunc);
    }
    v->pix = calloc((size_t)(w * h), 1);
    if (!v->pix) {
        free(s->p);
        return -1;
    }
    for (long y = 0; y < h; y++)
        for (long x = 0; x < w; x++) {
            long i = 20 + y * bpr + x / 4;
            if (i < len && (n[i] >> (x & 3) & 1))
                v->pix[y * w + x] = 1;
        }
    v->kind = OV_GROB;
    v->w = (int)w;
    v->h = (int)h;
    sb_line(s, "%ld x %ld pixels", w, h);
    return fin(v, s, trunc);
}

static int dec(const unsigned char *n, long len, objview_t *v, int depth)
{
    sb_t s = { 0 };
    char t[200];
    int trunc = 0;
    unsigned p = (unsigned)P5(n, len, 0);
    long sz = len >= 5 ? osize(n, len, 0) : -1;
    const char *tn = hp_typename(p);

    v->kind = OV_TEXT;
    if (len < 5 || depth > 64) {
        setkind(v, "Too short");
        sb_line(&s, len < 5 ? "(fewer than 5 nibbles)" : "(nested too deep)");
        return fin(v, &s, 0);
    }
    if (sz > len && p != 0x2A74 && p != 0x2AB8 && p != 0x2ADA && p != 0x2D9D && p != 0x2686)
        trunc = 1;
    switch (p) {
    case 0x2911: case 0x2933: case 0x2955: case 0x2977: case 0x299D:
    case 0x29BF: case 0x2A4E: case 0x2E92:
        setkind(v, "%s", p == 0x2A4E ? "Binary" : tn);
        if (trunc || !ov_short(n, len, t, sizeof t))
            sb_line(&s, trunc ? "" : "(bad number)");
        else
            sb_line(&s, "%s", t);
        if (p == 0x2911 && !trunc)
            sb_line(&s, "decimal %lu, hex %lX", P5(n, len, 5), P5(n, len, 5));
        if (p == 0x2A4E && !trunc)
            sb_line(&s, "%ld nibbles", sz - 10);
        return fin(v, &s, trunc);
    case 0x2E48: case 0x2E6D:
        setkind(v, "%s", tn);
        if (ov_short(n, len, t, sizeof t))
            sb_line(&s, "%s", t);
        return fin(v, &s, trunc);
    case 0x2A2C: {
        long k = ((trunc ? len : sz) - 10) / 2;
        if (k < 0)
            k = 0;
        unsigned char *b = malloc((size_t)k + 1);
        if (!b)
            return -1;
        for (long i = 0; i < k; i++)
            b[i] = (unsigned char)nn(n, len, 10 + 2 * i, 2);
        char *u = hp_to_utf8(b, k);
        free(b);
        if (!u)
            return -1;
        long lines = 0;
        for (const char *q = u; *q; q++)
            lines += *q == '\n';
        lines += k > 0;
        setkind(v, "String, %ld line%s", lines, lines == 1 ? "" : "s");
        sb_text(&s, u);
        free(u);
        if (!k)
            sb_line(&s, "(empty)");
        return fin(v, &s, trunc);
    }
    case 0x2AFC: {
        long k = (long)nn(n, len, 5, 2);
        unsigned char b[256];
        char f[800], pre[900];
        for (long i = 0; i < k; i++)
            b[i] = (unsigned char)nn(n, len, 7 + 2 * i, 2);
        flat(b, k, f, sizeof f, 255);
        snprintf(pre, sizeof pre, "%s: ", f);
        return dec_wrap(n, len, 7 + 2 * k, v, &s, pre, depth, 0);
    }
    case 0x2B62: {
        long k = (long)nn(n, len, 10, 2);
        unsigned char b[256];
        char f[800], pre[900];
        for (long i = 0; i < k; i++)
            b[i] = (unsigned char)nn(n, len, 12 + 2 * i, 2);
        flat(b, k, f, sizeof f, 255);
        snprintf(pre, sizeof pre, "Backup %s: ", f);
        long off = 14 + 2 * k;
        if (dec_wrap(n, len, off, v, &s, pre, depth, trunc))
            return -1;
        char in[96];
        snprintf(in, sizeof in, "%.80s", v->title);
        setkind(v, "Backup, %s", in);
        return 0;
    }
    case 0x2B1E:
        return dec_grob(n, len, v, &s, trunc);
    case 0x29E8:
        return dec_array(n, len, v, &s, trunc);
    case 0x2A96:
        return dec_dir(n, len, v, &s, 0);
    case 0x2A74: case 0x2AB8: case 0x2ADA: case 0x2D9D: case 0x2686: {
        outl_t o = { &s, n, len, 0 };
        long c = ov_walk(n, len, outline, &o, &trunc);
        setkind(v, "%s, %ld object%s", tn, c, c == 1 ? "" : "s");
        if (!c)
            sb_line(&s, "(empty)");
        return fin(v, &s, trunc);
    }
    case 0x2B40: {
        long k = (long)nn(n, len, 10, 2);
        unsigned char b[256];
        char f[800];
        for (long i = 0; i < k; i++)
            b[i] = (unsigned char)nn(n, len, 12 + 2 * i, 2);
        flat(b, k, f, sizeof f, 255);
        setkind(v, "Library %lu", nn(n, len, 14 + 2 * k, 3));
        if (k)
            sb_line(&s, "Title: %s", f);
        else
            sb_line(&s, "(untitled)");
        sb_line(&s, "Number: %lu", nn(n, len, 14 + 2 * k, 3));
        sb_line(&s, "Size: %ld nibbles", sz);
        return fin(v, &s, trunc);
    }
    case 0x2DCC:
        setkind(v, "Code, %ld nibbles", sz);
        sb_line(&s, "Machine code, %ld nibbles (%ld bytes)", sz > 10 ? sz - 10 : 0L,
                sz > 10 ? (sz - 10) / 2 : 0L);
        return fin(v, &s, trunc);
    case 0x2A0A: case 0x2B88: case 0x2BAA: case 0x2614: case 0x263A: case 0x2660: case 0x26D5: case 0x26FE:
        setkind(v, "%s", tn);
        sb_line(&s, "%s, %ld nibbles", tn, sz);
        return fin(v, &s, trunc);
    }
    setkind(v, "Unknown %05X", p);
    sb_line(&s, "unknown prolog %05X, %ld nibbles: use the hex view", p, len);
    return fin(v, &s, 0);
}

int ov_decode(const unsigned char *n, long len, objview_t *v)
{
    memset(v, 0, sizeof *v);
    return dec(n, len, v, 0);
}

void ov_free(objview_t *v)
{
    free(v->text);
    free(v->pix);
    memset(v, 0, sizeof *v);
}

char *ov_hex(const unsigned char *n, long len)
{
    sb_t s = { 0 };
    for (long o = 0; o < len && !s.full; o += 32) {
        char l[160], *q = l;
        q += snprintf(q, 8, "%05lX ", o);
        for (long i = 0; i < 32; i++) {
            if (i % 8 == 0)
                *q++ = ' ';
            *q++ = o + i < len ? "0123456789ABCDEF"[n[o + i] & 15] : ' ';
        }
        *q++ = ' ';
        *q++ = ' ';
        for (long i = 0; i < 32 && o + i < len; i += 2) {   /* the bytes, low nibble first */
            unsigned c = (unsigned)(n[o + i] & 15) | (o + i + 1 < len ? (unsigned)(n[o + i + 1] & 15) << 4 : 0);
            *q++ = c >= 32 && c < 127 ? (char)c : '.';
        }
        *q = 0;
        sb_line(&s, "%s", l);
    }
    if (s.oom) {
        free(s.p);
        return NULL;
    }
    if (!s.p) {
        s.p = malloc(1);
        if (s.p)
            s.p[0] = 0;
    } else if (s.n && s.p[s.n - 1] == '\n')
        s.p[--s.n] = 0;
    return s.p;
}

/* ---- RPL streams (debugger memory views): SysRPL forms (% 1, C% 1 2, $ "a", ID X, HXS 1Fh), a
   bint as # 3h (3d) ---- */
long ov_rpl_token(const unsigned char *n, long len, long i, ov_name_fn name, void *ud, char *o, int cap,
                  int *nest)
{
    *nest = 0;
    if (i + 5 > len)
        return 0;
    unsigned long p = P5(n, len, i);
    const char *t = NULL;
    switch (p) {
    case SEMI: *nest = -1; t = ";"; break;
    case 0x02D9D: t = "::"; break;
    case 0x02A74: t = "{"; break;
    case 0x02AB8: t = "SYMBOL"; break;
    case 0x02ADA: t = "UNIT"; break;
    case 0x02686: t = "MATRIX"; break;
    }
    if (t) {
        if (p != SEMI)
            *nest = 1;
        snprintf(o, (size_t)cap, "%s", t);
        return 5;
    }
    if (p == 0x02AFC) {                 /* TAG name: its object follows as the next token */
        long k = (long)nn(n, len, i + 5, 2);
        unsigned char sb[256] = { 0 };
        char f[800];
        for (long j = 0; j < k; j++)
            sb[j] = (unsigned char)nn(n, len, i + 7 + 2 * j, 2);
        flat(sb, k, f, sizeof f, 40);
        snprintf(o, (size_t)cap, "TAG %s%s", f, i + 7 + 2 * k > len ? "..." : "");
        return 7 + 2 * k;
    }
    long s = osize(n, len, i);
    if (s <= 0) {                       /* not a prolog: a pointer */
        const char *nm = name ? name(ud, p) : NULL;
        if (nm)
            snprintf(o, (size_t)cap, "%s", nm);
        else
            snprintf(o, (size_t)cap, "PTR %05lX", p);
        return 5;
    }
    const char *fn = p == 0x026AC && i + 12 <= len && name ?    /* a FLASHPTR's name */
                     name(ud, NL_SYM_FPTR(nn(n, len, i + 5, 3), nn(n, len, i + 8, 4))) : NULL;
    if (fn) {
        snprintf(o, (size_t)cap, "FLASHPTR %s", fn);
        return s;
    }
    char v[200];
    if (i + s <= len && ov_short(n + i, len - i, v, sizeof v)) {
        const char *pre = p == 0x02933 ? "% " : p == 0x02955 ? "%% " : p == 0x02977 ? "C% " : p == 0x0299D ? "C%% " :
                          p == 0x02A2C ? "$ " : p == 0x029BF ? "CHR " : p == 0x02614 ? "ZINT " : "";
        if (p == 0x02977 || p == 0x0299D) {     /* (a,b) -> a b */
            char *c = strchr(v, ',');
            size_t l = strlen(v);
            if (v[0] == '(' && c && l > 2 && v[l - 1] == ')') {
                *c = ' ', v[l - 1] = 0;
                memmove(v, v + 1, l - 1);
            }
        } else if (p == 0x02E48) {      /* 'X' -> ID X */
            size_t l = strlen(v);
            if (l >= 2 && v[0] == '\'' && v[l - 1] == '\'') {
                v[l - 1] = 0;
                memmove(v, v + 1, l - 1);
            }
            pre = "ID ";
        } else if (p == 0x02A4E && !strncmp(v, "# ", 2)) {   /* # 1Fh -> HXS 1Fh (# = a bint here) */
            memmove(v, v + 2, strlen(v + 2) + 1);
            pre = "HXS ";
        }
        snprintf(o, (size_t)cap, "%s%s", pre, v);
        return s;
    }
    static const struct { unsigned long p; const char *t; } ty[] = {
        { 0x02911, "#" }, { 0x02933, "%" }, { 0x02955, "%%" }, { 0x02977, "C%" }, { 0x0299D, "C%%" },
        { 0x029BF, "CHR" }, { 0x029E8, "ARRY" }, { 0x02A0A, "LNKARRY" }, { 0x02A2C, "$" },
        { 0x02A4E, "HXS" }, { 0x02B1E, "GROB" }, { 0x02B40, "LIBRARY" }, { 0x02B62, "BACKUP" },
        { 0x02B88, "LIBDAT" }, { 0x02BAA, "ACPTR" }, { 0x02DCC, "CODE" }, { 0x02E48, "ID" },
        { 0x02E6D, "LAM" }, { 0x02E92, "ROMPTR" }, { 0x02614, "ZINT" }, { 0x0263A, "LONGREAL" },
        { 0x02660, "LONGCMP" }, { 0x026D5, "APLET" }, { 0x026FE, "MINIFONT" } };
    t = "?";
    for (size_t k = 0; k < sizeof ty / sizeof *ty; k++)
        if (ty[k].p == p)
            t = ty[k].t;
    snprintf(o, (size_t)cap, i + s > len ? "%s %ld nibbles ..." : "%s %ld nibbles", t, s);
    return s;
}

int ov_rpl_line(const unsigned char *n, long len, ov_name_fn name, void *ud, char *o, int cap)
{
    long i = 0;
    int d = 0, k = 0;
    char open[16];                      /* the open composites: a list's SEMI shows as } */
    o[0] = 0;
    while (k < cap - 1) {
        char t[200];
        int ne;
        long s = ov_rpl_token(n, len, i, name, ud, t, sizeof t, &ne);
        if (!s) {
            if (k)
                snprintf(o + k, (size_t)(cap - k), " ...");
            break;
        }
        if (ne < 0 && d > 0 && d <= (int)sizeof open && open[d - 1] == '{' && !strcmp(t, ";"))
            strcpy(t, "}");
        else if (ne > 0 && d < (int)sizeof open)
            open[d] = t[0] == '{' ? '{' : ':';
        k += snprintf(o + k, (size_t)(cap - k), "%s%s", k ? " " : "", t);
        if (k >= cap - 1)
            break;
        i += s;
        d += ne;
        if (d <= 0 && strncmp(t, "TAG ", 4))
            break;
    }
    return k > 0;
}
