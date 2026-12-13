/* restore.c: a backup .zip read for Restore (restore.h) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "restore.h"
#include "hpchar.h"

static int addvar(rsset_t *s, int *cap, rsvar_t **out)
{
    if (s->nv == *cap) {
        rsvar_t *x = realloc(s->v, (size_t)(*cap = *cap ? 2 * *cap : 64) * sizeof *x);
        if (!x)
            return NL_ENOMEM;
        s->v = x;
    }
    *out = &s->v[s->nv++];
    memset(*out, 0, sizeof **out);
    return NL_OK;
}

static int byte_at(const uint8_t *d, long i)
{
    return d[i] | d[i + 1] << 4;
}

/* the directory object at d[a .. end): its variables oldest first, each directory followed by its
   own (a directory's link fields lead from the newest name field back) */
static int walk(rsset_t *s, int *cap, long a, long end, int parent, int depth, int hidden)
{
    const uint8_t *d = s->home;
    if (depth > 60 || a + 13 > end || nl_nibs_num(d + a) != 0x02A96)
        return NL_ERR;
    long q = a + 8;         /* after the attached library (one number; ARCHIVE's HOME: #7FF) */
    if (q + 5 > end)
        return NL_ERR;
    long off = (long)nl_nibs_num(d + q);
    if (!off)
        return NL_OK;
    long *nf = NULL;        /* name fields, newest first */
    int n = 0, ncap = 0, r = NL_OK;
    for (long f = q + off;; ) {
        if (f < q + 10 || f + 2 > end || n >= 65536) {
            free(nf);
            return NL_ERR;
        }
        if (n == ncap) {
            long *x = realloc(nf, (size_t)(ncap = ncap ? 2 * ncap : 64) * sizeof *x);
            if (!x) {
                free(nf);
                return NL_ENOMEM;
            }
            nf = x;
        }
        nf[n++] = f;
        long link = (long)nl_nibs_num(d + f - 5);
        if (!link)
            break;
        f = f - 5 - link;
    }
    int hid_from = n;       /* HOME: the first null name from the newest on, and all older ones */
    for (int j = 0; depth == 0 && j < n; j++)
        if (!byte_at(d, nf[j])) {
            hid_from = j;
            break;
        }
    for (int j = n - 1; j >= 0; j--) {      /* oldest first */
        long f = nf[j];
        int l = byte_at(d, f);         /* a null name: one length byte only (MAKEINVISRRP) */
        long o = l ? f + 2 + 2 * l + 2 : f + 2, oe = j ? nf[j - 1] - 5 : end;
        if (o + 5 > oe || oe > end) {
            r = NL_ERR;
            break;
        }
        int isnull = !l, isdir = nl_nibs_num(d + o) == 0x02A96;
        if (j > hid_from || (isnull && !(depth == 0 && j == hid_from && isdir))) {
            s->odd++;       /* older than the hidden directory, or a null name elsewhere */
            continue;
        }
        rsvar_t *v;
        if ((r = addvar(s, cap, &v)))
            break;
        int me = s->nv - 1;
        v->parent = parent;
        v->depth = depth;
        v->isdir = isdir;
        v->hidden = hidden || (depth == 0 && j == hid_from);
        v->idlen = l < (int)sizeof v->id ? l : (int)sizeof v->id - 1;
        for (int i = 0; i < v->idlen; i++)
            v->id[i] = (unsigned char)byte_at(d, f + 2 + 2 * i);
        char *u = hp_to_utf8(v->id, v->idlen);
        snprintf(v->name, sizeof v->name, "%s", isnull ? "-" : u ? u : "?");
        free(u);
        v->off = o;
        v->size = oe - o;
        if (isdir && (r = walk(s, cap, o, oe, me, depth + 1, s->v[me].hidden)))
            break;
    }
    free(nf);
    return r;
}

