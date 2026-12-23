/* bstore.c: the incremental backup store (bstore.h).
 *
 * Manifest (plain text, tab separated, one per backup):
 *   niblink ibackup 1
 *   name <TAB> calculator
 *   model <TAB> HP48GX
 *   date <TAB> YYYY-MM-DD HH:MM:SS
 *   home <TAB> 0|1
 *   ports <TAB> numbers, blank separated
 *   cut <TAB> 0|1
 *   # (comment lines are skipped)
 *   one line per entry, 15 columns:
 *   kind(V D L B) depth parent hidden id(hex of HP characters, - = none) prolog(hex) size crc(-1 none)
 *   key(- = none) hdr(hex nibbles, - = none) port libnum attached file(- = none) name(UTF-8, last)
 * Tabs, newlines and other control characters in the human columns become blanks; ids are hex. */
#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include "bstore.h"
#include "restore.h"
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#define mk1(p) _mkdir(p)
#else
#include <dirent.h>
#define mk1(p) mkdir(p, 0777)
#endif
#define ISSEP(c) ((c) == '/' || (c) == '\\')
#define ISDIR(st) (((st).st_mode & S_IFMT) == S_IFDIR)

#define MAGIC "niblink ibackup 1"
#define NCOL 15

static int say(char *msg, const char *fmt, const char *a)
{
    if (msg)
        snprintf(msg, NL_MSGLEN, fmt, a);
    return NL_ERR;
}

/* ---- keys and object files ---- */
static int keyok(const char *k)
{
    if (strlen(k) != 24)
        return 0;
    for (int i = 0; i < 24; i++)
        if (!isxdigit((unsigned char)k[i]))
            return 0;
    return 1;
}

void bs_key(const uint8_t *nibs, long n, char key[25])
{
    uint64_t h = 14695981039346656037ULL;
    unsigned long c = 0;
    uint8_t buf[4096];
    for (long i = 0; i < n; i += 8192) {            /* 4096 bytes = 8192 nibbles at a time */
        long m = n - i < 8192 ? n - i : 8192, nb = (m + 1) / 2;
        for (long j = 0; j < m; j++) {
            h = (h ^ (nibs[i + j] & 15)) * 1099511628211ULL;
            if (j & 1)
                buf[j >> 1] |= (uint8_t)((nibs[i + j] & 15) << 4);
            else
                buf[j >> 1] = (uint8_t)(nibs[i + j] & 15);
        }
        c = nl_crc32(c, buf, (size_t)nb);
    }
    snprintf(key, 25, "%016llx%08lx", (unsigned long long)h, c & 0xFFFFFFFFUL);
}

/* mkdir -p: the drive ("X:") or UNC ("\\\\server\\share") prefix is left alone; both separators split */
static int mkdirs(const char *path)
{
    char p[1024];
    struct stat st;
    char *s = p;
    snprintf(p, sizeof p, "%s", path);
    if (p[0] && p[1] == ':')
        s = p + 2;
    else if (ISSEP(p[0]) && ISSEP(p[1])) {          /* UNC: skip server and share */
        s = p + 2;
        for (int k = 0; k < 2; k++) {
            while (*s && !ISSEP(*s))
                s++;
            while (ISSEP(*s) && k == 0)
                s++;
        }
    }
    char *base = s;
    while (ISSEP(*s))
        s++;
    for (; ; s++) {
        if (ISSEP(*s) || !*s) {
            char c = *s;
            if (s > base && !ISSEP(s[-1])) {
                *s = 0;
                if (mk1(p) && errno != EEXIST && (stat(p, &st) || !ISDIR(st)))
                    return -1;
                *s = c;
            }
            if (!c)
                break;
        }
    }
    return stat(p, &st) || !ISDIR(st) ? -1 : 0;
}

static int objpath(const char *dir, const char *key, char *p, size_t max)
{
    return snprintf(p, max, "%s/objects/%s.hp", dir, key) >= (int)max;
}

int bs_has(const char *dir, const char *key)
{
    char p[1100];
    struct stat st;
    return keyok(key) && !objpath(dir, key, p, sizeof p) && !stat(p, &st);
}

