/* hpchar.c: HP48 character set <-> UTF-8. 0-127 ASCII, 128-159 the HP symbols, 160-255 Latin-1
 * (« = 171, » = 187). Table: the HP48 manual's character set (to check against CHR in Emu48). */
#include <stdlib.h>
#include <string.h>
#include "hpchar.h"

static const unsigned hp128[32] = {
    0x2221, 0x0078, 0x2207, 0x221A, 0x222B, 0x03A3, 0x25B6, 0x03C0,     /* ∡ x̄ ∇ √ ∫ Σ ▶ π */
    0x2202, 0x2264, 0x2265, 0x2260, 0x03B1, 0x2192, 0x2190, 0x2193,     /* ∂ ≤ ≥ ≠ α → ← ↓ */
    0x2191, 0x03B3, 0x03B4, 0x03B5, 0x03B7, 0x03B8, 0x03BB, 0x03C1,     /* ↑ γ δ ε η θ λ ρ */
    0x03C3, 0x03C4, 0x03C9, 0x0394, 0x03A0, 0x03A9, 0x25A0, 0x221E,     /* σ τ ω Δ Π Ω ■ ∞ */
};

static unsigned hp_cp(unsigned char c)
{
    return c >= 128 && c < 160 ? hp128[c - 128] : c;
}

char *hp_to_utf8(const unsigned char *s, long n)
{
    char *o = malloc((size_t)n * 3 + 1), *p = o;
    if (!o)
        return NULL;
    for (long i = 0; i < n; i++) {
        unsigned c = hp_cp(s[i]);
        if (c < 0x80)
            *p++ = (char)c;
        else if (c < 0x800) {
            *p++ = (char)(0xC0 | c >> 6);
            *p++ = (char)(0x80 | (c & 63));
        } else {
            *p++ = (char)(0xE0 | c >> 12);
            *p++ = (char)(0x80 | (c >> 6 & 63));
            *p++ = (char)(0x80 | (c & 63));
        }
    }
    *p = 0;
    return o;
}

/* also the ASCII spellings of the HP's own text transfer: << >> -> */
unsigned char *utf8_to_hp(const char *s, long *n)
{
    size_t k = strlen(s);
    unsigned char *o = malloc(k + 1), *p = o;
    const unsigned char *u = (const unsigned char *)s;
    if (!o)
        return NULL;
    while (*u) {
        unsigned c;
        if (*u < 0x80)
            c = *u++;
        else if ((*u & 0xE0) == 0xC0 && u[1])
            c = (unsigned)(*u & 31) << 6 | (u[1] & 63), u += 2;
        else if ((*u & 0xF0) == 0xE0 && u[1] && u[2])
            c = (unsigned)(*u & 15) << 12 | (unsigned)(u[1] & 63) << 6 | (u[2] & 63), u += 3;
        else {                          /* 4-byte or broken: skip */
            u++;
            while ((*u & 0xC0) == 0x80)
                u++;
            c = '?';
        }
        if (c == '\r')
            continue;                   /* CR LF -> LF (the HP uses LF) */
        if (c == 0x03BC)                /* Greek mu: the HP's is the micro sign (181) */
            c = 0xB5;
        if (c >= 160 && c < 256)
            *p++ = (unsigned char)c;
        else if (c < 128)
            *p++ = (unsigned char)c;
        else {
            int j;
            /* look-alikes other keyboards and character maps give: ∑ ∏ ∆ (math), Ω (Ohm sign) */
            c = c == 0x2211 ? 0x03A3 : c == 0x220F ? 0x03A0 : c == 0x2206 ? 0x0394 : c == 0x2126 ? 0x03A9 : c;
            for (j = 0; j < 32 && hp128[j] != c; j++)
                ;
            *p++ = j < 32 && j != 1 ? (unsigned char)(128 + j) : '?';     /* x̄ only from the HP */
        }
    }
    *n = p - o;
    return o;
}

/* the ROM's names (#30059): 128-159 in order, then a few of 160-255 */
static const char kt128[] = "<)x-.Vv/.SGS|>pi.d<=>==/Ga-><-|v|^GgGdGeGnGhGlGrGsGtGwGDPIGW[]oo";
static const struct { unsigned char c; char m[3]; } ktx[] = {
    {171, "<<"}, {176, "^o"}, {181, "Gm"}, {187, ">>"}, {215, ".x"}, {223, "Gb"}, {247, ":-"}, {216, "O/"}
};

