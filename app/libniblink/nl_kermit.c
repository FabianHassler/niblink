/* nl_kermit.c: the PC side of the HP48's own Kermit server (right-shift + right arrow), just enough
 * to start NIBLINK from it and to install NIBLINK on an HP without it (no warm start, see nlinst).
 * Checked in Emu48 (GX rev R): the server takes I, S F D Z B (a file with an HPHP48- header is
 * stored as the object itself), C (REMOTE HOST: the command line runs, the stack comes back as a
 * text transfer S X D Z B) and G F (FINISH). It offers 94-byte packets, block check 1, '#' control
 * prefix, no 8-bit prefix (8N1: high bytes go raw), no long packets, no windows. 9600 only (the
 * GX refuses 15360 in IOPAR). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "niblink.h"
#include "nl_port.h"

#define SOH 1
#define TC(x) ((uint8_t)((x) + 32))

static int kfail(nl_t *hp, int code, const char *what)
{
    snprintf(hp->msg, NL_MSGLEN, "Kermit: %s", what);
    return code;
}

static uint8_t chk1(const uint8_t *b, size_t n)
{
    unsigned s = 0;
    for (size_t i = 0; i < n; i++)
        s += b[i];
    s &= 0xFFF;
    return TC((s + ((s & 192) >> 6)) & 63);
}

static double klog0 = -1;               /* NL_KLOG set: each packet with its time on stderr */
static void klog(const char *dir, int seq, char type, size_t n)
{
    static int on = -1;
    if (on < 0)
        on = getenv("NL_KLOG") != NULL;
    if (!on)
        return;
    if (klog0 < 0)
        klog0 = nlp_now();
    fprintf(stderr, "kermit %8.3f %s %c %2d %3zu\n", nlp_now() - klog0, dir, type, seq, n);
}

static int kput(nl_t *hp, int seq, char type, const uint8_t *d, size_t n)
{
    klog(">", seq, type, n);
    uint8_t p[100];
    if (n > 91)
        return kfail(hp, NL_ERR, "packet too long");
    p[0] = SOH;
    p[1] = TC(n + 3);
    p[2] = TC(seq & 63);
    p[3] = (uint8_t)type;
    memcpy(p + 4, d, n);
    p[4 + n] = chk1(p + 1, n + 3);
    p[5 + n] = '\r';
    hp->st_out += (long)n + 6;
    return nlp_write(hp, p, n + 6);
}

typedef struct { char type; int seq; uint8_t d[96]; size_t n; } kpkt_t;

/* the next good packet within t s: NL_OK, NL_ETIMEOUT, NL_EIO, NL_ECANCEL */
static int ksoh;                        /* the next kget's packet: its SOH was read already */
static int ksyntax;                     /* the last kx failed on the HP's E packet "Invalid Syntax" */
/* the server's reply ended (its B, our ACK): the server starts its wait again and drops what
   comes meanwhile (an I sent at once was lost: 5 s for its resend); the next transfer waits
   KSETTLE s after it. After our own transfers (our B, its ACK) it is ready at once. */
#ifndef KSETTLE
#define KSETTLE 0.15
#endif
static double kend;
static void ksettle(void)
{
    double w = kend + KSETTLE - nlp_now();
    if (w > 0)
        nlp_nap(w);
}

static int kget(nl_t *hp, kpkt_t *k, double t)
{
    uint8_t b[100];
    size_t n = 0;
    if (ksoh)
        b[n++] = SOH, ksoh = 0;
    double end = nlp_now() + t;
    for (;;) {
        if (hp->cancel)
            return kfail(hp, NL_ECANCEL, "canceled");
        double w = end - nlp_now();
        if (w <= 0)
            return kfail(hp, NL_ETIMEOUT, "no answer");
        uint8_t c;
        int r = nlp_read(hp, &c, 1, w > 0.25 ? 250 : (int)(w * 1000) + 1);
        if (r < 0)
            return kfail(hp, NL_EIO, "the serial line failed");
        if (r == 0)
            continue;
        hp->st_in++;
        if (c == SOH) {
            n = 0;
            b[n++] = c;
            continue;
        }
        if (!n)
            continue;
        b[n++] = c;
        if (n >= 2 && (n == sizeof b || (b[1] >= 35 && n >= (size_t)(b[1] - 32) + 2))) {
            size_t len = (size_t)(b[1] - 32);       /* seq type data check */
            if (n == sizeof b || len < 3) {
                n = 0;
                continue;
            }
            if (chk1(b + 1, len) == b[len + 1]) {
                k->seq = b[2] - 32;
                k->type = (char)b[3];
                k->n = len - 3;
                memcpy(k->d, b + 4, k->n);
                klog("<", k->seq, k->type, k->n);
                return NL_OK;
            }
            n = 0;                      /* bad check: wait for the resend */
        }
    }
}