static int port_item(rsset_t *s, const nl_zent_t *e, int port, char *msg)
{
    uint8_t *o;
    long n;
    int r = nl_hpfile_mem(e->data, e->size, &o, &n, e->name, msg);
    if (r)
        return r;
    unsigned long pro = n >= 10 ? nl_nibs_num(o) : 0;
    if (pro != 0x02B40 && pro != 0x02B62) {
        free(o);
        return NL_OK;               /* not a port object: left out */
    }
    rsport_t *x = realloc(s->p, (size_t)(s->np + 1) * sizeof *x);
    if (!x) {
        free(o);
        return NL_ENOMEM;
    }
    s->p = x;
    rsport_t *p = &s->p[s->np++];
    memset(p, 0, sizeof *p);
    snprintf(p->file, sizeof p->file, "%s", e->name);
    p->port = port;
    p->obj = o;
    p->n = n;
    p->libnum = -1;
    int t = n > 12 ? byte_at(o, 10) : 0;
    if (pro == 0x02B40) {           /* library: title n (+ title, n), then the number */
        long off = 12 + (t ? 2 * t + 2 : 0);
        if (off + 3 <= n)
            p->libnum = o[off] | o[off + 1] << 4 | o[off + 2] << 8;
    }
    p->idlen = 12 + 2 * t <= n && t < (int)sizeof p->id ? t : 0;
    for (int i = 0; i < p->idlen; i++)
        p->id[i] = (unsigned char)byte_at(o, 12 + 2 * i);
    char *u = hp_to_utf8(p->id, p->idlen);
    if (p->libnum >= 0 && !p->idlen)
        snprintf(p->name, sizeof p->name, "library %d", p->libnum);
    else
        snprintf(p->name, sizeof p->name, "%s", u ? u : "?");
    free(u);
    if (pro == 0x02B40 && p->libnum < 0) {
        snprintf(msg, NL_MSGLEN, "%s: no library number", e->name);
        return NL_ERR;
    }
    return NL_OK;
}

/* HOME's backup object (02B62 len  n name n  directory  BINT crc) in s->home: its variables */
static int home_vars(rsset_t *s, int *cap, const char *what, char *msg)
{
    const uint8_t *d = s->home;
    long len = s->homen >= 12 ? (long)nl_nibs_num(d + 5) : 0, l = s->homen >= 12 ? byte_at(d, 10) : 0;
    int r = NL_ERR;
    if (nl_nibs_num(d) != 0x02B62 || 5 + len != s->homen || 14 + 2 * l + 13 > s->homen ||
        (r = walk(s, cap, 14 + 2 * l, s->homen - 10, -1, 0, 0))) {
        if (r != NL_ENOMEM)
            snprintf(msg, NL_MSGLEN, "%s: not a backup of a directory", what);
        return r ? r : NL_ERR;
    }
    return NL_OK;
}

int rs_lines(const uint8_t *home, long n, char **out, size_t *outn, char *msg)
{
    rsset_t s;
    int cap = 0, r;
    char *t = NULL, p[2048];
    size_t tn = 0, tc = 0;
    memset(&s, 0, sizeof s);
    s.home = (uint8_t *)home;
    s.homen = n;
    *out = NULL;
    *outn = 0;
    if ((r = home_vars(&s, &cap, "HOME", msg)))
        goto done;
    for (int i = -1; i < s.nv; i++) {
        char line[2400];
        int l;
        if (i < 0)
            l = snprintf(line, sizeof line, "# HOME's entries: path\tkind\thidden\tprolog\tnibbles\tcrc\n");
        else {
            const rsvar_t *v = &s.v[i];
            int chain[64], nc = 0;
            size_t pl = 0;
            for (int j = i; j >= 0 && nc < 64; j = s.v[j].parent)
                chain[nc++] = j;
            pl = (size_t)snprintf(p, sizeof p, "HOME");
            for (int k = nc - 1; k >= 0 && pl < sizeof p; k--)
                pl += (size_t)snprintf(p + pl, sizeof p - pl, "/%s", s.v[chain[k]].idlen ? s.v[chain[k]].name : "(hidden)");
            for (char *c = p; *c; c++)
                if (*c == '\t' || *c == '\n' || *c == '\r')
                    *c = ' ';
            l = snprintf(line, sizeof line, "%s\t%s\t%s\t%05X\t%ld\t%04X\n", p, v->isdir ? "dir" : "var",
                         v->hidden ? "hidden" : "-", (unsigned)nl_nibs_num(home + v->off), v->size,
                         nl_crc(home + v->off, (size_t)v->size, 0));
        }
        if (l >= (int)sizeof line)
            l = (int)sizeof line - 1;
        if (tn + (size_t)l + 1 > tc) {
            char *x = realloc(t, tc = 2 * (tn + (size_t)l) + 1024);
            if (!x) {
                r = NL_ENOMEM;
                goto done;
            }
            t = x;
        }
        memcpy(t + tn, line, (size_t)l + 1);
        tn += (size_t)l;
    }
    *out = t;
    *outn = tn;
    t = NULL;
done:
    free(t);
    free(s.v);
    if (r == NL_ENOMEM)
        snprintf(msg, NL_MSGLEN, "HOME's entries: out of memory");
    return r;
}

