/* nl_zip.c: .zip files with stored entries only (no compression: HP objects barely shrink, and
 * every unzip, Finder and Conn4x user can open them). Writer: entries streamed to the file, the
 * central directory at the end. Reader: the whole file in memory, entries from the central
 * directory; only stored entries (method 0) are accepted. No zip64 (entries < 4 GB). */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "niblink.h"

struct nl_zip {
    FILE *f;
    char *path;
    unsigned char *cd;          /* central directory built so far */
    size_t cdn, cdcap;
    unsigned nent;
    unsigned long off;          /* where the next local header goes */
    unsigned dtime, ddate;      /* DOS time/date of all entries (now) */
    int err;
};

static void say(char *msg, const char *fmt, const char *a)
{
    if (msg)
        snprintf(msg, NL_MSGLEN, fmt, a);
}

unsigned long nl_crc32(unsigned long c, const uint8_t *b, size_t n)
{
    static unsigned long t[256];
    if (!t[1])
        for (unsigned i = 0; i < 256; i++) {
            unsigned long x = i;
            for (int k = 0; k < 8; k++)
                x = x & 1 ? 0xEDB88320UL ^ (x >> 1) : x >> 1;
            t[i] = x;
        }
    c ^= 0xFFFFFFFFUL;
    while (n--)
        c = t[(c ^ *b++) & 255] ^ (c >> 8);
    return c ^ 0xFFFFFFFFUL;
}

static void le(unsigned char *p, unsigned long v, int n)
{
    for (int i = 0; i < n; i++)
        p[i] = (unsigned char)(v >> (8 * i));
}

static unsigned long rd(const unsigned char *p, int n)
{
    unsigned long v = 0;
    for (int i = n - 1; i >= 0; i--)
        v = v << 8 | p[i];
    return v;
}

int nl_zip_create(nl_zip_t **out, const char *path, char *msg)
{
    nl_zip_t *z = calloc(1, sizeof *z);
    if (!z || !(z->path = strdup(path))) {
        free(z);
        return NL_ENOMEM;
    }
    if (!(z->f = fopen(path, "wb"))) {
        say(msg, "%s: cannot create", path);
        free(z->path);
        free(z);
        return NL_EFILE;
    }
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    z->dtime = (unsigned)(tm.tm_hour << 11 | tm.tm_min << 5 | tm.tm_sec / 2);
    z->ddate = (unsigned)((tm.tm_year - 80) << 9 | (tm.tm_mon + 1) << 5 | tm.tm_mday);
    *out = z;
    return NL_OK;
}

int nl_zip_add(nl_zip_t *z, const char *name, const uint8_t *data, size_t n, char *msg)
{
    size_t nl = strlen(name);
    unsigned long crc = nl_crc32(0, data, n);
    unsigned char h[30];
    if (z->err || nl > 0xFFFF || n > 0xFFFFFFFFUL || z->off > 0xFFFFFFFFUL - 30 - nl - n) {
        say(msg, "%s: zip entry too large", name);
        z->err = 1;
        return NL_ERR;
    }
    le(h, 0x04034B50UL, 4);
    le(h + 4, 10, 2);                   /* version needed 1.0 */
    le(h + 6, nl ? 0x800 : 0, 2);       /* UTF-8 names */
    le(h + 8, 0, 2);                    /* stored */
    le(h + 10, z->dtime, 2);
    le(h + 12, z->ddate, 2);
    le(h + 14, crc, 4);
    le(h + 18, n, 4);
    le(h + 22, n, 4);
    le(h + 26, nl, 2);
    le(h + 28, 0, 2);
    if (fwrite(h, 1, 30, z->f) != 30 || fwrite(name, 1, nl, z->f) != nl || fwrite(data, 1, n, z->f) != n) {
        say(msg, "%s: write error", z->path);
        z->err = 1;
        return NL_EFILE;
    }
    if (z->cdn + 46 + nl > z->cdcap) {
        size_t c = (z->cdcap + 46 + nl) * 2;
        unsigned char *p = realloc(z->cd, c);
        if (!p) {
            z->err = 1;
            return NL_ENOMEM;
        }
        z->cd = p;
        z->cdcap = c;
    }
    unsigned char *c = z->cd + z->cdn;
    le(c, 0x02014B50UL, 4);
    le(c + 4, 0x0314, 2);               /* made by: Unix, 2.0 */
    memcpy(c + 6, h + 4, 26);           /* version needed .. name length */
    le(c + 32, 0, 2);                   /* comment */
    le(c + 34, 0, 2);                   /* disk */
    le(c + 36, 0, 2);                   /* internal attributes */
    le(c + 38, 0100644UL << 16, 4);     /* external: rw-r--r-- */
    le(c + 42, z->off, 4);
    memcpy(c + 46, name, nl);
    z->cdn += 46 + nl;
    z->nent++;
    z->off += 30 + nl + n;
    return NL_OK;
}