/* send a packet, wait for its answer (Y/N/E or, after C, the reply's S); resend on N or timeout */
static int kx(nl_t *hp, int seq, char type, const uint8_t *d, size_t n, kpkt_t *k, double t)
{
    int r = NL_ETIMEOUT;
    for (int i = 0; i < 5; i++) {
        if ((r = kput(hp, seq, type, d, n)))
            return r;
        r = kget(hp, k, t);
        if (r == NL_ETIMEOUT || (r == NL_OK && k->type == 'N'))
            continue;
        if (r)
            return r;
        if (k->type == 'E') {               /* its text: "Invalid Syntax" for a foreign file */
            char m[100], w[140];
            size_t l = k->n < sizeof m - 1 ? k->n : sizeof m - 1;
            memcpy(m, k->d, l);
            m[l] = 0;
            ksyntax = strstr(m, "Invalid Syntax") != NULL;
            snprintf(w, sizeof w, "the HP reported an error: %s", m);
            return kfail(hp, NL_ERR, w);
        }
        return NL_OK;
    }
    return r ? r : kfail(hp, NL_ETIMEOUT, "no answer");
}

/* our parameters: 94-byte packets, 10 s, no padding, CR, '#', no 8-bit prefix, check 1, no repeat */
static const uint8_t sinit[] = { TC(94), TC(10), TC(0), '@', TC(13), '#', 'N', '1', ' ' };

int nl_kermit_probe(nl_t *hp)
{
    kpkt_t k;
    hp->pendn = 0;
    nlp_speed(hp, 9600);
    nlp_flush_in(hp);
    nlp_flush_out(hp);      /* the virtual cable: stale probes while Emu48's end was closed */
    if (kput(hp, 0, 'I', sinit, sizeof sinit))
        return NL_EIO;
    int r = kget(hp, &k, 0.5);
    nlp_nap(0.05);
    nlp_flush_in(hp);
    if (r == NL_OK && k.type == 'Y')
        return 1;
    return r == NL_EIO || r == NL_ECANCEL ? r : 0;
}

/* control characters (also with bit 7) as '#' + c^64, '#' as "##"; 8-bit bytes raw */
static size_t enc1(uint8_t c, uint8_t *o)
{
    uint8_t lo = c & 0x7F;
    if (lo < 32 || lo == 127) {
        o[0] = '#';
        o[1] = c ^ 64;
        return 2;
    }
    if (lo == '#') {
        o[0] = '#';
        o[1] = c;
        return 2;
    }
    o[0] = c;
    return 1;
}

int nl_kermit_send(nl_t *hp, const char *name, const uint8_t *data, size_t n)
{
    kpkt_t k;
    uint8_t d[96];
    int r, seq = 0;
    ksettle();
    if ((r = kx(hp, seq, 'S', sinit, sizeof sinit, &k, 5.0)))
        return r;
    seq++;
    if ((r = kx(hp, seq, 'F', (const uint8_t *)name, strlen(name), &k, 5.0)))
        return r;
    size_t i = 0;
    while (i < n) {
        size_t m = 0;
        while (i < n) {
            uint8_t e[2];
            size_t l = enc1(data[i], e);
            if (m + l > 88)
                break;
            memcpy(d + m, e, l);
            m += l;
            i++;
        }
        seq++;
        if ((r = kx(hp, seq, 'D', d, m, &k, 5.0)))
            return r;
        if (hp->progress)
            hp->progress(hp->pud, (long)(2 * i), (long)(2 * n));
    }
    seq++;
    if ((r = kx(hp, seq, 'Z', NULL, 0, &k, 5.0)))
        return r;
    seq++;
    return kx(hp, seq, 'B', NULL, 0, &k, 5.0);
}