int rs_load(const char *zip, rsset_t *s, char *msg)
{
    nl_zread_t z;
    int r, cap = 0;
    char sig[2] = { 0 };
    FILE *f = fopen(zip, "rb");
    memset(s, 0, sizeof *s);
    if (f) {
        if (fread(sig, 1, 2, f) != 2)
            sig[0] = 0;
        fclose(f);
    }
    if (memcmp(sig, "PK", 2)) {         /* not a zip: one HP file, HOME's backup (as ARCHIVE) */
        if ((r = nl_read_hpfile(zip, &s->home, &s->homen, msg)) || (r = home_vars(s, &cap, "the file", msg)))
            rs_free(s);
        return r;
    }
    if ((r = nl_zip_read(zip, &z, msg)))
        return r;
    for (int i = 0; i < z.n && !r; i++) {
        const nl_zent_t *e = &z.e[i];
        int port;
        char c;
        if (!strcmp(e->name, "flags.hp")) {     /* the flags (RCLF's list) */
            if (!e->stored || !e->crcok || s->flags) {
                snprintf(msg, NL_MSGLEN, "%s: %s", e->name, s->flags ? "twice" : "CRC wrong or compressed");
                r = NL_ERR;
                break;
            }
            r = nl_hpfile_mem(e->data, e->size, &s->flags, &s->nflags, e->name, msg);
            if (!r && (s->nflags < 10 || nl_nibs_num(s->flags) != 0x02A74)) {
                snprintf(msg, NL_MSGLEN, "%s: not a list", e->name);
                r = NL_ERR;
            }
            continue;
        }
        if (strcmp(e->name, "HOME.hp") && !(sscanf(e->name, "port%d/%c", &port, &c) == 2 && port >= 0))
            continue;               /* manifest.txt, others */
        if (!e->stored || !e->crcok) {
            snprintf(msg, NL_MSGLEN, "%s: %s", e->name, e->stored ? "CRC wrong" : "compressed (not ours)");
            r = NL_ERR;
            break;
        }
        if (strcmp(e->name, "HOME.hp")) {
            r = port_item(s, e, port, msg);
            continue;
        }
        if ((r = nl_hpfile_mem(e->data, e->size, &s->home, &s->homen, e->name, msg)))
            break;
        r = home_vars(s, &cap, "HOME.hp", msg);
    }
    nl_zip_free(&z);
    if (!r && !s->home && !s->np && !s->flags) {
        snprintf(msg, NL_MSGLEN, "no HOME.hp, flags or port objects in it");
        r = NL_ERR;
    }
    if (r)
        rs_free(s);
    return r;
}

void rs_free(rsset_t *s)
{
    for (int i = 0; i < s->np; i++)
        free(s->p[i].obj);
    free(s->p);
    free(s->v);
    free(s->home);
    free(s->flags);
    memset(s, 0, sizeof *s);
}

