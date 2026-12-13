/* hpdir.c: the providers (HP via nlvars, canned stub) and the prolog names. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hpdir.h"
#include "hpchar.h"

static const struct { unsigned p; const char *n; } types[] = {
    { 0x2911, "Bint" }, { 0x2933, "Real" }, { 0x2955, "Long real" }, { 0x2977, "Complex" },
    { 0x299D, "Long complex" }, { 0x29BF, "Char" }, { 0x29E8, "Array" }, { 0x2A0A, "Linked array" },
    { 0x2A2C, "String" }, { 0x2A4E, "Binary" }, { 0x2A74, "List" }, { 0x2A96, "Directory" },
    { 0x2AB8, "Algebraic" }, { 0x2ADA, "Unit" }, { 0x2AFC, "Tagged" }, { 0x2B1E, "Graphics" },
    { 0x2B40, "Library" }, { 0x2B62, "Backup" }, { 0x2B88, "Library data" }, { 0x2BAA, "Access ptr" },
    { 0x2D9D, "Program" }, { 0x2DCC, "Code" }, { 0x2E48, "Global name" }, { 0x2E6D, "Local name" },
    { 0x2E92, "ROMPTR" }, { 0x2614, "Integer" }, { 0x263A, "Long real (49)" },
    { 0x2660, "Long complex (49)" }, { 0x2686, "Symbolic matrix" }, { 0x26AC, "Flash pointer" },
    { 0x26D5, "Aplet" }, { 0x26FE, "Minifont" }
};

/* PC file name of a port object: a library = its title up to ":" (UFL: Universal...) or the end of
   its first line (FILER48-J 2.41\nRaul...) + .lib, the number if it has no title; a backup = its
   name + .bak. "/", control characters and a leading "." become "_" */
void hpent_filename(const hpent_t *e, char *nm, size_t max)
{
    if (e->libnum >= 0) {               /* the name = the title up to ':' or its first line */
        int l = 0;
        while (e->name[l] && e->name[l] != ':' && (unsigned char)e->name[l] >= ' ')
            l++;
        while (l > 0 && e->name[l - 1] == ' ')
            l--;
        const char *s = e->name;
        while (l > 0 && *s == ' ')
            s++, l--;
        if (e->idlen && l > 0)
            snprintf(nm, max, "%.*s.lib", l, s);
        else
            snprintf(nm, max, "%d.lib", e->libnum);
    } else
        snprintf(nm, max, "%s.bak", e->name);
    for (char *c = nm; *c; c++)
        if (*c == '/' || *c == '\\' || (unsigned char)*c < ' ' || (*c == '.' && c == nm))
            *c = '_';
}

const char *hp_typename(unsigned prolog)
{
    for (size_t i = 0; i < sizeof types / sizeof *types; i++)
        if (types[i].p == prolog)
            return types[i].n;
    return "?";
}

void hpdir_free(hplist_t *l)
{
    free(l->e);
    l->e = NULL;
    l->n = 0;
}

/* canned data: a root with a subdirectory and hidden entries (the nlvars order: newest first) */
static const struct { const char *name; unsigned prolog; long size; int depth, hidden; } demo[] = {
    { "PROG", 0x2D9D, 148, 0, 0 },
    { "X", 0x2933, 21, 0, 0 },
    { "SUB", 0x2A96, 53, 0, 0 },
    { "NAME", 0x2A2C, 28, 1, 0 },
    { "A", 0x2933, 21, 1, 0 },
    { "LIST", 0x2A74, 62, 0, 0 },
    { "CODE1", 0x2DCC, 96, 0, 1 },
    { "PIC", 0x2B1E, 1424, 0, 1 },
    { "HIDDEN", 0x2A96, 40, 0, 1 },
    { "LIB", 0x2B40, 5200, 1, 1 }
};