/* NLSRV took the line? W every 0.3 s for secs s: 1 = '!' (NIBLINK answered; the rest of its
   replies dropped), 2 = an SOH came (soh set: a Kermit reply instead), 0 = neither, < 0 error */
static int kwaitw(nl_t *hp, double secs, int soh)
{
    double end = nlp_now() + secs;
    uint8_t c;
    while (nlp_now() < end) {
        if (hp->cancel)
            return kfail(hp, NL_ECANCEL, "canceled");
        if (nlp_write(hp, (const uint8_t *)"W", 1))
            return kfail(hp, NL_EIO, "the serial line failed");
        double t1 = nlp_now() + 0.3;
        while (nlp_now() < t1) {
            int rr = nlp_read(hp, &c, 1, 50);
            if (rr < 0)
                return kfail(hp, NL_EIO, "the serial line failed");
            if (rr == 1 && c == '!') {
                klog("<", 0, '!', 0);
                /* NLSRV answers every W ("!" model CRC): the rest of this reply and those to
                   the W's still on their way go, or the first command reads them (at another
                   rate even: "status 0x44") */
                uint8_t junk[64];
                while (nlp_read(hp, junk, sizeof junk, 300) > 0)
                    ;
                hp->pendn = 0;
                return 1;
            }
            if (rr == 1 && c == SOH && soh)
                return 2;
        }
    }
    return 0;
}

int nl_kermit_host(nl_t *hp, const char *cmd, char *out, size_t max, double wait)
{
    kpkt_t k;
    uint8_t d[96];
    size_t m = 0, o = 0;
    int r;
    if (max)
        out[0] = 0;
    ksettle();
    if ((r = kx(hp, 0, 'I', sinit, sizeof sinit, &k, 5.0)))
        return r;
    for (const char *c = cmd; *c; c++) {
        uint8_t e[2];
        size_t l = enc1((uint8_t)*c, e);
        if (m + l > 88)
            return kfail(hp, NL_ERR, "host command too long");
        memcpy(d + m, e, l);
        m += l;
    }
    if ((r = kput(hp, 0, 'C', d, m)))
        return r;
    if (wait < 0) {                     /* NLSRV may take the line: W every 0.3 s; '!' = it runs */
        if ((r = kwaitw(hp, -wait, 1)) != 2)
            return r ? r : kfail(hp, NL_ETIMEOUT, "neither NIBLINK nor a reply after the host command");
        ksoh = 1;
        wait = 5.0;
    }
    if ((r = kget(hp, &k, wait)) == NL_ETIMEOUT)
        return NL_OK;                   /* no reply: the command keeps the line (NLSRV) */
    if (r)
        return r;
    if (k.type == 'Y') {                /* a short reply in the ACK */
        for (size_t i = 0; i < k.n && o + 1 < max; i++)
            out[o++] = (char)k.d[i];
        if (max)
            out[o] = 0;
        return NL_OK;
    }
    if (k.type != 'S')
        return kfail(hp, NL_EPROTO, "unexpected reply to the host command");
    for (int seq = k.seq;;) {           /* the stack as a text transfer: X D.. Z B */
        if ((r = kput(hp, seq, 'Y', k.type == 'S' ? sinit : NULL, k.type == 'S' ? sizeof sinit : 0)))
            return r;
        if (k.type == 'B') {
            kend = nlp_now();
            break;
        }
        if ((r = kget(hp, &k, 10.0)))
            return r;
        seq = k.seq;
        for (size_t i = 0; k.type == 'D' && i < k.n; i++) {
            uint8_t c = k.d[i];
            if (c == '#' && i + 1 < k.n) {
                c = k.d[++i];
                if (((c & 0x7F) ^ 64) < 32 || ((c & 0x7F) ^ 64) == 127)
                    c ^= 64;
            }
            if (o + 1 < max)
                out[o++] = (char)c;
        }
    }
    if (max)
        out[o] = 0;
    return NL_OK;
}