int nl_zip_add_hp(nl_zip_t *z, const char *name, const uint8_t *nibs, long n, int model, char *msg)
{
    size_t nb = ((size_t)n + 1) / 2;
    uint8_t *b = malloc(8 + nb);
    if (!b)
        return NL_ENOMEM;
    memcpy(b, nl_hpfile_head(model), 8);
    nl_nibs_to_bytes(nibs, (size_t)n, b + 8);
    int r = nl_zip_add(z, name, b, 8 + nb, msg);
    free(b);
    return r;
}

int nl_zip_close(nl_zip_t *z, int keep, char *msg)
{
    int r = NL_OK;
    if (keep && !z->err) {
        unsigned char e[22];
        le(e, 0x06054B50UL, 4);
        le(e + 4, 0, 4);
        le(e + 8, z->nent, 2);
        le(e + 10, z->nent, 2);
        le(e + 12, z->cdn, 4);
        le(e + 16, z->off, 4);
        le(e + 20, 0, 2);
        if (z->nent > 0xFFFF || (z->cdn && fwrite(z->cd, 1, z->cdn, z->f) != z->cdn) || fwrite(e, 1, 22, z->f) != 22) {
            say(msg, "%s: write error", z->path);
            r = NL_EFILE;
        }
    }
    if (fclose(z->f) && r == NL_OK && keep && !z->err) {
        say(msg, "%s: write error", z->path);
        r = NL_EFILE;
    }
    if (!keep || z->err || r)
        remove(z->path);
    if (z->err && keep && r == NL_OK)
        r = NL_ERR;
    free(z->cd);
    free(z->path);
    free(z);
    return r;
}

int nl_zip_read(const char *path, nl_zread_t *zr, char *msg)
{
    memset(zr, 0, sizeof *zr);
    FILE *f = fopen(path, "rb");
    if (!f) {
        say(msg, "%s: cannot open", path);
        return NL_EFILE;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc(sz > 0 ? (size_t)sz : 1);
    if (!b || sz < 0 || fread(b, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f);
        free(b);
        say(msg, "%s: read error", path);
        return b ? NL_EFILE : NL_ENOMEM;
    }
    fclose(f);
    long i = sz - 22;
    while (i >= 0 && i >= sz - 22 - 0xFFFF && rd(b + i, 4) != 0x06054B50UL)
        i--;
    if (i < 0 || i < sz - 22 - 0xFFFF) {
        free(b);
        say(msg, "%s: not a zip file", path);
        return NL_ERR;
    }
    unsigned ne = (unsigned)rd(b + i + 10, 2);
    unsigned long cd = rd(b + i + 16, 4);
    nl_zent_t *e = calloc(ne ? ne : 1, sizeof *e);
    if (!e) {
        free(b);
        return NL_ENOMEM;
    }
    for (unsigned k = 0; k < ne; k++) {
        if (cd + 46 > (unsigned long)sz || rd(b + cd, 4) != 0x02014B50UL)
            goto bad;
        unsigned long csz = rd(b + cd + 20, 4), lo = rd(b + cd + 42, 4);
        unsigned m = (unsigned)rd(b + cd + 10, 2), nl = (unsigned)rd(b + cd + 28, 2);
        unsigned long skip = 46 + nl + rd(b + cd + 30, 2) + rd(b + cd + 32, 2);
        if (cd + skip > (unsigned long)sz || lo + 30 > (unsigned long)sz || rd(b + lo, 4) != 0x04034B50UL)
            goto bad;
        unsigned long data = lo + 30 + rd(b + lo + 26, 2) + rd(b + lo + 28, 2);
        if (data + csz > (unsigned long)sz)
            goto bad;
        size_t cn = nl < sizeof e[k].name ? nl : sizeof e[k].name - 1;
        memcpy(e[k].name, b + cd + 46, cn);
        e[k].name[cn] = 0;
        e[k].data = b + data;
        e[k].size = csz;
        e[k].stored = m == 0 && rd(b + cd + 24, 4) == csz;
        e[k].crcok = e[k].stored && nl_crc32(0, e[k].data, csz) == rd(b + cd + 16, 4);
        cd += skip;
    }
    zr->buf = b;
    zr->e = e;
    zr->n = (int)ne;
    return NL_OK;
bad:
    free(e);
    free(b);
    say(msg, "%s: damaged zip file", path);
    return NL_ERR;
}

void nl_zip_free(nl_zread_t *zr)
{
    free(zr->e);
    free(zr->buf);
    memset(zr, 0, sizeof *zr);
}
