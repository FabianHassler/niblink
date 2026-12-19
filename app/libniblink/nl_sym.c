/* nl_sym.c: entry names for the debugger. The shipped entries.txt (from published ROM entry lists) and the
 * user's own files (same format, or sasm =NAME EQU #addr lines); later files come first. */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "niblink.h"

static int hexval(const char *p, int len, unsigned long *v)
{
    unsigned long x = 0;
    for (int i = 0; i < len; i++) {
        if (!isxdigit((unsigned char)p[i]))
            return 0;
        x = x << 4 | (unsigned long)(isdigit((unsigned char)p[i]) ? p[i] - '0' : (p[i] | 32) - 'a' + 10);
    }
    *v = x;
    return len > 0 && len <= 5;
}

static int add(nl_syms_t *s, unsigned long a, char k, const char *name, int len)
{
    if (s->n == s->cap) {
        int c = s->cap ? 2 * s->cap : 4096;
        nl_sym_t *b = realloc(s->a, (size_t)c * sizeof *b);
        if (!b)
            return -1;
        s->a = b, s->cap = c;
    }
    char *nm = malloc((size_t)len + 1);
    if (!nm)
        return -1;
    memcpy(nm, name, (size_t)len);
    nm[len] = 0;
    s->a[s->n] = (nl_sym_t){ a, s->files, s->n, k, nm };
    s->n++;
    s->sorted = 0;
    return 0;
}

/* an entries.txt address: AAAAA, b:AAAAA (HP49G: view 2 with flash bank b), ^b:ccc (FLASHPTR) */
static int addrtok(const char *t, int l, unsigned long *a)
{
    const char *c = memchr(t, ':', (size_t)l);
    unsigned long b;
    if (!c)
        return hexval(t, l, a);
    int fp = *t == '^', bl = (int)(c - t) - fp, al = l - (int)(c - t) - 1;
    if (!hexval(t + fp, bl, &b) || bl > 3 || !hexval(c + 1, al, a))
        return 0;
    if (fp)
        return al <= 4 && b < 0x1000 ? (*a = NL_SYM_FPTR(b, *a), 1) : 0;
    if (b < 1 || b > 255 || *a < 0x40000UL || *a >= 0x80000UL)
        return 0;
    if (b > 1)
        *a = NL_SYM_BANK(b, *a);
    return 1;
}

/* one token: start, length; p moves past it and the blanks after it */
static int tok(const char **p, const char **t)
{
    while (**p == ' ' || **p == '\t')
        (*p)++;
    *t = *p;
    while (**p && !isspace((unsigned char)**p))
        (*p)++;
    return (int)(*p - *t);
}

int nl_syms_load(nl_syms_t *s, const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    char ln[512];
    int got = 0;
    s->files++;
    while (fgets(ln, sizeof ln, f)) {
        const char *p = ln, *t1, *t2, *t3;
        int l1 = tok(&p, &t1), l2 = tok(&p, &t2), l3 = tok(&p, &t3);
        unsigned long a;
        if (!l1 || strchr("#*;", *t1))
            continue;
        if (l2 == 3 && !strncmp(t2, "EQU", 3) && l3 > 1 && *t3 == '#' && hexval(t3 + 1, l3 - 1, &a)) {
            char k = '-';                   /* sasm: =NAME EQU #addr [* class kind] (gentries.a) */
            const char *t;
            for (int l; (l = tok(&p, &t)) > 0; )
                if (l == 2 && !strncmp(t, "ml", 2)) k = 'm';
                else if (l == 3 && !strncmp(t, "pco", 3)) k = 'p';
                else if ((l >= 3 && !strncmp(t, "rpl", 3)) || (l == 3 && (!strncmp(t, "pfx", 3) ||
                         !strncmp(t, "ind", 3)))) k = 'r';  /* prefix, indirect: RPL words */
                else if (l == 3 && !strncmp(t, "ram", 3)) k = 'a';
                else if (l == 2 && !strncmp(t, "io", 2)) k = 'i';
            if (*t1 == '=')
                t1++, l1--;
            if (l1 && add(s, a, k, t1, l1) == 0)
                got++;
        } else if (addrtok(t1, l1, &a) && l2) {  /* AAAAA k NAME, or AAAAA NAME */
            if (l2 == 1 && l3 && strchr("mprai-", *t2)) {
                const char *t4;                     /* [MODELS]: those models only (G S 9) */
                int l4 = tok(&p, &t4), mine = l4 == 0;
                for (int i = 0; i < l4; i++)
                    mine |= t4[i] == (s->model ? s->model : 'G');
                if (l4 > 3 || (l4 && strspn(t4, "GS9") != (size_t)l4))
                    mine = 1;                       /* not a model list: a name with blanks? as before */
                if (!mine)
                    continue;
                if (add(s, a, *t2, t3, l3) == 0)
                    got++;
            } else if (add(s, a, '-', t2, l2) == 0)
                got++;
        }
    }
    fclose(f);
    return got;
}

void nl_syms_free(nl_syms_t *s)
{
    for (int i = 0; i < s->n; i++)
        free(s->a[i].name);
    free(s->a);
    free(s->byname);
    memset(s, 0, sizeof *s);
}