int nl_kermit_finish(nl_t *hp)
{
    kpkt_t k;
    int r;
    hp->pendn = 0;
    nlp_speed(hp, 9600);
    /* a reply still due (the host command that ran NLSRV): take it, then FINISH */
    if (kget(hp, &k, 3.0) == NL_OK && k.type == 'S') {
        int seq = k.seq;
        for (;;) {
            if ((r = kput(hp, seq, 'Y', k.type == 'S' ? sinit : NULL, k.type == 'S' ? sizeof sinit : 0)))
                return r;
            if (k.type == 'B' || kget(hp, &k, 5.0))
                break;
            seq = k.seq;
        }
    }
    if ((r = kx(hp, 0, 'I', sinit, sizeof sinit, &k, 3.0)))
        return r;
    return kx(hp, 0, 'G', (const uint8_t *)"F", 1, &k, 3.0);
}

/* ---- NIBLINK from the server ---- */
/* PC code object NAME as an HP binary file (HPHP48-R / HPHP49-C + the nibbles, low first): send it */
static int send_code(nl_t *hp, int model, const char *code, const char *var)
{
    uint8_t *o, *b;
    long n;
    int r = nl_code(model, code, -1, -1, &o, &n, hp->msg);
    if (r)
        return r;
    if (!(b = malloc(8 + (size_t)(n + 1) / 2))) {
        free(o);
        return kfail(hp, NL_ENOMEM, "out of memory");
    }
    memcpy(b, model == '9' ? "HPHP49-C" : "HPHP48-R", 8);
    size_t nb = nl_nibs_to_bytes(o, (size_t)n, b + 8);
    free(o);
    r = nl_kermit_send(hp, var, b, 8 + nb);
    free(b);
    return r;
}

/* the text of the stack (host reply): level k is the line starting "k:"; its text follows
   (tag 0) or the line itself (tag 1: where the level above ends) */
static const char *level_at(const char *t, int k, int tag)
{
    char g[16];
    int l = snprintf(g, sizeof g, "%d:", k);
    for (const char *p = t; (p = strstr(p, g)); p++)
        if (p == t || p[-1] == '\n')
            return tag ? p : p + l;
    return NULL;
}
#define level(t, k) level_at(t, k, 0)

int nl_kermit_ports(nl_t *hp, nl_kport_t *p, int *n)
{
    /* every port's free bytes, until PVARS fails behind the last port; "nlP" marks where our
       levels begin (the user's stack stays below): "nlP" free0 .. free(N-1) N, N once more when
       the failing PVARS gave its argument back */
    static char out[4096];
    double v[NL_KPORTS + 3];
    int ok[NL_KPORTS + 3], L = 0, mk = 0;
    int r = nl_kermit_host(hp, "\"nlP\" 0 WHILE 1 REPEAT DUP PVARS SWAP DROP SWAP 1 + END", out, sizeof out, 20.0);
    if (r)
        return r;
    for (int k = 1; k < 10000 && !mk; k++) {
        const char *t = level(out, k);
        if (!t)
            break;
        while (*t == ' ')
            t++;
        if (!strncmp(t, "\"nlP\"", 5))
            mk = k;
    }
    if (!mk)
        return kfail(hp, NL_EPROTO, "no port list in the reply");
    for (int k = mk - 1; k >= 1 && L < NL_KPORTS + 3; k--) {
        const char *t = level(out, k);
        char *e;
        v[L] = strtod(t, &e);
        ok[L++] = e != t;
    }
    int N = L >= 2 && ok[L - 1] && ok[L - 2] && v[L - 1] == v[L - 2] && v[L - 1] == L - 2 ? L - 2 : L - 1;
    *n = 0;
    for (int i = 0; i < N && i < NL_KPORTS; i++) {
        p[i].num = i;
        p[i].freeb = ok[i] ? (long)v[i] : -1;   /* not a number: ROM */
        p[i].niblink = 0;
        (*n)++;
    }
    char cmd[32];                       /* our levels off the stack again */
    snprintf(cmd, sizeof cmd, "%d DROPN", mk);
    return nl_kermit_host(hp, cmd, out, sizeof out, 10.0);
}