int rs_find(const rsset_t *s, int i, const hplist_t *t, int hpdir)
{
    const rsvar_t *v = &s->v[i];
    if (!v->idlen) {                    /* HOME's hidden directory: the oldest top-level entry */
        int last = -1;
        for (int j = 0; j < t->n; j++)
            if (t->e[j].parent < 0)
                last = j;
        return last >= 0 && !t->e[last].idlen && t->e[last].prolog == 0x02A96 ? last : -1;
    }
    for (int j = 0; j < t->n; j++) {
        const hpent_t *o = &t->e[j];
        if (o->parent == hpdir && o->idlen == v->idlen && !memcmp(o->id, v->id, (size_t)v->idlen))
            return j;
    }
    return -1;
}

/* tick: a directory stored (NEW/OVER/WITH) with an unticked entry somewhere inside is made empty and
   filled (RA_PART), up to the first merged one */
static void part(const rsset_t *s, unsigned char *act)
{
    for (int i = 0; i < s->nv; i++)
        if ((act[i] & 15) == RA_SKIP)
            for (int p = s->v[i].parent; p >= 0; p = s->v[p].parent) {
                int a = act[p] & 15;
                if (a != RA_NEW && a != RA_OVER && a != RA_WITH)
                    break;
                act[p] |= RA_PART;
            }
}

void rs_plan(const rsset_t *s, const hplist_t *t, int hidden, const unsigned char *tick, unsigned char *act,
             unsigned char *clash)
{
    int *hp = malloc((size_t)(s->nv + 1) * sizeof *hp);
    for (int i = 0; i < s->nv; i++) {
        const rsvar_t *v = &s->v[i];
        int p = v->parent;
        clash[i] = 0;
        if (hp)
            hp[i] = -1;
        if (tick && !tick[i]) {
            act[i] = RA_SKIP;
            continue;
        }
        if (p >= 0 && (act[p] & 15) != RA_MERGE) {
            act[i] = (act[p] & 15) == RA_SKIP ? RA_SKIP : RA_WITH;
            continue;
        }
        if (!hp || (v->hidden && !hidden)) {
            act[i] = RA_SKIP;
            continue;
        }
        int m = rs_find(s, i, t, p < 0 ? -1 : hp[p]);
        hp[i] = m;
        if (!v->idlen)                  /* the hidden directory: merged, never made */
            act[i] = m >= 0 ? RA_MERGE : RA_SKIP;
        else if (m < 0)
            act[i] = RA_NEW;
        else if (v->isdir && t->e[m].prolog == 0x02A96)
            act[i] = RA_MERGE;
        else if (!v->isdir && t->e[m].crc >= 0 && t->e[m].prolog == (unsigned)nl_nibs_num(s->home + v->off) &&
                 t->e[m].size == v->size && t->e[m].crc == (long)nl_crc(s->home + v->off, (size_t)v->size, 0))
            act[i] = RA_SKIP;           /* the same on the HP already (listed with CRCs) */
        else
            act[i] = (unsigned char)(RA_OVER | (t->e[m].prolog == 0x02A96 ? RA_HPDIR : 0)),
            clash[i] = !rs_ishid(s, i, "Alarms");      /* alarms: merged, not asked */
    }
    free(hp);
    part(s, act);
}

void rs_settle(const rsset_t *s, const unsigned char *tick, unsigned char *act)
{
    for (int i = 0; i < s->nv; i++) {
        int p = s->v[i].parent;
        act[i] &= (unsigned char)~RA_PART;
        if (p >= 0 && (act[p] & 15) != RA_MERGE)
            act[i] = (act[p] & 15) == RA_SKIP || (tick && !tick[i]) ? RA_SKIP : RA_WITH;
    }
    part(s, act);
}

int rs_ishid(const rsset_t *s, int i, const char *name)
{
    const rsvar_t *v = &s->v[i];
    size_t l = strlen(name);
    return v->parent >= 0 && !s->v[v->parent].idlen && v->idlen == (int)l && !memcmp(v->id, name, l);
}