static int byaddr(const void *x, const void *y)
{
    const nl_sym_t *a = x, *b = y;
    if (a->addr != b->addr)
        return a->addr < b->addr ? -1 : 1;
    if (a->prio != b->prio)
        return b->prio - a->prio;
    return a->seq - b->seq;
}

static int byname(const void *x, const void *y)
{
    const nl_sym_t *a = *(nl_sym_t *const *)x, *b = *(nl_sym_t *const *)y;
    int c = strcmp(a->name, b->name);
    return c ? c : b->prio - a->prio;
}

static void sortall(nl_syms_t *s)
{
    if (s->sorted)
        return;
    qsort(s->a, (size_t)s->n, sizeof *s->a, byaddr);
    free(s->byname);
    s->byname = malloc((size_t)(s->n ? s->n : 1) * sizeof *s->byname);
    for (int i = 0; s->byname && i < s->n; i++)
        s->byname[i] = &s->a[i];
    if (s->byname)
        qsort(s->byname, (size_t)s->n, sizeof *s->byname, byname);
    s->sorted = 1;
}

/* first index with addr >= a */
static int lower(nl_syms_t *s, unsigned long a)
{
    int lo = 0, hi = s->n;
    while (lo < hi) {
        int m = (lo + hi) / 2;
        if (s->a[m].addr < a)
            lo = m + 1;
        else
            hi = m;
    }
    return lo;
}

/* addr as its key: view 2's with the flash bank in it */
static unsigned long key(const nl_syms_t *s, unsigned long addr)
{
    return s->bank > 1 && addr >= 0x40000UL && addr < 0x80000UL ? NL_SYM_BANK(s->bank, addr) : addr;
}

const char *nl_syms_name(nl_syms_t *s, unsigned long addr)
{
    sortall(s);
    addr = key(s, addr);
    int i = lower(s, addr);
    return i < s->n && s->a[i].addr == addr ? s->a[i].name : NULL;
}

const char *nl_syms_near(nl_syms_t *s, unsigned long addr, unsigned long maxoff, unsigned long *off)
{
    sortall(s);
    unsigned long k = key(s, addr), ka, a;
    int i = lower(s, k + 1);            /* the last entry at or below addr: */
    if (i == 0 || (ka = s->a[i - 1].addr) >> 20 != k >> 20)
        return NULL;                    /* (none in its bank) */
    a = ka & 0xFFFFFUL;
    while (i > 1 && s->a[i - 2].addr == ka) /* its first name */
        i--;
    if (addr - a > maxoff || (addr != a && !strchr("mp-", s->a[i - 1].kind)))
        return NULL;                    /* inside an RPL object, RAM or IO: no NAME+off */
    *off = addr - a;
    return s->a[i - 1].name;
}

long nl_syms_addr(nl_syms_t *s, const char *name)
{
    sortall(s);
    if (!s->byname)
        return -1;
    int lo = 0, hi = s->n;
    while (lo < hi) {
        int m = (lo + hi) / 2;
        if (strcmp(s->byname[m]->name, name) < 0)
            lo = m + 1;
        else
            hi = m;
    }
    for (; lo < s->n && !strcmp(s->byname[lo]->name, name); lo++)
        if (s->byname[lo]->addr <= 0xFFFFFUL)
            return (long)s->byname[lo]->addr;
    return -1;
}

int nl_syms_prefix(nl_syms_t *s, const char *pre, const nl_sym_t **out, int max)
{
    sortall(s);
    if (!s->byname || !*pre)
        return 0;
    size_t k = strlen(pre);
    int lo = 0, hi = s->n, n = 0;
    while (lo < hi) {
        int m = (lo + hi) / 2;
        if (strcmp(s->byname[m]->name, pre) < 0)
            lo = m + 1;
        else
            hi = m;
    }
    for (int i = lo; i < s->n && n < max && !strncmp(s->byname[i]->name, pre, k); i++)
        if (s->byname[i]->addr <= 0xFFFFFUL && (!n || strcmp(s->byname[i]->name, out[n - 1]->name)))
            out[n++] = s->byname[i];        /* a name once (later file first) */
    return n;
}

void nl_syms_ins(nl_syms_t *s, nl_ins_t *in)
{
    char *t = in->text, *h;
    size_t l = strlen(t);
    unsigned long v;
    const char *nm = NULL;
    if (in->target >= 0 && in->cls >= NL_I_TEST && in->cls <= NL_I_CALL && l >= 5
        && hexval(t + l - 5, 5, &v) && v == (unsigned long)in->target)
        h = t + l - 5;                  /* the target: the last 5 hex digits */
    else if ((h = strstr(t, "(5)\t#")) && strlen(h) == 10 && hexval(h + 5, 5, &v))
        h += 4;                         /* LC(5) LA(5) D0=(5) D1=(5): #AAAAA */
    else
        return;
    if (!(nm = nl_syms_name(s, v)))
        return;
    snprintf(h, sizeof in->text - (size_t)(h - t), "=%s", nm);
}
