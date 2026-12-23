/* nl_util.c: CRC, nibble packing, numbers, obsize, HP binary files. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "niblink.h"

static void say(char *msg, const char *fmt, ...);

unsigned nl_crc(const uint8_t *nibs, size_t n, unsigned c)
{
    for (size_t i = 0; i < n; i++)
        c = (c >> 4) ^ (((c ^ nibs[i]) & 15) * 0x1081);
    return c;
}

size_t nl_nibs_to_bytes(const uint8_t *nibs, size_t n, uint8_t *out)
{
    size_t i;
    for (i = 0; i + 1 < n; i += 2)
        out[i / 2] = (uint8_t)(nibs[i] | nibs[i + 1] << 4);
    if (n & 1)
        out[i / 2] = nibs[i];
    return (n + 1) / 2;
}

size_t nl_bytes_to_nibs(const uint8_t *b, size_t nbytes, size_t n, uint8_t *out)
{
    size_t k = 0;
    for (size_t i = 0; i < nbytes && k < n; i++) {
        out[k++] = b[i] & 15;
        if (k < n)
            out[k++] = b[i] >> 4;
    }
    return k;
}

void nl_num_nibs(unsigned long v, uint8_t out[6])
{
    for (int i = 0; i < 5; i++)
        out[i] = (uint8_t)((v >> (4 * i)) & 15);
    out[5] = 0;
}

unsigned long nl_nibs_num(const uint8_t *d)
{
    unsigned long v = 0;
    for (int i = 0; i < 5; i++)
        v |= (unsigned long)d[i] << (4 * i);
    return v;
}

/* ---- obsize ---- */
#define SEMI 0x0312B

static unsigned long nn(const uint8_t *n, long len, long i)   /* nibs_num of n[i:i+5], short at the end */
{
    unsigned long v = 0;
    for (int k = 0; k < 5; k++)
        if (i + k < len)
            v |= (unsigned long)n[i + k] << (4 * k);
    return v;
}

static int fixed(unsigned long p)
{
    switch (p) {
    case 0x02911: return 10;
    case 0x02933: return 21;
    case 0x02955: return 26;
    case 0x02977: return 37;
    case 0x0299D: return 47;
    case 0x029BF: return 7;
    case 0x02BAA: return 15;
    case 0x02E92: return 11;
    case 0x026AC: return 12;            /* HP49G FLASHPTR: bank (3) command (4) */
    }
    return 0;
}

static int is_length(unsigned long p)
{
    return p == 0x029E8 || p == 0x02A0A || p == 0x02A2C || p == 0x02A4E || p == 0x02B1E ||
           p == 0x02B40 || p == 0x02B62 || p == 0x02B88 || p == 0x02DCC || p == 0x02BCC || p == 0x02BEE ||
           p == 0x02C10 || p == 0x02614 || p == 0x026D5 || p == 0x026FE;     /* HP49G: ZINT APLET MINIFONT */
}

static int is_comp(unsigned long p)
{
    return p == 0x02A74 || p == 0x02AB8 || p == 0x02ADA || p == 0x02D9D || p == 0x02686;    /* HP49G matrix */
}

/* HP49G long real / long complex: 2 / 4 length-prefixed parts (each length counts itself) */
static int parts(unsigned long p) { return p == 0x0263A ? 2 : p == 0x02660 ? 4 : 0; }

static int is_names(unsigned long p) { return p == 0x02E48 || p == 0x02E6D; }

static int obsize_r(const uint8_t *n, long len, long i, long *size, char *msg, int depth)
{
    if (depth > 500) {
        say(msg, "objects nested too deep");
        return NL_ERR;
    }
    unsigned long p = nn(n, len, i);
    int f = fixed(p);
    if (f) {
        *size = f;
        return NL_OK;
    }
    if (is_length(p)) {
        *size = 5 + (long)nn(n, len, i + 5);
        return NL_OK;
    }
    if (parts(p)) {
        long j = i + 5;
        for (int k = parts(p); k > 0; k--)
            if (j + 5 > len) {
                say(msg, "long real/complex cut short");
                return NL_ERR;
            } else
                j += (long)nn(n, len, j);
        *size = j - i;
        return NL_OK;
    }
    if (is_names(p) || p == 0x02AFC) {
        long k = 7 + 2 * ((i + 5 < len ? n[i + 5] : 0) | (i + 6 < len ? n[i + 6] : 0) << 4);
        if (p == 0x02AFC) {
            long s;
            int r = obsize_r(n, len, i + k, &s, msg, depth + 1);
            if (r)
                return r;
            k += s;
        }
        *size = k;
        return NL_OK;
    }
    if (is_comp(p)) {
        long j = i + 5;
        while (nn(n, len, j) != SEMI) {
            if (j + 5 > len) {
                say(msg, "composite without its SEMI");
                return NL_ERR;
            }
            unsigned long q = nn(n, len, j);
            if (fixed(q) || is_length(q) || is_names(q) || is_comp(q) || parts(q) || q == 0x02AFC) {
                long s;
                int r = obsize_r(n, len, j, &s, msg, depth + 1);
                if (r)
                    return r;
                j += s;
            } else
                j += 5;
        }
        *size = j + 5 - i;
        return NL_OK;
    }
    say(msg, "size of prolog %05lX unknown: give the hex nibbles", p);
    return NL_EUNKNOWN;
}