/* GX or SX: nlmodel's result stays on the stack (the next host command begins with DROP) */
static int model_keep(nl_t *hp, char *out, size_t max)
{
    int r;
    if ((r = send_code(hp, 'G', "nlmodel", "nlM")))         /* the same nibbles on both models */
        return r;
    if ((r = nl_kermit_host(hp, "'nlM' RCL NEWOB 'nlM' PURGE EVAL", out, max, 10.0)))
        return r;
    const char *t = level(out, 1);
    while (t && *t == ' ')
        t++;
    if (!t || (*t != '0' && *t != '1'))
        return kfail(hp, NL_EPROTO, "no model in the reply");
    hp->wmodel = *t == '1' ? 'G' : 'S', hp->wlite = 0;
    return NL_OK;
}

int nl_kermit_model(nl_t *hp)
{
    char out[512];
    int r = model_keep(hp, out, sizeof out);
    return r ? r : nl_kermit_host(hp, "DROP", out, sizeof out, 10.0);
}

int nl_kermit_install(nl_t *hp, int port, int lite)
{
    char out[2048], cmd[96];
    size_t n;
    int r;
    int m49 = hp->wmodel == '9';            /* (nl_kermit_start found an HP49G: no nlmodel) */
    if (!m49 && (r = model_keep(hp, out, sizeof out)))
        return r;
    const uint8_t *lib = nl_niblink_file(hp->wmodel, lite, &n);
    if ((r = nl_kermit_send(hp, "nlL", lib, n)) || (r = send_code(hp, hp->wmodel, "nlinst", "nlI")) ||
        (r = send_code(hp, hp->wmodel, "nlkerm", "nlK")))
        return r;
    /* install (nlinst), then nlkerm starts it (nl_kermit_start purged its own nlK): all three files go */
    snprintf(cmd, sizeof cmd, "%s'nlL' RCL %d%s 'nlI' RCL NEWOB EVAL 'nlK' RCL NEWOB { nlL nlI nlK } PURGE EVAL",
             m49 ? "" : "DROP ", port, m49 ? "." : "");     /* (49: a real port, not an integer) */
    r = nl_kermit_host(hp, cmd, out, sizeof out, -30.0);
    if (r == 1)
        return NL_OK;                   /* installed, NIBLINK answered */
    if (r)
        return r;
    return kfail(hp, NL_EHP, "the install failed on the HP");
}

int nl_kermit_start(nl_t *hp)
{
    char out[512];
    int r;
    ksyntax = 0;
    hp->wmodel = hp->wlite = 0;                      /* (not an earlier connection's: set below or by nlmodel) */
    if ((r = send_code(hp, 'G', "nlkerm", "nlK"))) {   /* the same nibbles on GX and SX: no model */
        if (r != NL_ERR || !ksyntax)
            return r;
        /* refused as Invalid Syntax: an HP49G, which takes only HPHP49 files: its nlkerm */
        hp->wmodel = '9';
        if ((r = send_code(hp, '9', "nlkerm", "nlK")))
            return r;
    }
    /* a copy runs (NEWOB, in TEMPOB): the variable is purged before, so nothing stays in the
       directory whatever happens next; NLSRV takes the line, no reply comes */
    r = nl_kermit_host(hp, "'nlK' RCL NEWOB 'nlK' PURGE EVAL", out, sizeof out, -5.0);
    if (r == 1)
        return NL_OK;                   /* NIBLINK answered */
    if (r)
        return r;
    return kfail(hp, NL_EHP, "NIBLINK is not installed");     /* nlkerm returned: the server replied */
}

/* ---- the HP49G's XModem server (right-shift + right arrow; XSERV) ----
 * A command byte; G, P and E take a frame: length (2 bytes, high first) + data + checksum (the
 * byte sum); the server ACKs it. Its replies (V, M, L) come framed alike, again after 1 s
 * unless ACKed. E runs the text as a command line, nothing comes back. */