int bs_put(const char *dir, const uint8_t *nibs, long n, char key[25], char *msg)
{
    char p[1100], t[1110], od[1100];
    bs_key(nibs, n, key);
    if (snprintf(od, sizeof od, "%s/objects", dir) >= (int)sizeof od || objpath(dir, key, p, sizeof p))
        return say(msg, "%s: path too long", dir);
    if (mkdirs(od))
        return say(msg, "%s: cannot create", od);
    if (bs_has(dir, key))
        return NL_OK;
    snprintf(t, sizeof t, "%s.tmp", p);
    int r = nl_write_hpfile(t, nibs, n, 'G', msg);   /* (the store's own file: shared by key, any model) */
    if (r) {
        remove(t);
        return r;
    }
    if (rename(t, p)) {
        remove(t);
        return say(msg, "%s: cannot write", p);
    }
    return NL_OK;
}

int bs_get(const char *dir, const char *key, uint8_t **nibs, long *n, char *msg)
{
    char p[1100], k2[25];
    int r;
    if (!keyok(key) || objpath(dir, key, p, sizeof p))
        return say(msg, "bad object key %s", key);
    if ((r = nl_read_hpfile(p, nibs, n, msg)))
        return r;
    bs_key(*nibs, *n, k2);
    if (strcmp(k2, key)) {
        free(*nibs);
        *nibs = NULL;
        return say(msg, "%s: object file damaged", p);
    }
    return NL_OK;
}

/* ---- the manifest ---- */
int bs_add(bsman_t *m, bsent_t **e)
{
    if (!m->e || (m->n >= 16 && !(m->n & (m->n - 1)))) {    /* capacity = next power of two, min 16 */
        bsent_t *x = realloc(m->e, (size_t)(m->n ? 2 * m->n : 16) * sizeof *x);
        if (!x)
            return NL_ENOMEM;
        m->e = x;
    }
    *e = &m->e[m->n++];
    memset(*e, 0, sizeof **e);
    return NL_OK;
}

void bs_free(bsman_t *m)
{
    free(m->e);
    memset(m, 0, sizeof *m);
}

static void clean(char *d, size_t max, const char *s)
{
    size_t i = 0;
    for (; s[i] && i + 1 < max; i++)
        d[i] = (unsigned char)s[i] < 32 || s[i] == 127 ? ' ' : s[i];
    d[i] = 0;
}

static void hexout(FILE *f, const uint8_t *d, int n, int nibs)
{
    if (!n)
        fputc('-', f);
    for (int i = 0; i < n; i++)
        fprintf(f, nibs ? "%x" : "%02x", d[i]);
}

/* "name_YYYY-MM-DD_HH-MM-SS.txt": no spaces, no path separators */
static int manname(const bsman_t *m, char *out, size_t max)
{
    char nm[64], dt[20];
    clean(nm, sizeof nm, m->name);
    clean(dt, sizeof dt, m->date);
    for (char *s = nm; *s; s++)         /* valid on Windows too */
        if (strchr("\\/:*?\"<>| ", *s))     /* no spaces in file names (user) */
            *s = '_';
    for (size_t l = strlen(nm); l && nm[l - 1] == '.'; )
        nm[--l] = '_';
    for (char *s = dt; *s; s++)
        if (*s == ':' || *s == ' ')
            *s = *s == ':' ? '-' : '_';
    return snprintf(out, max, "%s_%s.txt", *nm ? nm : "unnamed", dt) >= (int)max;
}