static int stub_list(nl_t *hp, int flags, hplist_t *out)
{
    (void)hp;
    size_t k = sizeof demo / sizeof *demo;
    hpent_t *e = calloc(k, sizeof *e);
    int n = 0, par[4] = { -1, -1, -1, -1 };
    if (!e)
        return NL_ENOMEM;
    for (size_t i = 0; i < k; i++) {
        if ((demo[i].hidden && !(flags & HPDIR_HIDDEN)) || (demo[i].depth && !(flags & HPDIR_TREE)))
            continue;
        hpent_t *x = &e[n];
        strncpy(x->name, demo[i].name, sizeof x->name - 1);
        x->idlen = (int)strlen(demo[i].name);
        memcpy(x->id, demo[i].name, (size_t)x->idlen);
        x->prolog = demo[i].prolog;
        x->size = demo[i].size;
        x->depth = demo[i].depth;
        x->parent = demo[i].depth ? par[demo[i].depth - 1] : -1;
        x->hidden = demo[i].hidden;
        x->crc = (flags & HPDIR_CRC) ? (long)((i * 0x1357u + 0x2468u) & 0xFFFF) : -1;
        x->libnum = -1;
        par[demo[i].depth] = n;
        n++;
    }
    out->e = e;
    out->n = n;
    return NL_OK;
}

/* canned ports: 0 (RAM) with a library and a backup, 1 empty, 2 with a library (attached) */
static int stub_ports(nl_t *hp, hpports_t *out)
{
    static const struct { int port; int lib; const char *name; unsigned inner; long size; } o[] = {
        { 0, 1792, "JAVA 3.6f", 0, 69543 }, { 0, -1, "SAVE", 0x2D9D, 412 },
        { 2, 1027, "UFL 1.0", 0, 8800 }
    };
    static const struct { int num, ram; long freen; } p[] = { { 0, 1, 200000 }, { 1, 1, 65000 }, { 2, 1, 250000 } };
    static const int att[] = { 1792, 1027 };
    (void)hp;
    memset(out, 0, sizeof *out);
    out->p = calloc(3, sizeof *out->p);
    out->o = calloc(3, sizeof *out->o);
    if (!out->p || !out->o) {
        hpports_free(out);
        return NL_ENOMEM;
    }
    for (int k = 0; k < HP_NPARTS; k++)
        out->pstart[k] = k < 3 ? 0 : -1;
    for (int k = 0; k < 3; k++) {
        hpport_t *q = &out->p[out->np++];
        q->num = p[k].num;
        q->ram = p[k].ram;
        q->freen = p[k].freen;
        q->first = out->no;
        for (int i = 0; i < 3; i++) {
            if (o[i].port != q->num)
                continue;
            hpent_t *e = &out->o[out->no++];
            snprintf(e->name, sizeof e->name, "%s", o[i].name);
            e->idlen = (int)strlen(o[i].name);
            memcpy(e->id, o[i].name, (size_t)e->idlen);
            e->prolog = o[i].lib >= 0 ? 0x02B40 : 0x02B62;
            e->libnum = o[i].lib;
            e->inner = o[i].inner;
            e->size = o[i].size;
            e->parent = -1;
            e->crc = -1;
            e->part = q->num;
            e->off = q->used;
            for (int j = 0; j < 2; j++)
                e->attached |= o[i].lib == att[j];
            q->used += e->size;
            q->n++;
        }
    }
    return NL_OK;
}

const hpdir_provider_t hpdir_stub = { "stub", stub_list, stub_ports };

void hpports_free(hpports_t *p)
{
    free(p->p);
    free(p->o);
    memset(p, 0, sizeof *p);
}

const hpport_t *hpport_find(const hpports_t *p, int num)
{
    for (int i = 0; i < p->np; i++)
        if (p->p[i].num == num)
            return &p->p[i];
    return NULL;
}

/* the nlvars table (srv/obj/nlvars.a): per entry n (2) name (2n) prolog (3) size (5) [crc (4)],
 * size bit 19 = hidden; tree: a directory's entries follow it, closed by n = 0, prolog = 0;
 * the root is closed too. */
static int nlvars_list(nl_t *hp, int flags, hplist_t *out)
{
    uint8_t *t;
    long n;
    int r = nl_table(hp, hpdir_vflags(flags), hpdir_vroot(flags), &t, &n);
    return r ? r : hpdir_parse(hp, flags, t, n, out);
}