#define XSETTLE 0.4
static int xframe(nl_t *hp, char cmd, const char *data, size_t n)
{
    uint8_t h[3] = { (uint8_t)cmd, (uint8_t)(n >> 8), (uint8_t)n }, sum = 0, c;
    for (size_t i = 0; i < n; i++)
        sum = (uint8_t)(sum + (uint8_t)data[i]);
    if (n > 0xFFFF)
        return kfail(hp, NL_ERR, "XModem server: command too long");
    if (nlp_write(hp, h, 3) || nlp_write(hp, (const uint8_t *)data, n) || nlp_write(hp, &sum, 1))
        return kfail(hp, NL_EIO, "the serial line failed");
    int rr = nlp_read(hp, &c, 1, 3000 + (int)(n / 1000) * 1100);   /* (9600: ~1 s a KB) */
    if (rr < 0)
        return kfail(hp, NL_EIO, "the serial line failed");
    if (rr == 0)
        return kfail(hp, NL_ETIMEOUT, "XModem server: no answer");
    return c == 6 ? NL_OK : kfail(hp, NL_EPROTO, "XModem server: command refused");
}

/* the server waits for a command: V answered within t s ("XModem Version 1.0", framed:
   2 + 18 + 1 bytes), ACKed, then XSETTLE: 1, else 0 */
static int xver(nl_t *hp, double t)
{
    uint8_t b[24], ack = 6;
    int n = 0, rr;
    nlp_flush_in(hp);
    if (nlp_write(hp, (const uint8_t *)"V", 1))
        return NL_EIO;
    double end = nlp_now() + t;
    while (n < 21 && nlp_now() < end)
        if ((rr = nlp_read(hp, b + n, (size_t)(21 - n), 100)) < 0)
            return NL_EIO;
        else
            n += rr;
    if (n < 8 || memcmp(b + 2, "XModem", 6))
        return 0;
    nlp_write(hp, &ack, 1);                 /* else it sends the reply again */
    nlp_nap(XSETTLE);                       /* back in its command wait (its loop reopens the IO */
    nlp_flush_in(hp);                       /* and drops what came meanwhile) */
    return 1;
}

/* after a command: until the server takes the next one (bytes sent while it works are dropped) */
static int xready(nl_t *hp, double secs)
{
    double end = nlp_now() + secs;
    while (nlp_now() < end) {
        if (hp->cancel)
            return kfail(hp, NL_ECANCEL, "canceled");
        int r = xver(hp, 1.0);
        if (r == 1)
            return NL_OK;
        if (r < 0)
            return kfail(hp, NL_EIO, "the serial line failed");
    }
    return kfail(hp, NL_ETIMEOUT, "XModem server: no answer");
}

int nl_xserv_probe(nl_t *hp)
{
    hp->pendn = 0;
    nlp_speed(hp, 9600);
    return xver(hp, 0.5);
}

int nl_xserv_start(nl_t *hp)
{
    uint8_t *o;
    long n;
    int r = nl_code('9', "nlkerm", -1, -1, &o, &n, hp->msg);
    if (r)
        return r;
    /* "hex" H-> EVAL: nlkerm.49 takes the server's place, NLSRV runs (not installed: nothing) */
    static const char pre[] = "\"", post[] = "\" #100001h LIBEVAL EVAL";
    char *t = malloc(sizeof pre + (size_t)n + sizeof post);
    if (!t) {
        free(o);
        return kfail(hp, NL_ENOMEM, "out of memory");
    }
    char *p = t + sprintf(t, "%s", pre);
    for (long i = 0; i < n; i++)
        *p++ = "0123456789ABCDEF"[o[i] & 15];
    p += sprintf(p, "%s", post);
    free(o);
    r = xframe(hp, 'E', t, (size_t)(p - t));
    free(t);
    if (r)
        return r;
    if ((r = kwaitw(hp, 6.0, 0)) == 1)
        return NL_OK;                       /* NIBLINK answered */
    return r ? r : kfail(hp, NL_EHP, "NIBLINK is not installed");
}