int bs_write(const char *dir, bsman_t *m, char *msg)
{
    char fn[200], t[1040];
    struct stat st;
    if (!*m->date)
        return say(msg, "%s: no date", "manifest");
    if (manname(m, fn, sizeof fn) || snprintf(m->path, sizeof m->path, "%s/%s", dir, fn) >= (int)sizeof m->path)
        return say(msg, "%s: name too long", dir);
    if (mkdirs(dir))
        return say(msg, "%s: cannot create", dir);
    if (!stat(m->path, &st))
        return say(msg, "%s exists", m->path);
    snprintf(t, sizeof t, "%s.tmp", m->path);
    FILE *f = fopen(t, "wb");
    if (!f)
        return say(msg, "%s: cannot create", t);
    char nm[64], md[16], dt[20], c1[300], c2[200];
    clean(nm, sizeof nm, m->name);
    clean(md, sizeof md, m->model);
    clean(dt, sizeof dt, m->date);
    fprintf(f, MAGIC "\nname\t%s\nmodel\t%s\ndate\t%s\nhome\t%d\nports\t", nm, md, dt, m->home ? 1 : 0);
    int first = 1;
    for (int k = 0; k < 64; k++)
        if (m->ports >> k & 1)
            fprintf(f, first ? "%d" : " %d", k), first = 0;
    fprintf(f, "\ncut\t%d\n# kind depth parent hidden id prolog size crc key hdr port libnum attached file name\n",
            m->cut ? 1 : 0);
    for (int i = 0; i < m->n; i++) {
        const bsent_t *e = &m->e[i];
        fprintf(f, "%c\t%d\t%d\t%d\t", "VDLBF"[e->kind >= 0 && e->kind <= BS_FLAGS ? e->kind : 0], e->depth, e->parent, e->hidden ? 1 : 0);
        hexout(f, e->id, e->idlen < 0 ? 0 : e->idlen > 128 ? 128 : e->idlen, 0);
        fprintf(f, "\t%05X\t%ld\t%ld\t%s\t", e->prolog, e->size, e->crc, *e->key ? e->key : "-");
        hexout(f, e->hdr, e->nhdr < 0 ? 0 : e->nhdr > (int)sizeof e->hdr ? (int)sizeof e->hdr : e->nhdr, 1);
        clean(c1, sizeof c1, e->file);
        clean(c2, sizeof c2, e->name);
        fprintf(f, "\t%d\t%d\t%d\t%s\t%s\n", e->port, e->libnum, e->attached ? 1 : 0, *c1 ? c1 : "-", c2);
    }
    int ok = !ferror(f);
    if (fclose(f))
        ok = 0;
    if (!ok || rename(t, m->path)) {
        remove(t);
        return say(msg, "%s: write error", m->path);
    }
    return NL_OK;
}

static int num(const char *s, long *v, int base)
{
    char *e;
    errno = 0;
    *v = strtol(s, &e, base);
    return *s && !*e && !errno;
}

static int unhex(const char *s, uint8_t *out, int max, int nibs)   /* "-" = 0 items; returns count or -1 */
{
    if (!strcmp(s, "-"))
        return 0;
    size_t l = strlen(s);
    int w = nibs ? 1 : 2, n = (int)(l / (size_t)w);
    if (l % (size_t)w || n > max)
        return -1;
    for (int i = 0; i < n; i++) {
        int v = 0;
        for (int j = 0; j < w; j++) {
            int c = (unsigned char)s[i * w + j];
            if (!isxdigit(c))
                return -1;
            v = v * 16 + (c <= '9' ? c - '0' : (c | 32) - 'a' + 10);
        }
        out[i] = (uint8_t)v;
    }
    return n;
}

/* one header line; 1 = taken, 0 = not a header line */
static int hdrline(bsman_t *m, char *line)
{
    char *v = strchr(line, '\t');
    if (!v)
        return 0;
    *v++ = 0;
    if (!strcmp(line, "name"))
        snprintf(m->name, sizeof m->name, "%s", v);
    else if (!strcmp(line, "model"))
        snprintf(m->model, sizeof m->model, "%s", v);
    else if (!strcmp(line, "date"))
        snprintf(m->date, sizeof m->date, "%s", v);
    else if (!strcmp(line, "home"))
        m->home = *v == '1';
    else if (!strcmp(line, "cut"))
        m->cut = *v == '1';
    else if (!strcmp(line, "ports")) {
        m->ports = 0;
        for (char *s = v; *s; ) {
            char *e;
            long k = strtol(s, &e, 10);
            if (e == s)
                break;
            if (k >= 0 && k < 64)
                m->ports |= (uint64_t)1 << k;
            s = e;
        }
    } else {
        v[-1] = '\t';          /* an entry line: as it was */
        return 0;
    }
    return 1;
}

static int getline_(FILE *f, char *line, size_t max)    /* 1 line, no newline; 0 = EOF, -1 = too long */
{
    if (!fgets(line, (int)max, f))
        return 0;
    size_t l = strlen(line);
    if (l && line[l - 1] == '\n')
        line[--l] = 0;
    else if (l + 1 == max)
        return -1;
    if (l && line[l - 1] == '\r')
        line[l - 1] = 0;
    return 1;
}