int nl_obsize(const uint8_t *n, long len, long i, long *size, char *msg)
{
    return obsize_r(n, len, i, size, msg, 0);
}

static void say(char *msg, const char *fmt, ...)
{
    if (!msg)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, NL_MSGLEN, fmt, ap);
    va_end(ap);
}

/* real v / 10^k: prolog, BCD exponent (tens complement), 12 mantissa digits, sign 0 */
int nl_real_scaled(long long v, int k, uint8_t out[21])
{
    static const uint8_t pro[5] = {3, 3, 9, 2, 0};
    if (v < 0 || v >= 1000000000000LL)
        return NL_ERR;
    memcpy(out, pro, 5);
    if (v == 0) {
        memset(out + 5, 0, 16);
        return NL_OK;
    }
    char d[32];
    int len = snprintf(d, sizeof d, "%lld", v), exp = len - 1 - k;
    if (exp < 0)
        exp += 1000;
    for (int i = 0; i < 3; i++, exp /= 10)
        out[5 + i] = (uint8_t)(exp % 10);
    for (int i = 0; i < 12; i++)            /* mantissa digits, reversed (last digit first) */
        out[8 + 11 - i] = (uint8_t)(i < len ? d[i] - '0' : 0);
    out[20] = 0;
    return NL_OK;
}

int nl_real_nibs(long long v, uint8_t out[21])
{
    return nl_real_scaled(v, 0, out);
}

void nl_prt_init(nl_prt_t *p)
{
    memset(p, 0, sizeof *p);
}

int nl_prt_feed(nl_prt_t *p, uint8_t b)
{
    if (p->st == 0) {                   /* text, CR LF: skipped */
        p->st = b == 0x1B;
        return 0;
    }
    if (p->st == 1) {                   /* the column count */
        p->n = b, p->col = 0, p->st = b ? 2 : 0;
        return 0;
    }
    if (p->col < 131 && p->band < 8)
        for (int k = 0; k < 8; k++)
            if (b >> k & 1) {
                int y = p->band * 8 + k;
                p->g[y * 34 + p->col / 4] |= (uint8_t)(1 << (p->col % 4));
            }
    if (++p->col < p->n)
        return 0;
    p->st = 0;
    if (p->band < 8)
        p->band++;
    return 1;
}

long nl_grob_obj(int w, int h, const uint8_t *rows, uint8_t *out)
{
    long rn = (w + 7) / 8 * 2, n = 20 + h * rn;
    nl_num_nibs(0x02B1E, out);
    nl_num_nibs((unsigned long)(n - 5), out + 5);
    nl_num_nibs((unsigned long)h, out + 10);
    nl_num_nibs((unsigned long)w, out + 15);
    memcpy(out + 20, rows, (size_t)(h * rn));
    return n;
}

int nl_read_hpfile(const char *path, uint8_t **nibs, long *n, char *msg)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        say(msg, "%s: cannot open", path);
        return NL_EFILE;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(sz > 0 ? (size_t)sz : 1);
    if (!b || fread(b, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f);
        free(b);
        say(msg, "%s: read error", path);
        return b ? NL_EFILE : NL_ENOMEM;
    }
    fclose(f);
    int r = nl_hpfile_mem(b, (size_t)sz, nibs, n, path, msg);
    free(b);
    return r;
}

int nl_hphead(const void *h, size_t n)
{
    return n >= 7 && (!memcmp(h, "HPHP48-", 7) || !memcmp(h, "HPHP49-", 7));
}

int nl_hpfile_mem(const uint8_t *b, size_t sz, uint8_t **nibs, long *n, const char *what, char *msg)
{
    if (sz < 8 || !nl_hphead(b, sz)) {
        say(msg, "%s: no HPHP48/HPHP49 header", what);
        return NL_ERR;
    }
    long total = 2 * (long)(sz - 8);
    uint8_t *nb = malloc(total > 0 ? (size_t)total : 1);
    if (!nb)
        return NL_ENOMEM;
    nl_bytes_to_nibs(b + 8, sz - 8, (size_t)total, nb);
    long size;
    int r = nl_obsize(nb, total, 0, &size, msg);
    if (!r && size > total) {
        say(msg, "%s: object needs %ld nibbles, file has %ld", what, size, total);
        r = NL_ERR;
    }
    if (r) {
        free(nb);
        return r;
    }
    *nibs = nb;
    *n = size;
    return NL_OK;
}

const char *nl_hpfile_head(int model)
{
    return model == '9' ? "HPHP49-C" : "HPHP48-R";
}

int nl_write_hpfile(const char *path, const uint8_t *nibs, long n, int model, char *msg)
{
    size_t nb = ((size_t)n + 1) / 2;
    uint8_t *b = malloc(8 + nb);
    if (!b)
        return NL_ENOMEM;
    memcpy(b, nl_hpfile_head(model), 8);
    nl_nibs_to_bytes(nibs, (size_t)n, b + 8);
    FILE *f = fopen(path, "wb");
    int ok = f && fwrite(b, 1, 8 + nb, f) == 8 + nb;
    if (f && fclose(f))
        ok = 0;
    free(b);
    if (!ok) {
        say(msg, "%s: write error", path);
        return NL_EFILE;
    }
    return NL_OK;
}