/* NAME as a binary file (HPHP49- + the object) by G: after our 'D' the server sends XModem blocks
   of 128 bytes with Kermit's CRC-16; *out (malloc) holds whole blocks (padding included) */
static int xget(nl_t *hp, const char *name, uint8_t **out, size_t *n)
{
    uint8_t b[133], c = 'D', ack = 6;
    int r, blk = 1;
    *out = NULL;
    *n = 0;
    if ((r = xready(hp, 60.0)) || (r = xframe(hp, 'G', name, strlen(name))))
        return r;
    for (int first = 1;; first = 0) {
        size_t k = 0;
        double end = nlp_now() + 12.0, tick = 0;
        while (k < 1 && nlp_now() < end) {
            /* the start byte 1 s after its ACK (one sent at once stays in its buffer and makes it
               cancel after the first block), again every 5 s until the first block comes */
            if (first && nlp_now() >= tick) {
                if (tick == 0) {
                    nlp_nap(1.0);
                    nlp_flush_in(hp);
                }
                if (nlp_write(hp, &c, 1))
                    return kfail(hp, NL_EIO, "the serial line failed");
                tick = nlp_now() + 5.0;
            }
            int rr = nlp_read(hp, b, 1, 200);
            if (rr < 0)
                return kfail(hp, NL_EIO, "the serial line failed");
            k += (size_t)rr;
        }
        if (k == 0)
            break;
        if (b[0] == 4) {                        /* EOT */
            nlp_write(hp, &ack, 1);
            return NL_OK;
        }
        while (k < sizeof b && nlp_now() < end) {
            int rr = nlp_read(hp, b + k, sizeof b - k, 200);
            if (rr < 0)
                return kfail(hp, NL_EIO, "the serial line failed");
            k += (size_t)rr;
        }
        if (k < sizeof b || b[0] != 1 || b[1] != (uint8_t)blk || b[2] != (uint8_t)~blk)
            break;
        unsigned crc = 0;                       /* the reflected CCITT CRC (Kermit's), high byte first */
        for (int i = 3; i < 131; i++) {
            crc ^= b[i];
            for (int j = 0; j < 8; j++)
                crc = crc & 1 ? (crc >> 1) ^ 0x8408 : crc >> 1;
        }
        if (crc != ((unsigned)b[131] << 8 | b[132]))
            break;
        uint8_t *t = realloc(*out, *n + 128);
        if (!t)
            return kfail(hp, NL_ENOMEM, "out of memory");
        *out = t;
        memcpy(*out + *n, b + 3, 128);
        *n += 128;
        nlp_write(hp, &ack, 1);
        blk = (blk + 1) & 255;
    }
    free(*out);
    *out = NULL;
    return kfail(hp, NL_EPROTO, "XModem server: the file did not come");
}

/* an E command after another one: the server first finishes the last */
static int xexec(nl_t *hp, const char *cmd)
{
    int r = xready(hp, 60.0);
    return r ? r : xframe(hp, 'E', cmd, strlen(cmd));
}