int hpdir_vflags(int flags)
{
    return flags & (HPDIR_TREE | HPDIR_HIDDEN | HPDIR_CRC);
}

long hpdir_vroot(int flags)
{
    return flags & HPDIR_HOME ? NL_HOMETOP : NL_CONTEXT;
}

int hpdir_parse(nl_t *hp, int flags, uint8_t *t, long n, hplist_t *out)
{
    long i = 0;
    int k = 0, cap = 0, depth = 0, par[64];
    hpent_t *e = NULL;
    par[0] = -1;
    while (i + 5 <= n) {
        int nl = t[i] | t[i + 1] << 4;
        unsigned char nm[256];
        if (i + 2 + 2 * nl + 3 > n)
            break;
        for (int j = 0; j < nl; j++)
            nm[j] = (unsigned char)(t[i + 2 + 2 * j] | t[i + 3 + 2 * j] << 4);
        i += 2 + 2 * nl;
        unsigned pr = t[i] | t[i + 1] << 4 | t[i + 2] << 8;
        i += 3;
        if (!pr && !nl) {               /* close */
            if (--depth < 0)
                break;
            continue;
        }
        if (i + 5 + (flags & HPDIR_CRC ? 4 : 0) > n)
            break;
        if (k == cap) {
            hpent_t *x = realloc(e, (size_t)(cap = cap ? 2 * cap : 64) * sizeof *e);
            if (!x) {
                free(e);
                free(t);
                return NL_ENOMEM;
            }
            e = x;
        }
        hpent_t *x = &e[k];
        memset(x, 0, sizeof *x);
        unsigned long sz = nl_nibs_num(t + i);
        i += 5;
        x->prolog = 0x02000 | pr;
        x->size = (long)(sz & 0x7FFFF);
        x->hidden = !!(sz & 0x80000);
        x->depth = depth;
        x->parent = par[depth];
        x->crc = -1;
        x->libnum = -1;
        if (flags & HPDIR_CRC) {
            x->crc = (long)(t[i] | t[i + 1] << 4 | t[i + 2] << 8 | t[i + 3] << 12);
            i += 4;
        }
        x->idlen = nl < (int)sizeof x->id ? nl : (int)sizeof x->id;
        memcpy(x->id, nm, (size_t)x->idlen);
        char *u = hp_to_utf8(nm, nl);
        snprintf(x->name, sizeof x->name, "%s", u ? u : "?");
        free(u);
        if ((flags & HPDIR_TREE) && x->prolog == 0x02A96 && depth < 63)
            par[++depth] = k;
        k++;
    }
    free(t);
    if (depth >= 0) {                   /* the root was not closed: the table is cut */
        free(e);
        snprintf(hp->msg, NL_MSGLEN, "nlvars table cut (%ld nibbles)", n);
        return NL_EPROTO;
    }
    out->e = e;
    out->n = k;
    return NL_OK;
}

/* the nlports table (srv/obj/nlports.s): per port: port (2) ram (1) free (5) used (5) start (5), objects,
 * kind 0 (1); object: kind (1: 1 library, 2 backup, 3 unknown = end of the walk) size (5),
 * library: number (3) title n (2) + 2n; backup: name n (2) + 2n, prolog (5). Port FF ends the
 * ports; then the libraries attached to HOME: count (3), number (3) each.
 * NL_CAP_PARTS (srv/obj/nlports.49.a): a group per part instead of per port (00 port 0, 01 CE2 and
 * 02 NCE3 = port 1, 10+n flash bank n = port 2: merged here), its objects with their address (5)
 * after the kind. */
static long tnum(const uint8_t *t, int k)
{
    long v = 0;
    for (int i = k - 1; i >= 0; i--)
        v = v << 4 | t[i];
    return v;
}

static int portcmp(const void *a, const void *b)
{
    return ((const hpport_t *)a)->num - ((const hpport_t *)b)->num;
}