int bs_read(const char *path, bsman_t *m, char *msg)
{
    char line[4096];
    FILE *f = fopen(path, "rb");
    int r, ln = 1;
    memset(m, 0, sizeof *m);
    if (!f)
        return say(msg, "%s: cannot open", path);
    snprintf(m->path, sizeof m->path, "%s", path);
    if (getline_(f, line, sizeof line) != 1 || strcmp(line, MAGIC)) {
        fclose(f);
        return say(msg, "%s: not a niblink incremental backup", path);
    }
    while ((r = getline_(f, line, sizeof line)) == 1) {
        ln++;
        if (!*line || *line == '#' || hdrline(m, line))
            continue;
        char *c[NCOL];
        int nc = 0;
        for (char *s = line; nc < NCOL; ) {
            c[nc++] = s;
            if (nc == NCOL || !(s = strchr(s, '\t')))
                break;
            *s++ = 0;
        }
        const char *k = strchr("VDLBF", *line);
        long v[7];
        bsent_t *e;
        if (nc < NCOL || !k || !*k || line[1] || !num(c[1], &v[0], 10) || !num(c[2], &v[1], 10) ||
            !num(c[3], &v[2], 10) || !num(c[5], &v[3], 16) || !num(c[6], &v[4], 10) || !num(c[7], &v[5], 10) ||
            !num(c[10], &v[6], 10))
            goto bad;
        long lib, att;
        if (!num(c[11], &lib, 10) || !num(c[12], &att, 10))
            goto bad;
        int kind = (int)(k - "VDLBF");
        if (kind <= BS_DIR && (v[1] < -1 || v[1] >= m->n || (v[1] >= 0 && m->e[v[1]].kind != BS_DIR)))
            goto bad;
        if (strcmp(c[8], "-") && !keyok(c[8]))
            goto bad;
        if ((r = bs_add(m, &e))) {
            fclose(f);
            bs_free(m);
            return say(msg, "%s: out of memory", path), r;
        }
        e->kind = kind;
        e->depth = (int)v[0];
        e->parent = (int)v[1];
        e->hidden = (int)v[2];
        e->prolog = (unsigned)v[3];
        e->size = v[4];
        e->crc = v[5];
        e->port = (int)v[6];
        e->libnum = (int)lib;
        e->attached = (int)att;
        e->idlen = unhex(c[4], e->id, 128, 0);
        e->nhdr = unhex(c[9], e->hdr, (int)sizeof e->hdr, 1);
        if (e->idlen < 0 || e->nhdr < 0)
            goto bad;
        if (strcmp(c[8], "-"))
            snprintf(e->key, sizeof e->key, "%s", c[8]);
        if (strcmp(c[13], "-"))
            snprintf(e->file, sizeof e->file, "%s", c[13]);
        snprintf(e->name, sizeof e->name, "%s", c[14]);
    }
    fclose(f);
    if (r < 0) {
        bs_free(m);
        return say(msg, "%s: line too long", path);
    }
    if (!*m->date) {
        bs_free(m);
        return say(msg, "%s: no date", path);
    }
    return NL_OK;
bad:
    fclose(f);
    bs_free(m);
    if (msg)
        snprintf(msg, NL_MSGLEN, "%s: line %d is wrong", path, ln);
    return NL_ERR;
}

int bs_same(const bsman_t *a, const bsman_t *b)
{
    if (a->n != b->n || a->home != b->home || a->ports != b->ports || a->cut != b->cut)
        return 0;
    for (int i = 0; i < a->n; i++) {
        const bsent_t *x = &a->e[i], *y = &b->e[i];
        if (x->kind != y->kind || x->depth != y->depth || x->parent != y->parent || !x->hidden != !y->hidden ||
            x->idlen != y->idlen || memcmp(x->id, y->id, (size_t)x->idlen) || x->prolog != y->prolog ||
            x->size != y->size || x->crc != y->crc || strcmp(x->key, y->key) || x->nhdr != y->nhdr ||
            memcmp(x->hdr, y->hdr, (size_t)x->nhdr) || x->port != y->port || x->libnum != y->libnum ||
            !x->attached != !y->attached || strcmp(x->file, y->file))
            return 0;
    }
    return 1;
}

void bs_path(const bsman_t *m, int i, char *out, size_t max)
{
    const bsent_t *e = &m->e[i];
    char *o = out, *end = out + max;
    int chain[64], nc = 0;
    if (!max)
        return;
    *out = 0;
#define PUT(...) do { if (o < end) o += snprintf(o, (size_t)(end - o), __VA_ARGS__); } while (0)
    if (e->kind == BS_FLAGS) {
        PUT("flags");
    } else if (e->kind == BS_LIB) {
        PUT("p%d/lib%d", e->port, e->libnum);
    } else if (e->kind == BS_BAK) {
        PUT("p%d/bak/", e->port);
        for (int j = 0; j < e->idlen; j++)
            PUT("%02x", e->id[j]);
    } else {
        for (int j = i; j >= 0 && nc < 64; j = m->e[j].parent)
            chain[nc++] = j;
        PUT("%s%s", e->hidden ? "h" : "", e->kind == BS_DIR ? "dir" : "var");
        for (int k = nc - 1; k >= 0; k--) {
            const bsent_t *c = &m->e[chain[k]];
            PUT("/");
            if (!c->idlen)
                PUT("-");
            for (int j = 0; j < c->idlen; j++)
                PUT("%02x", c->id[j]);
        }
    }
#undef PUT
    if (o >= end)
        out[max - 1] = 0;
}