int nl_xserv_ports(nl_t *hp, nl_kport_t *p, int *n)
{
    uint8_t *f;
    size_t fn;
    int r;
    *n = 0;
    /* the free bytes of ports 0-2 as a string in nlP (the server's E returns no stack) */
    if ((r = xexec(hp, "{ } 0 2 FOR p p PVARS SWAP DROP + NEXT \x8DSTR 'nlP' STO")) ||
        (r = xget(hp, "nlP", &f, &fn)))
        return r;
    r = xexec(hp, "'nlP' PURGE");
    /* HPHP49-x, then the string: prolog 02A2C, length (5 nibbles), the characters */
    char s[256];
    size_t m = 0;
    if (fn > 8 + 5 && !memcmp(f, "HPHP49", 6) && f[8] == 0x2C && f[9] == 0x2A && (f[10] & 15) == 0) {
        long len = ((f[10] >> 4) | (long)f[11] << 4 | (long)(f[12] & 15) << 12) - 5;  /* nibbles */
        /* the characters start at nibble 10 of the object: byte 13, high nibble of byte 12 first */
        for (long i = 0; i + 1 < len && m + 1 < sizeof s; i += 2) {
            long q = 10 + i;
            size_t bi = 8 + (size_t)(q / 2);
            if (bi + 1 >= fn)
                break;
            uint8_t lo = q & 1 ? f[bi] >> 4 : f[bi] & 15, hi = q & 1 ? f[bi + 1] & 15 : f[bi] >> 4;
            s[m++] = (char)(lo | hi << 4);
        }
    }
    s[m] = 0;
    free(f);
    if (r)
        return r;
    const char *t = s;
    while (*n < 3 && *n < NL_KPORTS) {
        while (*t && (*t < '0' || *t > '9'))
            t++;
        if (!*t)
            break;
        char *e;
        p[*n].num = *n;
        p[*n].freeb = (long)strtod(t, &e);
        p[*n].niblink = 0;
        (*n)++;
        t = e;
        while (*t && *t != ' ' && *t != ',' && *t != '}')
            t++;                                /* (a "." or ".E" tail) */
    }
    return *n ? NL_OK : kfail(hp, NL_EPROTO, "XModem server: no port list");
}

/* nibbles of an object as hex text into t (no NUL): the count */
static size_t xhex(char *t, const uint8_t *o, long n)
{
    for (long i = 0; i < n; i++)
        t[i] = "0123456789ABCDEF"[o[i] & 15];
    return (size_t)n;
}

int nl_xserv_install(nl_t *hp, int port)
{
    size_t fn;
    const uint8_t *lib = nl_niblink_file('9', 0, &fn);
    uint8_t *inst = NULL, *kerm = NULL, *ln = NULL;
    long in, kn, lnn;
    char *t = NULL;
    int r;
    if (!lib || fn < 18)
        return kfail(hp, NL_ERR, "no NIBLINK library for the HP49G");
    if ((r = nl_code('9', "nlinst", -1, -1, &inst, &in, hp->msg)) ||
        (r = nl_code('9', "nlkerm", -1, -1, &kerm, &kn, hp->msg)))
        goto done;
    /* the library's nibbles (low first) after HPHP49-x: prolog + its length field, no padding */
    lnn = (long)(fn - 8) * 2;
    if (!(ln = malloc((size_t)lnn)) || !(t = malloc((size_t)(lnn + in + kn) + 128)))
        { r = kfail(hp, NL_ENOMEM, "out of memory"); goto done; }
    for (long i = 0; i < lnn; i++)
        ln[i] = (uint8_t)(i & 1 ? lib[8 + i / 2] >> 4 : lib[8 + i / 2] & 15);
    long size = 5;
    for (int i = 0; i < 5; i++)
        size += (long)ln[5 + i] << (4 * i);
    if (size > lnn)
        { r = kfail(hp, NL_ERR, "the NIBLINK library file is cut"); goto done; }
    /* "lib" H-> port. "nlinst" H-> EVAL "nlkerm" H-> EVAL (a real port: nlinst takes %port) */
    size_t k = (size_t)sprintf(t, "\"");
    k += xhex(t + k, ln, size);
    k += (size_t)sprintf(t + k, "\" #100001h LIBEVAL %d. \"", port);
    k += xhex(t + k, inst, in);
    k += (size_t)sprintf(t + k, "\" #100001h LIBEVAL EVAL \"");
    k += xhex(t + k, kerm, kn);
    k += (size_t)sprintf(t + k, "\" #100001h LIBEVAL EVAL");
    if ((r = xexec(hp, t)))
        goto done;
    if ((r = kwaitw(hp, 30.0, 0)) == 1)
        r = NL_OK;
    else if (!r)
        r = kfail(hp, NL_EHP, "the install failed on the HP");
done:
    free(inst);
    free(kerm);
    free(ln);
    free(t);
    return r;
}

int nl_xserv_quit(nl_t *hp)
{
    xready(hp, 5.0);
    return nlp_write(hp, (const uint8_t *)"Q", 1) ? kfail(hp, NL_EIO, "the serial line failed") : NL_OK;
}