/* the HP character with the ROM's name m (2 characters, as after \ in a transfer file), else -1 */
int hp_from_code(const char *m)
{
    for (int j = 0; j < 32; j++)
        if (kt128[2 * j] == m[0] && kt128[2 * j + 1] == m[1])
            return 128 + j;
    for (size_t i = 0; i < sizeof ktx / sizeof *ktx; i++)
        if (ktx[i].m[0] == m[0] && ktx[i].m[1] == m[1])
            return ktx[i].c;
    return -1;
}

/* the ROM's name of HP character c (2 characters + NUL into m); 0: it has none */
int hp_code(unsigned char c, char *m)
{
    m[0] = 0;
    if (c >= 128 && c < 160)
        m[0] = kt128[2 * (c - 128)], m[1] = kt128[2 * (c - 128) + 1], m[2] = 0;
    for (size_t i = 0; !m[0] && i < sizeof ktx / sizeof *ktx; i++)
        if (ktx[i].c == c)
            m[0] = ktx[i].m[0], m[1] = ktx[i].m[1], m[2] = 0;
    return m[0] != 0;
}

unsigned char *hp_to_kermit(const unsigned char *s, long n, int t, long *outn)
{
    unsigned char *o = malloc((size_t)n * 4 + 1), *p = o;
    if (!o)
        return NULL;
    for (long i = 0; i < n; i++) {
        unsigned char c = s[i];
        if (t >= 1 && c == '\n')
            *p++ = '\r', *p++ = '\n';
        else if (t >= 2 && c == '\\')
            *p++ = '\\', *p++ = '\\';
        else if (t >= 2 && c >= 128 && c < 160)
            *p++ = '\\', *p++ = (unsigned char)kt128[2 * (c - 128)], *p++ = (unsigned char)kt128[2 * (c - 128) + 1];
        else if (t >= 3 && c >= 160) {
            size_t j = 0;
            while (j < sizeof ktx / sizeof *ktx && ktx[j].c != c)
                j++;
            *p++ = '\\';
            if (j < sizeof ktx / sizeof *ktx)
                *p++ = (unsigned char)ktx[j].m[0], *p++ = (unsigned char)ktx[j].m[1];
            else
                *p++ = (unsigned char)('0' + c / 100), *p++ = (unsigned char)('0' + c / 10 % 10),
                *p++ = (unsigned char)('0' + c % 10);
        } else
            *p++ = c;
    }
    *outn = p - o;
    return o;
}

unsigned char *kermit_to_hp(const unsigned char *s, long n, int t, long *outn)
{
    unsigned char *o = malloc((size_t)n + 1), *p = o;
    if (!o)
        return NULL;
    for (long i = 0; i < n; i++) {
        unsigned char c = s[i];
        if (t >= 1 && c == '\r' && i + 1 < n && s[i + 1] == '\n')
            continue;                   /* CR LF -> LF */
        if (t >= 2 && c == '\\' && i + 1 < n) {
            unsigned char a = s[i + 1], b = i + 2 < n ? s[i + 2] : 0;
            if (a == '\\') {
                *p++ = '\\', i++;
                continue;
            }
            if (a >= '0' && a <= '9' && b >= '0' && b <= '9' && i + 3 < n && s[i + 3] >= '0' && s[i + 3] <= '9') {
                int v = (a - '0') * 100 + (b - '0') * 10 + (s[i + 3] - '0');
                if (v < 256) {
                    *p++ = (unsigned char)v, i += 3;
                    continue;
                }
            }
            int k = -1;
            for (int j = 0; j < 32 && k < 0; j++)
                if (kt128[2 * j] == a && kt128[2 * j + 1] == b)
                    k = 128 + j;
            for (size_t j = 0; j < sizeof ktx / sizeof *ktx && k < 0; j++)
                if (ktx[j].m[0] == a && ktx[j].m[1] == b)
                    k = ktx[j].c;
            if (k >= 0) {
                *p++ = (unsigned char)k, i += 2;
                continue;
            }
        }
        *p++ = c;
    }
    *outn = p - o;
    return o;
}