/* ---- listing ---- */
static int cmpinfo(const void *a, const void *b)
{
    const bsinfo_t *x = a, *y = b;
    int c = strcmp(x->name, y->name);
    return c ? c : strcmp(y->date, x->date);
}

/* one manifest's header into bsinfo (the listing: only *.txt that start with the magic) */
static int addinfo(bslist_t *l, int *cap, const char *dir, const char *fname)
{
    size_t nl = strlen(fname);
    char line[4096];
    bsman_t m;
    if (nl < 5 || strcmp(fname + nl - 4, ".txt") || fname[0] == '.')
        return NL_OK;
    memset(&m, 0, sizeof m);
    if (snprintf(m.path, sizeof m.path, "%s/%s", dir, fname) >= (int)sizeof m.path) {
        l->nbad++;
        return NL_OK;
    }
    FILE *f = fopen(m.path, "rb");
    if (!f) {
        l->nbad++;
        return NL_OK;
    }
    int ok = getline_(f, line, sizeof line) == 1 && !strcmp(line, MAGIC);
    for (int k = 0; ok && k < 40 && getline_(f, line, sizeof line) == 1; k++) {
        if (!*line || *line == '#')
            continue;
        if (!hdrline(&m, line))
            break;              /* the first entry line */
    }
    fclose(f);
    if (ok && !*m.date)
        l->nbad++;              /* a manifest without its date: not listed, but its objects stay */
    if (!ok || !*m.date)
        return NL_OK;
    if (l->n == *cap) {
        bsinfo_t *x = realloc(l->b, (size_t)(*cap = *cap ? 2 * *cap : 16) * sizeof *x);
        if (!x)
            return NL_ENOMEM;
        l->b = x;
    }
    bsinfo_t *b = &l->b[l->n++];
    snprintf(b->name, sizeof b->name, "%s", m.name);
    snprintf(b->date, sizeof b->date, "%s", m.date);
    snprintf(b->path, sizeof b->path, "%s", m.path);
    return NL_OK;
}

/* the directory scan, the one OS-specific part: calls addinfo per file name; 1 = no such dir */
static int scandir_(const char *dir, bslist_t *l, int *cap, int *missing)
{
    int r = NL_OK;
    *missing = 0;
#ifdef _WIN32
    char pat[1100];
    WIN32_FIND_DATAA fd;
    snprintf(pat, sizeof pat, "%s/*", dir);
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        *missing = GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
        return *missing ? NL_OK : NL_ERR;
    }
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            r = addinfo(l, cap, dir, fd.cFileName);
    } while (!r && FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    struct dirent *de;
    if (!d) {
        *missing = errno == ENOENT;
        return *missing ? NL_OK : NL_ERR;
    }
    while (!r && (de = readdir(d)))
        r = addinfo(l, cap, dir, de->d_name);
    closedir(d);
#endif
    return r;
}

int bs_list(const char *dir, bslist_t *l, char *msg)
{
    int cap = 0, missing, r;
    l->b = NULL;
    l->n = l->nbad = 0;
    r = scandir_(dir, l, &cap, &missing);
    if (r) {
        bs_list_free(l);
        return r == NL_ENOMEM ? r : say(msg, "%s: cannot open", dir);
    }
    if (l->n > 1)
        qsort(l->b, (size_t)l->n, sizeof *l->b, cmpinfo);
    return NL_OK;
}

void bs_list_free(bslist_t *l)
{
    free(l->b);
    l->b = NULL;
    l->n = 0;
}

/* ---- objects ---- */
typedef struct { uint8_t *p; long n, cap; } buf_t;

static int bput(buf_t *b, const uint8_t *d, long n)
{
    if (b->n + n > b->cap) {
        long c = b->cap ? b->cap : 4096;
        while (c < b->n + n)
            c *= 2;
        uint8_t *x = realloc(b->p, (size_t)c);
        if (!x)
            return NL_ENOMEM;
        b->p = x;
        b->cap = c;
    }
    memcpy(b->p + b->n, d, (size_t)n);
    b->n += n;
    return NL_OK;
}