/* ---- alarms ---- */
typedef struct { long off, size, act, actn; unsigned long long time; int rep; } alm_t;

static unsigned long long nibval(const uint8_t *d, int n)     /* n nibbles, low first */
{
    unsigned long long v = 0;
    while (n--)
        v = v << 4 | d[n];
    return v;
}

/* the alarms of list d[0..n) into *a (malloc'ed) */
static int alarms(const uint8_t *d, long n, alm_t **a, int *na, char *msg)
{
    *a = NULL;
    *na = 0;
    if (n < 10 || nl_nibs_num(d) != 0x02A74) {
        snprintf(msg, NL_MSGLEN, "Alarms: not a list");
        return NL_ERR;
    }
    int cap = 0;
    for (long i = 5; ; ) {
        long k;
        if (i + 5 > n)
            goto bad;
        if (nl_nibs_num(d + i) == 0x0312B)
            return NL_OK;
        if (nl_obsize(d, n, i, &k, msg) || i + k > n)
            goto bad;
        const uint8_t *e = d + i;       /* { hxs24 action } */
        if (k < 5 + 39 + 5 + 5 || nl_nibs_num(e) != 0x02A74 || nl_nibs_num(e + 5) != 0x02A4E ||
            nl_nibs_num(e + 10) != 29 || nl_nibs_num(e + k - 5) != 0x0312B)
            goto bad;
        long an;
        if (nl_obsize(d, n, i + 39, &an, msg) || 39 + an + 5 != k)
            goto bad;
        if (*na == cap) {
            alm_t *x = realloc(*a, (size_t)(cap = cap ? 2 * cap : 16) * sizeof *x);
            if (!x) {
                free(*a);
                *a = NULL;
                return NL_ENOMEM;
            }
            *a = x;
        }
        alm_t *m = &(*a)[(*na)++];
        m->off = i;
        m->size = k;
        m->act = i + 39;
        m->actn = an;
        m->time = nibval(e + 15, 13);
        m->rep = nibval(e + 28, 10) != 0;
        i += k;
    }
bad:
    free(*a);
    *a = NULL;
    *na = 0;
    snprintf(msg, NL_MSGLEN, "Alarms: not an alarm list");
    return NL_ERR;
}

int rs_alarm_merge(const uint8_t *bk, long bkn, const uint8_t *hp, long hpn, unsigned long long now,
                   uint8_t **out, long *outn, int *nadd, int *npast, char *msg)
{
    alm_t *b, *h = NULL;
    int nb, nh = 0, r;
    *out = NULL;
    *outn = 0;
    *nadd = *npast = 0;
    if ((r = alarms(bk, bkn, &b, &nb, msg)))
        return r;
    if (hp && (r = alarms(hp, hpn, &h, &nh, msg))) {
        free(b);
        return r;
    }
    long tot = 0;
    for (int j = 0; j < nb; j++)
        tot += b[j].size;
    uint8_t *o = tot ? malloc((size_t)tot) : NULL;
    if (tot && !o)
        r = NL_ENOMEM;
    for (int j = 0; j < nb && !r; j++) {
        const alm_t *x = &b[j];
        int have = 0;
        for (int k = 0; k < nh && !have; k++)
            have = h[k].time == x->time && h[k].actn == x->actn &&
                   !memcmp(hp + h[k].act, bk + x->act, (size_t)x->actn);
        if (have)
            continue;
        if (x->time < now && !x->rep) {
            (*npast)++;
            continue;
        }
        memcpy(o + *outn, bk + x->off, (size_t)x->size);
        o[*outn + 38] = x->time < now ? 8 : 0;      /* MAKEALARM: past due */
        *outn += x->size;
        (*nadd)++;
    }
    free(b);
    free(h);
    if (r || !*outn) {
        free(o);
        *outn = 0;
        return r;
    }
    *out = o;
    return NL_OK;
}