static int nlports_list(nl_t *hp, hpports_t *out)
{
    uint8_t *t;
    long n, i = 0;
    int capp = 0, capo = 0, ok = 0, parts = NL_HAS(hp, NL_CAP_PARTS);
    memset(out, 0, sizeof *out);
    for (int k = 0; k < HP_NPARTS; k++)
        out->pstart[k] = -1;
    int r = nl_ports(hp, &t, &n);
    if (r)
        return r;
#define NEED(k) if (i + (k) > n) goto cut
    for (;;) {
        NEED(2);
        int part = (int)tnum(t + i, 2), num = part;
        i += 2;
        if (part == 0xFF)
            break;
        NEED(16);
        if (parts)                      /* HP49G: CE2, NCE3 -> 1; flash banks -> 2 */
            num = part >= 0x10 ? 2 : part ? 1 : 0;
        hpport_t *q = parts && out->np && out->p[out->np - 1].num == num ? &out->p[out->np - 1] : NULL;
        if (!q) {
            if (out->np == capp) {
                hpport_t *x = realloc(out->p, (size_t)(capp = capp ? 2 * capp : 8) * sizeof *x);
                if (!x)
                    goto nomem;
                out->p = x;
            }
            q = &out->p[out->np++];
            memset(q, 0, sizeof *q);
            q->num = num;
            q->ram = t[i];
            q->start = tnum(t + i + 11, 5);
            q->first = out->no;
        }
        q->freen += tnum(t + i + 1, 5);
        q->used += tnum(t + i + 6, 5);
        long start = tnum(t + i + 11, 5), off = 0;
        if (part < HP_NPARTS)
            out->pstart[part] = start;
        i += 16;
        for (;;) {
            NEED(1);
            int kind = t[i++];
            if (!kind)
                break;
            if (kind == 3) {
                q->cut = 1;
                continue;               /* its 0 follows */
            }
            NEED(10);
            if (out->no == capo) {
                hpent_t *x = realloc(out->o, (size_t)(capo = capo ? 2 * capo : 32) * sizeof *x);
                if (!x)
                    goto nomem;
                out->o = x;
            }
            hpent_t *e = &out->o[out->no];
            memset(e, 0, sizeof *e);
            if (parts) {
                off = tnum(t + i, 5) - start;
                i += 5;
            }
            e->size = tnum(t + i, 5);
            e->parent = -1;
            e->crc = -1;
            e->libnum = -1;
            e->part = part;
            e->off = off;
            off += e->size;
            i += 5;
            if (kind == 1) {
                NEED(3);
                e->prolog = 0x02B40;
                e->libnum = (int)tnum(t + i, 3);
                i += 3;
            } else
                e->prolog = 0x02B62;
            NEED(2);
            int nl = (int)tnum(t + i, 2);
            unsigned char nm[256];
            i += 2;
            NEED(2 * nl);
            for (int j = 0; j < nl; j++)
                nm[j] = (unsigned char)tnum(t + i + 2 * j, 2);
            i += 2 * nl;
            if (kind == 2) {
                NEED(5);
                e->inner = (unsigned)tnum(t + i, 5);
                i += 5;
            }
            e->idlen = nl < (int)sizeof e->id ? nl : (int)sizeof e->id;
            memcpy(e->id, nm, (size_t)e->idlen);
            char *u = hp_to_utf8(nm, nl);
            snprintf(e->name, sizeof e->name, "%s", u ? u : "?");
            free(u);
            out->no++;
            q->n++;
        }
    }
    NEED(3);
    long na = tnum(t + i, 3);
    i += 3;
    NEED(3 * na);
    for (long k = 0; k < na; k++, i += 3)
        for (int j = 0; j < out->no; j++)
            if (out->o[j].libnum == tnum(t + i, 3))
                out->o[j].attached = 1;
    qsort(out->p, (size_t)out->np, sizeof *out->p, portcmp);   /* the table: 0, then N..1 */
    ok = 1;
cut:
    free(t);
    if (!ok) {
        hpports_free(out);
        snprintf(hp->msg, NL_MSGLEN, "nlports table cut (%ld nibbles)", n);
        return NL_EPROTO;
    }
    return NL_OK;
nomem:
    free(t);
    hpports_free(out);
    return NL_ENOMEM;
#undef NEED
}

const hpdir_provider_t hpdir_nlvars = { "HP", nlvars_list, nlports_list };
const hpdir_provider_t *hpdir_provider = &hpdir_nlvars;