static int bnum(buf_t *b, unsigned long v)
{
    uint8_t t[6];
    nl_num_nibs(v, t);
    return bput(b, t, 5);
}

static int bbyte(buf_t *b, int v)
{
    uint8_t t[2] = { (uint8_t)(v & 15), (uint8_t)(v >> 4 & 15) };
    return bput(b, t, 2);
}

/* the directory object of entry idx (-1 = HOME) with attached field hdr, appended to b */
static int build_dir(const char *dir, const bsman_t *m, int idx, const uint8_t *hdr, int nhdr, int depth,
                     buf_t *b, char *msg)
{
    static const uint8_t none[3] = { 0xF, 0xF, 7 };
    long q, prev = -1;
    int r;
    if (depth > 64)
        return say(msg, "%s: directories nested too deep", m->path);
    if (nhdr < 3) {
        hdr = none;
        nhdr = 3;
    }
    if ((r = bnum(b, 0x02A96)) || (r = bput(b, hdr, nhdr)))
        return r;
    q = b->n;
    if ((r = bnum(b, 0)))
        return r;
    for (int j = idx + 1; j < m->n; j++) {
        const bsent_t *e = &m->e[j];
        if (e->kind > BS_DIR || e->parent != idx)
            continue;
        long link = prev < 0 ? 0 : b->n - prev;     /* from the link field back to the previous name field */
        if ((r = bnum(b, (unsigned long)link)))
            return r;
        prev = b->n;
        if (e->idlen) {
            if ((r = bbyte(b, e->idlen)))
                return r;
            for (int i = 0; i < e->idlen; i++)
                if ((r = bbyte(b, e->id[i])))
                    return r;
            if ((r = bbyte(b, e->idlen)))
                return r;
        } else if ((r = bbyte(b, 0)))           /* the null name: one length byte */
            return r;
        if (e->kind == BS_DIR) {
            if ((r = build_dir(dir, m, j, e->hdr, e->nhdr, depth + 1, b, msg)))
                return r;
        } else {
            uint8_t *o;
            long n;
            if ((r = bs_get(dir, e->key, &o, &n, msg)))
                return r;
            if (n != e->size) {
                free(o);
                return say(msg, "%s: object size differs from the manifest", e->key);
            }
            r = bput(b, o, n);
            free(o);
            if (r)
                return r;
        }
    }
    if (prev >= 0)
        nl_num_nibs((unsigned long)(prev - q), b->p + q);
    return NL_OK;
}

int bs_home(const char *dir, const bsman_t *m, uint8_t **out, long *n, char *msg)
{
    buf_t b = { 0 };
    static const uint8_t none[3] = { 0xF, 0xF, 7 };
    int r;
    if (!m->home)
        return say(msg, "%s: no HOME in this backup", m->path);
    if ((r = build_dir(dir, m, -1, none, 3, 0, &b, msg))) {
        free(b.p);
        if (r == NL_ENOMEM)
            say(msg, "%s: out of memory", "HOME");
        return r;
    }
    r = nl_backup((const unsigned char *)"HOME", 4, b.p, b.n, out, n);
    free(b.p);
    return r;
}

int bs_object(const char *dir, const bsman_t *m, int i, uint8_t **out, long *n, char *msg)
{
    const bsent_t *e;
    if (i < 0 || i >= m->n)
        return say(msg, "%s: no such entry", m->path);
    e = &m->e[i];
    if (e->kind == BS_DIR) {
        buf_t b = { 0 };
        int r = build_dir(dir, m, i, e->hdr, e->nhdr, 0, &b, msg);
        if (r) {
            free(b.p);
            return r;
        }
        *out = b.p;
        *n = b.n;
        return NL_OK;
    }
    return bs_get(dir, e->key, out, n, msg);
}

int bs_modelc(const bsman_t *m)
{
    return strstr(m->model, "49") ? '9' : strstr(m->model, "SX") ? 'S' : 'G';
}

int bs_export(const char *dir, const bsman_t *m, const char *zip, char *msg)
{
    nl_zip_t *z;
    struct stat st;
    uint8_t *o = NULL;
    long n;
    int r;
    size_t mann = 0, cap = 0, hln = 0;
    char *man = NULL, line[1000], nm[300], *hl = NULL;   /* hl: HOME's entries, listed after the files */
    if (!stat(zip, &st))
        return say(msg, "%s exists", zip);
    if ((r = nl_zip_create(&z, zip, msg)))
        return r;
#define MAN(...) do { int l_ = snprintf(line, sizeof line, __VA_ARGS__); \
                      if (l_ >= (int)sizeof line) l_ = (int)sizeof line - 1; \
                      if (mann + (size_t)l_ + 1 > cap) { char *x_ = realloc(man, cap = 2 * (mann + (size_t)l_) + 256); \
                          if (!x_) { r = NL_ENOMEM; goto out; } man = x_; } \
                      memcpy(man + mann, line, (size_t)l_ + 1); mann += (size_t)l_; } while (0)
    MAN("niblink backup 2\nmodel %s\ndate %s\n", m->model, m->date);
    MAN("# file\tport\tkind\tnumber or name\tattached\tnibbles\tcrc\n");
    if (m->home) {
        if ((r = bs_home(dir, m, &o, &n, msg)) || (r = nl_zip_add_hp(z, "HOME.hp", o, n, bs_modelc(m), msg)))
            goto out;
        MAN("HOME.hp\t-\thome\tHOME\t-\t%ld\t%04X\n", n, nl_crc(o, (size_t)n, 0));
        if ((r = rs_lines(o, n, &hl, &hln, msg)))
            goto out;
        free(o);
        o = NULL;
    }
    for (int i = 0; i < m->n; i++)
        if (m->e[i].kind == BS_FLAGS) {
            if ((r = bs_get(dir, m->e[i].key, &o, &n, msg)) || (r = nl_zip_add_hp(z, "flags.hp", o, n, bs_modelc(m), msg)))
                goto out;
            MAN("flags.hp\t-\tflags\tRCLF\t-\t%ld\t%04X\n", n, nl_crc(o, (size_t)n, 0));
            free(o);
            o = NULL;
        }
    for (int i = 0; i < m->n; i++) {
        const bsent_t *e = &m->e[i];
        if (e->kind != BS_LIB && e->kind != BS_BAK)
            continue;
        if ((r = bs_get(dir, e->key, &o, &n, msg)))
            goto out;
        if (*e->file)
            snprintf(nm, sizeof nm, "%s", e->file);
        else
            snprintf(nm, sizeof nm, "port%d/%d.%s", e->port, e->kind == BS_LIB ? e->libnum : i,
                     e->kind == BS_LIB ? "lib" : "bak");
        if ((r = nl_zip_add_hp(z, nm, o, n, bs_modelc(m), msg)))
            goto out;
        if (e->kind == BS_LIB)
            MAN("%s\t%d\tlib\t%d\t%s\t%ld\t%04X\n", nm, e->port, e->libnum, e->attached ? "attached" : "-", n,
                nl_crc(o, (size_t)n, 0));
        else {
            char *u = nm + strlen(nm) + 1;      /* the name column: tabs and newlines out */
            clean(u, sizeof nm - (size_t)(u - nm), e->name);
            MAN("%s\t%d\tbak\t%s\t-\t%ld\t%04X\n", e->file, e->port, u, n, nl_crc(o, (size_t)n, 0));
        }
        free(o);
        o = NULL;
    }
    if (m->cut)
        MAN("# incomplete: an unknown object stopped the walk of a port\n");
    if (hl) {
        char *x = realloc(man, mann + hln + 1);
        if (!x) {
            free(hl);
            r = NL_ENOMEM;
            goto out;
        }
        man = x;
        memcpy(man + mann, hl, hln + 1);
        mann += hln;
        free(hl);
        hl = NULL;
    }
    r = nl_zip_add(z, "manifest.txt", (const uint8_t *)man, mann, msg);
#undef MAN
out:
    free(o);
    free(man);
    free(hl);
    if (r == NL_ENOMEM)
        say(msg, "%s: out of memory", "export");
    if (r) {
        nl_zip_close(z, 0, NULL);
        return r;
    }
    return nl_zip_close(z, 1, msg);
}

/* ---- deleting: one backup, all but the newest k of a calculator; then the objects none uses ---- */
typedef struct { char **k; int n, cap; } keyset_t;

static int keyadd(keyset_t *s, const char *k)
{
    if (s->n == s->cap) {
        char **x = realloc(s->k, (size_t)(s->cap = s->cap ? 2 * s->cap : 256) * sizeof *x);
        if (!x)
            return NL_ENOMEM;
        s->k = x;
    }
    size_t l = strlen(k) + 1;
    if (!(s->k[s->n] = malloc(l)))
        return NL_ENOMEM;
    memcpy(s->k[s->n++], k, l);
    return NL_OK;
}

static int keycmp(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static int objfiles(const char *dir, keyset_t *out)  /* objects/<key>.hp (and leftover .tmp) names */
{
    char od[1100];
    snprintf(od, sizeof od, "%s/objects", dir);
#ifdef _WIN32
    char pat[1200];
    WIN32_FIND_DATAA fd;
    snprintf(pat, sizeof pat, "%s/*", od);
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return NL_OK;
    int r = NL_OK;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != '.' && strlen(fd.cFileName) < 64)
            r = keyadd(out, fd.cFileName);
    } while (!r && FindNextFileA(h, &fd));
    FindClose(h);
    return r;
#else
    DIR *d = opendir(od);
    struct dirent *de;
    int r = NL_OK;
    if (!d)
        return errno == ENOENT ? NL_OK : NL_ERR;
    while (!r && (de = readdir(d)))
        if (de->d_name[0] != '.' && strlen(de->d_name) < 64)
            r = keyadd(out, de->d_name);
    closedir(d);
    return r;
#endif
}

#define PRUNE_AGE (6 * 3600)        /* s: an unused object file younger than this stays */

int bs_prune(const char *dir, long *nrm, char *msg)
{
    bslist_t l;
    keyset_t used = { 0 }, files = { 0 };
    int r;
    char p[1200];
    *nrm = 0;
    if ((r = bs_list(dir, &l, msg)))
        return r;
    if (l.nbad) {                       /* a manifest not listed may use them: nothing removed */
        bs_list_free(&l);
        return NL_OK;
    }
    for (int i = 0; i < l.n && !r; i++) {
        bsman_t m;
        if ((r = bs_read(l.b[i].path, &m, msg)))
            break;                      /* an unreadable manifest: nothing removed (it may use them) */
        for (int j = 0; j < m.n && !r; j++)
            if (*m.e[j].key)
                r = keyadd(&used, m.e[j].key);
        bs_free(&m);
    }
    if (!r)
        r = objfiles(dir, &files);
    if (!r) {
        qsort(used.k, (size_t)used.n, sizeof *used.k, keycmp);
        for (int i = 0; i < files.n; i++) {
            char k[25], *dot = strchr(files.k[i], '.');
            int keep = 0;
            if (dot && !strcmp(dot, ".hp") && dot - files.k[i] == 24) {
                char *kp = k;
                snprintf(k, sizeof k, "%.24s", files.k[i]);
                keep = used.n && bsearch(&kp, used.k, (size_t)used.n, sizeof *used.k, keycmp) != NULL;
            } else if (!dot || strcmp(dot, ".hp.tmp"))  /* (bs_put's: <key>.hp.tmp) */
                keep = 1;               /* not ours: left alone */
            snprintf(p, sizeof p, "%s/objects/%s", dir, files.k[i]);
            /* a young one may be a backup's still being written (its manifest comes last; another
               process may run it): a later prune takes it */
            struct stat st;
            if (!keep && !stat(p, &st) && time(NULL) - st.st_mtime < PRUNE_AGE)
                keep = 1;
            if (!keep && !remove(p))
                (*nrm)++;
        }
    } else if (r == NL_ENOMEM)
        say(msg, "%s: out of memory", dir);
    for (int i = 0; i < used.n; i++)
        free(used.k[i]);
    for (int i = 0; i < files.n; i++)
        free(files.k[i]);
    free(used.k);
    free(files.k);
    bs_list_free(&l);
    return r;
}

int bs_delete(const char *dir, const char *path, long *nrm, char *msg)
{
    *nrm = 0;
    if (remove(path))
        return say(msg, "%s: cannot delete", path);
    return bs_prune(dir, nrm, msg);
}

int bs_thin(const char *dir, const char *name, int keep, int *ndel, long *nrm, char *msg)
{
    bslist_t l;
    int r, k = 0;
    *ndel = 0;
    *nrm = 0;
    if (keep <= 0)
        return NL_OK;
    if ((r = bs_list(dir, &l, msg)))
        return r;
    for (int i = 0; i < l.n; i++)       /* newest first within a name */
        if (!strcmp(l.b[i].name, name) && ++k > keep && !remove(l.b[i].path))
            (*ndel)++;
    bs_list_free(&l);
    return *ndel ? bs_prune(dir, nrm, msg) : NL_OK;
}
