/* nl_hp.c: serial port, frames, replies and the commands.
 * Timeouts and settle delays tuned on the real HP. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "niblink.h"
#include "nl_int.h"
#include "nl_port.h"
#include "nl_obj.h"          /* generated: nl_hex_<name>[] from srv/obj/<name>.hex */

static const struct { const char *name, *hex[NL_NMODELS]; } objs[] = { NL_OBJS };   /* per model (nl_model.c col); NULL: none */

static const struct { int baud, code; } bau[] = {
    {1200, 0}, {1920, 1}, {2400, 2}, {3840, 3}, {4800, 4}, {7680, 5}, {9600, 6}, {15360, 7}
};

static int fail(nl_t *hp, int code, const char *fmt, ...)
{
    va_list ap;
    if (code == NL_EPROTO)
        hp->dirty = 1;      /* a garbled reply: the HP may still be sending; the next command waits for the quiet */
    va_start(ap, fmt);
    vsnprintf(hp->msg, NL_MSGLEN, fmt, ap);
    va_end(ap);
    return code;
}

static int sysfail(nl_t *hp, const char *what)   /* the line failed (nl_port.h: read -1) */
{
    return fail(hp, NL_EIO, "%s: the serial line failed", what);
}

#define now nlp_now
#define nap nlp_nap

/* ---- port (nl_port.h) ---- */
int nl_speed(nl_t *hp, int baud)
{
    nlp_speed(hp, baud);
    hp->rate = baud;
    return NL_OK;
}

int nl_open(nl_t *hp, const char *port, int baud)
{
    nl_progress_t pf = hp->progress;
    void *pu = hp->pud;
    int cx = hp->cancel;
    memset(hp, 0, sizeof *hp);
    hp->progress = pf;
    hp->pud = pu;
    hp->cancel = cx;
    hp->fd = -1;
    int r = nlp_open(hp, port);
    if (!r)
        nl_speed(hp, baud);
    return r;
}

static int recv_c(nl_t *hp, uint8_t *buf, size_t n, double timeout, int cancel);
static int data(nl_t *hp, long n, uint8_t *out);
void nl_close(nl_t *hp)
{
    uint8_t st, d[5];                   /* a late reply (Go, a canceled E) still due: read it, up to 5 s,
                                           or the next program on the line takes it for its own status */
    for (int k = 0; hp->late && hp->fd >= 0 && k < 20; k++)
        if (!recv_c(hp, &st, 1, 0.25, 0) && (st == 'K' || st == 'C' || st == 'U' || st == 'E' || st == '?')) {
            if (st == 'E')
                data(hp, 5, d);         /* (the error number) */
            hp->late = 0;
        }
    nlp_close(hp);
}

int nl_raw_read(nl_t *hp, uint8_t *b, size_t n, int ms)
{
    return nlp_read(hp, b, n, ms);
}

static int send_all(nl_t *hp, const uint8_t *b, size_t n)
{
    hp->st_out += (long)n;
    return nlp_write(hp, b, n);
}

static void report(nl_t *hp, long done, long total)
{
    if (hp->progress)
        hp->progress(hp->pud, done, total);
}

/* send in chunks (a cancel check and a progress report between them) */
static int send_prog(nl_t *hp, const uint8_t *b, size_t n)
{
    size_t k = 0;
    report(hp, 0, (long)(2 * n));
    while (k < n) {
        if (hp->cancel && !hp->nocancel)
            return fail(hp, NL_ECANCEL, "canceled");
        size_t c = n - k < 256 ? n - k : 256;
        int r = send_all(hp, b + k, c);
        if (r)
            return r;
        k += c;
        report(hp, (long)(2 * k), (long)(2 * n));
    }
    return NL_OK;
}

/* wait up to t s for bytes into pend: 1 = data there, 0 = timeout, -1 = error */
static int fill(nl_t *hp, double t)
{
    if (hp->pendn)
        return 1;
    int k = nlp_read(hp, hp->pend, NL_PENDMAX, (int)(t * 1000 + 0.999));
    if (k <= 0)
        return k;
    hp->pendn = (size_t)k;
    hp->st_in += k;
    return 1;
}

static void take(nl_t *hp, size_t k)        /* drop k bytes from pend */
{
    memmove(hp->pend, hp->pend + k, hp->pendn - k);
    hp->pendn -= k;
}

/* cancel: 1 = hp->cancel stops the wait (checked every 0.25 s) with NL_ECANCEL and marks the line
 * dirty (the HP may still be sending: the next command waits for the quiet first), not while
 * hp->nocancel (between p and E); 2 = also then */
static int recv_c(nl_t *hp, uint8_t *buf, size_t n, double timeout, int cancel)
{
    double end = now() + timeout;
    size_t got = 0;
    for (;;) {
        if (cancel && hp->cancel && (cancel == 2 || !hp->nocancel)) {
            hp->dirty = 1;
            return fail(hp, NL_ECANCEL, "canceled");
        }
        size_t k = hp->pendn < n - got ? hp->pendn : n - got;
        memcpy(buf + got, hp->pend, k);
        take(hp, k);
        got += k;
        if (got >= n)
            return NL_OK;
        double t = end - now();
        int r = t <= 0 ? 0 : fill(hp, cancel && t > 0.25 ? 0.25 : t);
        if (r < 0)
            return sysfail(hp, "read");
        if (r == 0 && now() >= end)
            return fail(hp, NL_ETIMEOUT, "timeout: got %zu of %zu bytes", got, n);
    }
}

static int recv_n(nl_t *hp, uint8_t *buf, size_t n, double timeout)
{
    return recv_c(hp, buf, n, timeout, 1);
}

static void drain(nl_t *hp)
{
    hp->pendn = 0;
    nlp_flush_in(hp);
}

static void quiet(nl_t *hp, double t)       /* drop bytes until the line is quiet for t s */
{
    uint8_t c;
    for (;;) {
        drain(hp);
        if (recv_c(hp, &c, 1, t, 0))
            return;
    }
}

static int settled(nl_t *hp, const char **how, const char *s)
{
    nap(0.05);      /* a stray byte right after waking (seen once on the GX) */
    drain(hp);
    if (how)
        *how = s;
    return NL_OK;
}

static int catch_up(nl_t *hp);

/* the '!' of a W within t s; other bytes are skipped: a beacon '?' can come just before it (the W
   landed in that beacon's window), and one byte read then took the '?' and lost the '!' */
static int bang(nl_t *hp, double t)
{
    uint8_t c, m[3];
    double end = now() + t;
    for (;;) {
        double w = end - now();
        int r = recv_n(hp, &c, 1, w > 0 ? w : 0);
        if (r)
            return r;
        if (c != '!')
            continue;
        hp->wmodel = hp->wlite = 0;     /* then the model and the CRC (an older NIBLINK: none) */
        if (!recv_c(hp, m, 3, 0.1, 0)) {
            hp->wlite = m[0] == 'g';    /* the GX light NIBLINK: a GX without F3 */
            hp->wmodel = hp->wlite ? 'G' : m[0];
            hp->wcrc = (unsigned)m[1] | (unsigned)m[2] << 8;
        }
        return NL_OK;
    }
}

/* W now and then while waiting for a beacon: an HP woken by an earlier W whose '!' got lost is
   awake and sends no beacon any more (DEEP: the UART is off, the W is lost) */
#define W_EVERY 2.0

/* DEEP at 9600 until end: '?' -> W -> '!', '!' -> woken (a W of ours did it), W every W_EVERY s */
static int beacon(nl_t *hp, double end, const char **how)
{
    uint8_t c;
    double next_w = now();              /* a W at once, then every W_EVERY s */
    while (now() < end) {
        if (hp->cancel)
            return fail(hp, NL_ECANCEL, "canceled");
        int r;
        if (now() >= next_w) {
            if ((r = send_all(hp, (const uint8_t *)"W", 1)))
                return r;
            next_w = now() + W_EVERY;
        }
        double w = end - now();
        int rr = recv_n(hp, &c, 1, w < 0.25 ? w : 0.25);        /* short waits: cancel check */
        if (rr == NL_ETIMEOUT)
            continue;
        if (rr)
            return rr;
        if (c == '!')
            return settled(hp, how, "woken");
        if (c != '?')
            continue;
        if ((r = send_all(hp, (const uint8_t *)"W", 1)))
            return r;
        next_w = now() + W_EVERY;
        r = bang(hp, 0.5);
        if (r == NL_OK)
            return settled(hp, how, "woken");
        if (r == NL_ETIMEOUT)
            hp->misses++;       /* window missed: next beacon */
        else
            return r;
    }
    return NL_ETIMEOUT;
}

int nl_wake(nl_t *hp, int wait, const char **how)
{
    int rates[3] = { hp->rate, 9600, 15360 };
    int cr = catch_up(hp);
    if (cr)
        return cr;
    for (int i = 0; i < 3; i++) {       /* the HP may be at another rate */
        if (i == 1 && rates[1] == rates[0])
            continue;
        if (i == 2 && (rates[2] == rates[0] || rates[2] == rates[1]))
            continue;
        nl_speed(hp, rates[i]);
        drain(hp);
        int r = send_all(hp, (const uint8_t *)"W", 1);
        if (r)
            return r;
        r = bang(hp, 0.3);
        if (r == NL_OK)
            return settled(hp, how, "awake");
        if (r == NL_EIO || r == NL_ECANCEL)
            return r;
        nap(1.5);       /* at a wrong rate the W arrives garbled and may start a command */
        drain(hp);      /*   on the HP: let it time out (0.5 s) and drain (0.5 s quiet) */
    }
    nl_speed(hp, 9600);                                 /* DEEP: the beacon is at 9600 */
    int r = beacon(hp, now() + wait, how);
    if (r != NL_ETIMEOUT)
        return r;
    return fail(hp, NL_ETIMEOUT, "no beacon within %d s (is NLSRV running on the HP?)", wait);
}

int nl_beacon(nl_t *hp, double t)
{
    uint8_t c;
    int seen = 0;
    double end = now() + t;
    for (;;) {
        double w = end - now();
        int r = recv_c(hp, &c, 1, w > 0 ? w : 0, 0);
        if (r == NL_ETIMEOUT)
            return seen;
        if (r)
            return r;
        seen |= c == '?';
    }
}

int nl_ping(nl_t *hp, double t, const char **how)
{
    int r = catch_up(hp);
    if (r)
        return r;
    drain(hp);
    if ((r = send_all(hp, (const uint8_t *)"W", 1)))
        return r;
    r = bang(hp, t);
    return r ? r : settled(hp, how, "awake");
}

int nl_connect_any(nl_t *hp, double wait, int *kermit, const char **how)
{
    int r;
    *kermit = 0;
    double end = now() + wait;
    while (now() < end) {               /* by turns: the Kermit server, the XModem server, a beacon */
        if (hp->cancel)
            return fail(hp, NL_ECANCEL, "canceled");
        int k = nl_kermit_probe(hp);
        if (k == 1) {
            *kermit = 1;
            if (how)
                *how = "Kermit server";
            return NL_OK;
        }
        if (k < 0)
            return k;
        if ((k = nl_xserv_probe(hp)) == 1) {    /* the HP49G's XModem server */
            *kermit = 2;
            if (how)
                *how = "XModem server";
            return NL_OK;
        }
        if (k < 0)
            return k;
        nl_speed(hp, 9600);             /* DEEP: the beacon (every 8 s) at 9600 */
        if ((r = beacon(hp, now() + 2.0, how)) != NL_ETIMEOUT)
            return r;
    }
    return fail(hp, NL_ETIMEOUT, "neither NIBLINK nor the Kermit or XModem server answered within %.0f s", wait);
}

/* ---- frames and replies ---- */
static int data(nl_t *hp, long n, uint8_t *out);

/* before a command: the reply of a canceled E (the HP may run the program for long; ON on the HP
 * stops it with an error), or the quiet after another canceled command */
static int catch_up(nl_t *hp)
{
    uint8_t st, d[5];
    while (hp->late) {                  /* before a p: nothing of ours is on the stack yet */
        int r = recv_c(hp, &st, 1, 3600.0, 2);
        if (r == NL_ECANCEL)
            return fail(hp, r, "the HP still runs the last program: ON on the HP stops it");
        if (r == NL_ETIMEOUT)
            continue;
        if (r)
            return r;
        if (st == 'K' || st == 'C' || st == 'U' || st == '?')  /* a reply, or NLSRV idle (beacon) */
            hp->late = 0;
        else if (st == 'E' && !(r = data(hp, 5, d)))
            hp->late = 0, hp->hperr = (int)nl_nibs_num(d), hp->lateerr = 1;
        hp->dirty = 1;
    }
    if (hp->dirty) {
        quiet(hp, 0.5);
        hp->dirty = 0;
    }
    return NL_OK;
}

int nl_busy(nl_t *hp)
{
    return hp->late;
}

/* NL_TLOG (measuring): each frame sent and each mark, ms since the first line and since the last */
void nl_tlog(const char *fmt, ...)
{
    static int on = -1;
    static double t0, tl;
    if (on < 0)
        on = getenv("NL_TLOG") != NULL;
    if (!on)
        return;
    double t = now();
    if (!t0)
        t0 = tl = t;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "tlog %9.1f %+8.1f ", (t - t0) * 1e3, (t - tl) * 1e3);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    tl = t;
}

/* a whole frame out, a copy kept for one resend (status) */
static int send_frame(nl_t *hp, const uint8_t *b, size_t n)
{
    nl_tlog("> %c %zu", b[0], n);
    hp->rsn = n <= sizeof hp->rsb ? n : 0;
    if (hp->rsn)
        memcpy(hp->rsb, b, n);
    hp->rsarm = 1;
    return send_all(hp, b, n);
}

static int frame(nl_t *hp, char cmd, const uint8_t *nibs, size_t n)
{
    uint8_t buf[1 + 16 + 2];
    int r = hp->batch ? NL_OK : nl_flush(hp);  /* the held drops before any frame of its own */
    if (r)
        return r;
    hp->st_req++;
    r = catch_up(hp);
    if (r)
        return r;
    drain(hp);
    unsigned c = nl_crc(nibs, n, 0);
    buf[0] = (uint8_t)cmd;
    size_t k = nl_nibs_to_bytes(nibs, n, buf + 1);
    buf[1 + k] = (uint8_t)(c & 255);
    buf[2 + k] = (uint8_t)(c >> 8);
    return send_frame(hp, buf, 3 + k);
}

/* n nibbles + CRC */
static int data(nl_t *hp, long n, uint8_t *out)
{
    size_t nb = ((size_t)n + 1) / 2;
    uint8_t *b = malloc(nb ? nb : 1), crcb[2];
    if (!b)
        return fail(hp, NL_ENOMEM, "out of memory");
    int r = recv_n(hp, b, nb, 2.0 + (double)n / 1000);
    if (r) {
        free(b);
        return r;
    }
    nl_bytes_to_nibs(b, nb, (size_t)n, out);
    free(b);
    r = recv_n(hp, crcb, 2, 2.0);
    if (r)
        return r;
    if ((unsigned)(crcb[0] | crcb[1] << 8) != nl_crc(out, (size_t)n, 0))
        return fail(hp, NL_EPROTO, "CRC of the reply wrong");
    return NL_OK;
}

/* K, or NL_EHP for E + error number + CRC. A "!" only answers W: a late one is skipped; a "?" is
   NLSRV's beacon (every 8 s while awake, at any time before a reply): skipped too. A timeout leaves
   the reply due (late): the HP may still work on it (a GC takes long), and a frame sent now would
   cross it; the next frame waits for it first (catch_up). */
static int status(nl_t *hp, double timeout)
{
    uint8_t st, d[5];
    int arm = hp->rsarm, r;
    hp->rsarm = 0;
again:
    r = recv_n(hp, &st, 1, timeout);
    while (!r && (st == '!' || st == '?'))
        r = recv_n(hp, &st, 1, timeout);
    {   /* tests: NL_GARBLE names a file; once it exists, the N-th status byte from then on is garbled
           (N: the number in the file, default 1), and the file goes */
        static const char *gf;
        static int gi, left;
        FILE *f;
        if (!gi++)
            gf = getenv("NL_GARBLE");
        if (!r && gf && !left && (f = fopen(gf, "r"))) {
            if (fscanf(f, "%d", &left) != 1 || left < 1)
                left = 1;
            fclose(f);
            remove(gf);
        }
        if (!r && left && !--left)
            st ^= 0x20;
    }
    if (r == NL_ETIMEOUT)
        hp->late = 1;
    if (r)
        return r;
    if (st == 'C' && arm && hp->rsn) {  /* the frame was rejected before the HP acted on it (a CRC
                                           or byte timeout, a slow line): once more, when quiet */
        arm = 0;
        quiet(hp, 0.1);
        hp->st_rs++;
        if ((r = send_all(hp, hp->rsb, hp->rsn)))
            return r;
        goto again;
    }
    if (st == 'E') {
        r = data(hp, 5, d);
        if (r)
            return r;
        hp->hperr = (int)nl_nibs_num(d);
        return fail(hp, NL_EHP, "HP error #%X", hp->hperr);
    }
    if (st != 'K')
        return fail(hp, NL_EPROTO, "status 0x%02X", st);
    return NL_OK;
}

/* R and r: addr(3 bytes) n(3 bytes) port(1 byte; k >= 2: the HP uncovers port k around the read) */
static int cmd2(nl_t *hp, char cmd, long a, long n, int port)
{
    uint8_t nb[14];
    nl_num_nibs((unsigned long)a, nb);
    nl_num_nibs((unsigned long)n, nb + 6);
    nb[12] = (uint8_t)(port & 15);
    nb[13] = (uint8_t)(port >> 4 & 15);
    return frame(hp, cmd, nb, 14);
}

int nl_read(nl_t *hp, long addr, long n, uint8_t *out)
{
    return nl_read_port(hp, addr, n, 0, out);
}

/* Addresses a read changes: the I/O page (the UART's RBR #00114 takes a byte of the link) and the
   GX's bank switcher (a read at #7F000-#7FFFF selects a port 2 bank; the SX has RAM there). Read
   as 0, never sent to the HP. A model guards the first nguard of them (nl_model.c). */
static const long guard[2][2] = { { 0x00100, 0x00140 }, { 0x7F000, 0x80000 } };

int nl__guarded(int ng, long addr, long n)
{
    for (int i = 0; i < ng; i++)
        if (addr < guard[i][1] && addr + n > guard[i][0])
            return 1;
    return 0;
}

int nl__read_guarded(int ng, int (*rd)(void *, long, long, uint8_t *), void *ctx, long addr, long n, uint8_t *out)
{
    while (n > 0) {
        long k = n;
        int g = 0;
        for (int i = 0; i < ng; i++) {
            if (addr >= guard[i][0] && addr < guard[i][1]) {
                k = guard[i][1] - addr < k ? guard[i][1] - addr : k;
                g = 1;
            } else if (addr < guard[i][0] && guard[i][0] - addr < k)
                k = guard[i][0] - addr;
        }
        if (g)
            memset(out, 0, (size_t)k);
        else {
            int r = rd(ctx, addr, k, out);
            if (r)
                return r;
        }
        addr += k, out += k, n -= k;
    }
    return NL_OK;
}

static int read_raw(nl_t *hp, long addr, long n, int port, uint8_t *out);
static int read_raw0(void *hp, long addr, long n, uint8_t *out)
{
    return read_raw(hp, addr, n, 0, out);
}

int nl_read_port(nl_t *hp, long addr, long n, int port, uint8_t *out)
{
    if (!port && nl__guarded(NL_MODEL(hp)->nguard, addr, n))
        return nl__read_guarded(NL_MODEL(hp)->nguard, read_raw0, hp, addr, n, out);
    return read_raw(hp, addr, n, port, out);
}

static int read_raw(nl_t *hp, long addr, long n, int port, uint8_t *out)
{
    int r = cmd2(hp, 'R', addr, n, port);
    if (r)
        return r;
    r = status(hp, 2.0);
    if (r)
        return r;
    return n ? data(hp, n, out) : NL_OK;
}

/* r (n > 64), or R when the HP has no room for r's table or n is small */
int nl_read_any(nl_t *hp, long addr, long n, int port, uint8_t *out)
{
    int r = NL_EHP;
    if (n > 64 && NL_HAS(hp, NL_CAP_ZREAD))
        r = nl_read_zport(hp, addr, n, port, out, NULL);
    if (n <= 64 || r == NL_EHP)
        r = n ? nl_read_port(hp, addr, n, port, out) : NL_OK;
    return r;
}

int nl_read_z(nl_t *hp, long addr, long n, uint8_t *out, long *nbytes)
{
    return nl_read_zport(hp, addr, n, 0, out, nbytes);
}

int nl_read_zport(nl_t *hp, long addr, long n, int port, uint8_t *out, long *nbytes)
{
    nl_f3dec_t dec;
    uint8_t b, crcb[2];
    long nb = 0;
    if (!NL_HAS(hp, NL_CAP_ZREAD) || (!port && nl__guarded(NL_MODEL(hp)->nguard, addr, n))) {   /* no r (SX); R in pieces around the guarded ranges */
        if (nbytes)
            *nbytes = 0;
        return nl_read_port(hp, addr, n, port, out);
    }
    int r = cmd2(hp, 'r', addr, n, port);
    if (r)
        return r;
    if ((r = status(hp, 2.0)))
        return r;
    nl_f3dec_init(&dec, n, out);
    const char *why = NULL;
    long rep = 0;
    report(hp, 0, n);
    while (!dec.done) {
        if (hp->cancel) {       /* the HP sends its stream to the end: wait for the quiet */
            quiet(hp, 0.5);
            return fail(hp, NL_ECANCEL, "canceled");
        }
        if (dec.len >= rep + 2048) {
            rep = dec.len;
            report(hp, rep, n);
        }
        int rr = recv_n(hp, &b, 1, 2.0);
        if (rr == NL_ECANCEL) {
            quiet(hp, 0.5);
            hp->dirty = 0;
            return rr;
        }
        if (rr) {
            why = hp->msg;
            break;
        }
        nb++;
        if (nl_f3dec_feed(&dec, b & 15) || nl_f3dec_feed(&dec, b >> 4)) {
            why = dec.err;
            break;
        }
    }
    if (why) {
        char m[NL_MSGLEN];
        snprintf(m, sizeof m, "%s", why);
        quiet(hp, 0.5);
        return fail(hp, NL_ERR, "r stream bad after %ld bytes: %s", nb, m);
    }
    report(hp, n, n);
    if ((r = recv_n(hp, crcb, 2, 2.0)))
        return r;
    if ((unsigned)(crcb[0] | crcb[1] << 8) != nl_crc(out, (size_t)n, 0))
        return fail(hp, NL_EPROTO, "r: CRC of the source wrong");
    if (nbytes)
        *nbytes = nb;
    return NL_OK;
}

/* ---- PC code objects ---- */
int nl_code4(int model, const char *name, const long v[4], uint8_t **out, long *len, char *msg)
{
    const char *h = NULL;
    int known = 0;
    for (size_t i = 0; i < sizeof objs / sizeof *objs; i++)
        if (!strcmp(objs[i].name, name))
            h = objs[i].hex[nl_model(model)->col], known = 1;
    if (!h) {
        if (msg) {
            if (known)
                snprintf(msg, NL_MSGLEN, "%s: not on the %s", name, nl_model(model)->name);
            else
                snprintf(msg, NL_MSGLEN, "no code object %s", name);
        }
        return NL_ERR;
    }
    long l = (long)strlen(h);
    uint8_t *o = malloc((size_t)l + 1);
    if (!o)
        return NL_ENOMEM;
    for (long i = 0; i < l; i++)
        o[i] = (uint8_t)(h[i] <= '9' ? h[i] - '0' : h[i] - 'A' + 10);
    static const uint8_t mk[4][5] = { { 14, 13, 12, 11, 10 }, { 13, 12, 11, 10, 9 },
                                      { 13, 12, 11, 10, 8 }, { 13, 12, 11, 10, 7 } };
    static const char *mn[4] = { "EDCBA", "DCBA9", "DCBA8", "DCBA7" };
    for (int k = 0; k < 4; k++) {
        if (v[k] < 0)
            continue;
        long at = -1, c = 0;
        for (long i = 0; i + 5 <= l; i++)
            if (!memcmp(o + i, mk[k], 5))
                at = i, c++;
        if (c != 1) {
            free(o);
            if (msg)
                snprintf(msg, NL_MSGLEN, "%s: marker %s found %ld times", name, mn[k], c);
            return NL_ERR;
        }
        for (int i = 0; i < 5; i++)
            o[at + i] = (uint8_t)((v[k] >> (4 * i)) & 15);
    }
    *out = o;
    *len = l;
    return NL_OK;
}

int nl_code(int model, const char *name, long a, long n, uint8_t **out, long *len, char *msg)
{
    long v[4] = { a, n, -1, -1 };
    return nl_code4(model, name, v, out, len, msg);
}

static int code(nl_t *hp, const char *name, long a, long n, uint8_t **out, long *len)
{
    int r = nl_code(hp->wmodel, name, a, n, out, len, hp->msg);
    return r == NL_ENOMEM ? fail(hp, r, "out of memory") : r;
}

/* ---- p, E and what is built on them ---- */
int nl_eval(nl_t *hp, double timeout, const uint8_t *send, size_t sendlen, double delay)
{
    int r = frame(hp, 'E', NULL, 0);
    hp->nocancel = 0;           /* E is out (or failed): Cancel acts again */
    if (r)
        return r;
    if (sendlen) {
        nap(delay);
        if ((r = send_all(hp, send, sendlen)))
            return r;
    }
    r = status(hp, timeout);
    if (r == NL_ECANCEL)
        hp->late = 1;           /* its reply comes when the program ends */
    return r;
}

static int put_z(nl_t *hp, const uint8_t *obj, long n, const uint8_t *tok, long ntok, int raw, long *sent, int port);

int nl_put_z(nl_t *hp, const uint8_t *obj, long n, const uint8_t *tok, long ntok, int raw, long *sent)
{
    int r = put_z(hp, obj, n, tok, ntok, raw, sent, 0);
    if (r)
        hp->nocancel = 0;       /* nothing pushed: a held Cancel acts again */
    return r;
}

void nl_hold(nl_t *hp)
{
    hp->nocancel = 1;
}

/* NLSRV keeps the HP screen frozen: a helper runs as it is and is never seen. hp->loud (one
 * shot) marks a user action that changes the stack: it runs as :: obj NlDraw ; (ROMPTR 6BB 2:
 * title + stack), and after an RPL error NlDraw runs alone, so the HP shows what is left. */
static void romptr(uint8_t *w, unsigned lib, unsigned cmd)
{
    nl_num_nibs(0x02E92, w);
    for (int i = 0; i < 3; i++) {
        w[5 + i] = (uint8_t)(lib >> (4 * i) & 15);
        w[8 + i] = (uint8_t)(cmd >> (4 * i) & 15);
    }
}

/* the held drops as words: DROP, 2DROP, or a bint and NDROP (at most 15 nibbles) */
static long drop_words(int k, uint8_t *o)
{
    if (k <= 2) {
        nl_num_nibs(k == 1 ? 0x03244 : 0x03258, o);
        return 5;
    }
    nl_num_nibs(0x02911, o);
    nl_num_nibs((unsigned long)k, o + 5);
    nl_num_nibs(0x0326E, o + 10);
    return 15;
}

int nl_drop_later(nl_t *hp, int k)
{
    hp->drops += k;
    return hp->drops > 64 ? nl_flush(hp) : NL_OK;
}

int nl_flush(nl_t *hp)
{
    uint8_t p[11];                      /* :: ; -> nl_exec sends :: DROP ; */
    if (!hp->drops || hp->batch)
        return NL_OK;
    int loud = hp->loud;                /* (for the exec after it) */
    nl_num_nibs(0x02D9D, p);
    nl_num_nibs(0x0312B, p + 5);
    hp->loud = 0;
    int r = nl_exec(hp, p, 10, 10.0);
    hp->loud = loud;
    return r;
}

static int sizeout(nl_t *hp, long level, long *size, long *addr);
static int fetch(nl_t *hp, long sz, long addr, uint8_t **obj, long *n);

/* the one sender: :: drops body [k {}N] [nlsize] [NlDraw] ; as one p + E (k < 0: no result; k >= 1:
 * nlsize on the k results, k > 1 made one list first), then that object fetched (*len -1: the
 * program did not finish). The body runs inline: when anything follows it, it must not leave its
 * :: early (case words, ?SEMI, RDROP ...) */
static int batchc(nl_t *hp, const uint8_t *body, long n, int k, double timeout, uint8_t **out, long *len,
                  long cap, long *whole);

static int batch(nl_t *hp, const uint8_t *body, long n, int k, double timeout, uint8_t **out, long *len)
{
    return batchc(hp, body, n, k, timeout, out, len, -1, NULL);
}

/* batch; cap >= 0: only the first cap nibbles of the result fetched, *whole its size */
static int batchc(nl_t *hp, const uint8_t *body, long n, int k, double timeout, uint8_t **out, long *len,
                  long cap, long *whole)
{
    int loud = hp->loud, nd = hp->drops, r;
    uint8_t *s = NULL, *w;
    long l = 0, m = 5, sz, addr;
    if (out)
        *out = NULL, *len = -1;
    if (k > 0 && (r = code(hp, "nlsize", 1, -1, &s, &l)))
        return r;
    if (!(w = malloc((size_t)(n + l + 64)))) {
        free(s);
        return fail(hp, NL_ENOMEM, "out of memory");
    }
    hp->loud = 0;
    nl_num_nibs(0x02D9D, w);
    if (nd)
        m += drop_words(nd, w + m);
    memcpy(w + m, body, (size_t)n);
    m += n;
    if (k == 2 || k == 3)                       /* TWO{}N THREE{}N */
        nl_num_nibs((unsigned long)nl_rom(hp, k == 2 ? 0x631B9 : 0x631CD), w + m), m += 5;
    else if (k > 3) {                           /* bint k {}N */
        nl_num_nibs(0x02911, w + m);
        nl_num_nibs((unsigned long)k, w + m + 5);
        nl_num_nibs(0x05459, w + m + 10);
        m += 15;
    }
    if (k > 0)
        memcpy(w + m, s, (size_t)l), m += l;
    free(s);
    if (loud)
        romptr(w + m, NL_LIB, NL_DRAW), m += 11;
    nl_num_nibs(0x0312B, w + m);
    hp->batch++;
    nl_hold(hp);
    r = nl_put(hp, w, m + 5);
    free(w);
    if (r == NL_EHP && hp->hperr == 1 && nd) {     /* no room even after a GC: the held objects may */
        uint8_t d[26];                              /*   be it, :: drops ; alone, then the batch again */
        long dn = 5 + drop_words(nd, d + 5);
        nl_num_nibs(0x02D9D, d);
        nl_num_nibs(0x0312B, d + dn);
        nl_hold(hp);
        if (!(r = nl_put(hp, d, dn + 5))) {
            hp->drops = 0;
            if (!(r = nl_eval(hp, timeout, NULL, 0, 0.3))) {
                hp->batch--;
                hp->loud = loud;
                return batchc(hp, body, n, k, timeout, out, len, cap, whole);
            }
        }
    }
    if (!r) {
        hp->drops = 0;                  /* on the stack: E runs them first */
        r = nl_eval(hp, timeout, NULL, 0, 0.3);
    }
    if (r == NL_EHP && loud) {          /* the error skipped NlDraw */
        uint8_t d[22];
        int e = hp->hperr;
        char msg[NL_MSGLEN];
        memcpy(msg, hp->msg, sizeof msg);
        nl_num_nibs(0x02D9D, d);
        romptr(d + 5, NL_LIB, NL_DRAW);
        nl_num_nibs(0x0312B, d + 16);
        nl_hold(hp);
        if (!nl_put(hp, d, 21))
            nl_eval(hp, timeout, NULL, 0, 0.3);
        hp->hperr = e;
        memcpy(hp->msg, msg, sizeof msg);
    }
    hp->batch--;
    if (r || k <= 0)
        return r;
    *len = 0;
    if ((r = sizeout(hp, 1, &sz, &addr)))
        return r;
    if (whole)
        *whole = sz;
    return fetch(hp, cap >= 0 && sz > cap ? cap : sz, addr, out, len);
}

/* p + E of obj. With held drops or NlDraw: a program without NlDraw gives its body (:: drops body ;,
 * nothing follows it), else :: drops obj NlDraw ; (code runs inline as under EVAL); another object
 * with held drops: they go first as :: DROP ; (inline it would be pushed, not evaluated) */
int nl_exec(nl_t *hp, const uint8_t *obj, long n, double timeout)
{
    unsigned long pro = n >= 5 ? nl_nibs_num(obj) : 0;
    int prog = pro == 0x02D9D && n >= 10 && nl_nibs_num(obj + n - 5) == 0x0312B, r;
    if (hp->loud || (hp->drops && (prog || pro == 0x02DCC)))
        return prog && !hp->loud ? batch(hp, obj + 5, n - 10, -1, timeout, NULL, NULL)
                                 : batch(hp, obj, n, -1, timeout, NULL, NULL);
    if ((r = nl_flush(hp)))
        return r;
    hp->batch++;
    nl_hold(hp);
    r = nl_put(hp, obj, n);
    if (!r)
        r = nl_eval(hp, timeout, NULL, 0, 0.3);
    hp->batch--;
    return r;
}

int nl_exec_body(nl_t *hp, const uint8_t *body, long n, double timeout)
{
    return batch(hp, body, n, -1, timeout, NULL, NULL);
}

int nl_get_body_cap(nl_t *hp, const uint8_t *body, long n, long cap, uint8_t **out, long *len, long *whole)
{
    return batchc(hp, body, n, 1, 60.0, out, len, cap, whole);
}

int nl_get_body(nl_t *hp, const uint8_t *body, long n, int k, double timeout, uint8_t **out, long *len)
{
    return batch(hp, body, n, k < 1 ? 1 : k, timeout, out, len);
}

/* a value in nltim's result list at o[*i] (n nibbles): an embedded bint, a ROM bint 0..#2B (PUSH#
 * gives ZERO #03FEF + 10 n) or an HXS (13 nibbles); -1 when none of them */
static double tim_val(const uint8_t *o, long n, long *i)
{
    if (*i + 5 > n)
        return -1;
    unsigned long p = nl_nibs_num(o + *i);
    double v = 0;
    if (p == 0x02911 && *i + 10 <= n)
        v = (double)nl_nibs_num(o + *i + 5), *i += 10;
    else if (p == 0x02A4E && *i + 23 <= n && nl_nibs_num(o + *i + 5) == 18) {
        for (int k = 12; k >= 0; k--)
            v = v * 16 + o[*i + 10 + k];
        *i += 23;
    } else if (p >= 0x03FEF && p < 0x03FEF + 10 * 0x2C && (p - 0x03FEF) % 10 == 0)
        v = (double)((p - 0x03FEF) / 10), *i += 5;
    else
        return -1;
    return v;
}

/* a real (02933) at o: its value */
static double real_val(const uint8_t *o)
{
    int e = o[7] * 100 + o[6] * 10 + o[5];
    double m = 0;
    if (e >= 500)
        e -= 1000;
    for (int k = 19; k >= 11; k--)
        m = m * 10 + o[k];                      /* the first 9 digits (TEVAL: 4 decimals) */
    m /= 1e8;
    while (e > 0)
        m *= 10, e--;
    while (e < 0)
        m /= 10, e++;
    return o[20] >= 5 ? -m : m;
}

/* the HP49G: no TIM (its timer code differs), its TEVAL (ROMPTR 314 65): ob's results, then
 * :s: seconds (TAG s %) */
static int tim49(nl_t *hp, double timeout, double *ms)
{
    uint8_t b[11], *o = NULL;
    long n = -1;
    romptr(b, 0x314, 0x65);
    int r = batch(hp, b, 11, 1, timeout, &o, &n);
    if (n < 0) {
        free(o);
        return r ? r : fail(hp, NL_ERR, "tim: no result");
    }
    int r2 = nl_drop_later(hp, 1);              /* the time */
    if (!r)
        r = r2;
    if (n < 30 || nl_nibs_num(o) != 0x02AFC || o[5] != 1 || o[6] || o[7] + 16 * o[8] != 's' ||
            nl_nibs_num(o + 9) != 0x02933) {
        free(o);
        return fail(hp, NL_EPROTO, "tim: TEVAL gave no :s: real");
    }
    *ms = real_val(o + 9) * 1000;
    free(o);
    return r;
}

int nl_tim(nl_t *hp, double timeout, double *ms)
{
    uint8_t *b, *o = NULL;
    long nb, n = -1, i = 5;
    double v[6];
    if (hp->wmodel == '9')
        return tim49(hp, timeout, ms);
    int r = code(hp, "nltim", -1, -1, &b, &nb);
    if (r)
        return r;
    r = batch(hp, b, nb, 6, timeout, &o, &n);
    free(b);
    if (n < 0) {
        free(o);
        return r ? r : fail(hp, NL_ERR, "tim: no result");
    }
    int r2 = nl_drop_later(hp, 1);              /* the result list */
    if (!r)
        r = r2;
    for (int k = 0; k < 6; k++)
        if (n < 10 || nl_nibs_num(o) != 0x02A74 || (v[k] = tim_val(o, n, &i)) < 0) {
            free(o);
            return fail(hp, NL_EPROTO, "tim: result %d not a number", k + 1);
        }
    free(o);
    /* TIM: per run ticks - 0.01 (c + 7 l); the object's run minus the NOP run, + 0.31 ticks */
    double t1 = v[2] - 0.01 * (v[0] + 7 * v[1]), t2 = v[5] - 0.01 * (v[3] + 7 * v[4]);
    *ms = (t1 - t2 + 0.31) / 8.192;
    return r;
}

int nl_draw(nl_t *hp)
{
    uint8_t p[11];                      /* :: ; then NlDraw (nl_num_nibs writes 6) */
    nl_num_nibs(0x02D9D, p);
    nl_num_nibs(0x0312B, p + 5);
    hp->loud = 1;
    return nl_exec(hp, p, 10, 10.0);
}

static int put_z(nl_t *hp, const uint8_t *obj, long n, const uint8_t *tok, long ntok, int raw, long *sent, int port)
{
    uint8_t *t = NULL, *pad = NULL;
    int r;
    char m[NL_MSGLEN];
    long sz;
    {   /* the prolog must agree with n (an unknown prolog: trust the caller) */
        uint8_t *ob = malloc((size_t)n + 10);
        if (!ob)
            return fail(hp, NL_ENOMEM, "out of memory");
        memcpy(ob, obj, (size_t)n);
        memset(ob + n, 0, 10);
        r = nl_obsize(ob, n + 10, 0, &sz, m);
        free(ob);
        if (r == NL_ERR)
            return fail(hp, NL_ERR, "%s", m);
        if (r == NL_OK && sz != n)
            return fail(hp, NL_ERR, "object is %ld nibbles, its prolog says %ld", n, sz);
    }
    if (port && n < 10)
        return fail(hp, NL_ERR, "a port object is at least 10 nibbles");
    if (n < 10) {               /* the HP needs >= 10 (its filler is an HXS): wrap as :: ' obj ; */
        static const uint8_t head[10] = { 0xD, 9, 0xD, 2, 0, 7, 9, 0xE, 6, 0 };
        static const uint8_t tail[5] = { 0xB, 2, 1, 3, 0 };
        uint8_t w[25];
        memcpy(w, head, 10);
        memcpy(w + 10, obj, (size_t)n);
        memcpy(w + 10 + n, tail, 5);
        int held = hp->nocancel;
        nl_hold(hp);                                    /* the wrapper never stays on the stack */
        r = nl_put_z(hp, w, n + 15, NULL, 0, raw, sent);
        if (r)
            return r;
        r = nl_eval(hp, 600.0, NULL, 0, 0.3);           /* pushes obj */
        hp->nocancel = held;
        return r;
    }
    if (!NL_HAS(hp, NL_CAP_F3)) /* p/P take the n nibbles raw (no count, no tokens: the SX core) */
        tok = obj, ntok = n, raw = 0;
    if (raw) {                  /* count: n < 15 one nibble, else 15 + v3(n - 15), then n literals */
        long v = n - 15, k = 0;
        t = malloc((size_t)n + 16);
        if (!t)
            return fail(hp, NL_ENOMEM, "out of memory");
        if (n < 15)
            t[k++] = (uint8_t)n;
        else {
            t[k++] = 15;
            while (v >= 8) {
                t[k++] = (uint8_t)(8 | (v & 7));
                v >>= 3;
            }
            t[k++] = (uint8_t)v;
        }
        memcpy(t + k, obj, (size_t)n);
        ntok = k + n;
        tok = t;
    } else if (!tok) {
        if ((r = nl_f3_encode(obj, n, &t, &ntok, 256)))
            return fail(hp, r, "out of memory");
        tok = t;
    }
    nl_tlog("put %ld nibbles, %ld sent", n, ntok);
    size_t nb = ((size_t)ntok + 1) / 2;
    pad = malloc(nb + 2);
    if (!pad) {
        free(t);
        return fail(hp, NL_ENOMEM, "out of memory");
    }
    nl_nibs_to_bytes(tok, (size_t)ntok, pad);       /* byte-padded with a 0 nibble */
    unsigned c = nl_crc(obj, (size_t)n, 0);
    pad[nb] = (uint8_t)(c & 255);
    pad[nb + 1] = (uint8_t)(c >> 8);
    uint8_t nn[14] = { 0 };
    nl_num_nibs((unsigned long)n, nn);
    if (port) {                 /* P: n, 0, port byte; the object goes behind port k's EOS */
        nn[12] = (uint8_t)(port & 15);
        nn[13] = (uint8_t)(port >> 4);
    }
    if ((r = frame(hp, port ? 'P' : 'p', nn, port ? 14 : 6)) || (r = status(hp, 15.0)))  /* ready: K */
        goto out;
    if ((r = send_prog(hp, pad, nb + 2))) {
        if (r == NL_ECANCEL) {      /* as a timeout: the HP drains until ~0.5 s quiet */
            nap(1.0);
            drain(hp);
        }
        goto out;
    }
    r = status(hp, 5.0 + (double)n / 2000);                         /* the CRC pass over the object */
    if (r == NL_ETIMEOUT || r == NL_EPROTO || r == NL_EHP)
        nap(1.0);       /* a failed p drains until ~0.5 s quiet: send nothing meanwhile */
    if (!r && sent)
        *sent = (long)(2 * nb);     /* len(tok) after padding to even */
out:
    free(t);
    free(pad);
    return r;
}

int nl_upload_port(nl_t *hp, const uint8_t *obj, long n, int z, int port, long *sent)
{
    int r;
    if (port < 1)
        return fail(hp, NL_ERR, "P: port %d (port 0 is main RAM)", port);
    if (z && n >= 400 && NL_HAS(hp, NL_CAP_F3)) {
        uint8_t *tok;
        long nt;
        if ((r = nl_f3_encode(obj, n, &tok, &nt, 256)))
            return fail(hp, r, "out of memory");
        if (nt + 16 < n) {
            r = put_z(hp, obj, n, tok, nt, 0, sent, port);
            free(tok);
            return r;
        }
        free(tok);
    }
    return put_z(hp, obj, n, NULL, 0, 1, sent, port);
}

int nl_backup(const unsigned char *id, int idlen, const uint8_t *obj, long n, uint8_t **out, long *nout)
{
    long l = 10 + 4 + 2 * (long)idlen + n + 10, k = 10;
    uint8_t *b = malloc((size_t)l);
    if (!b || idlen < 1 || idlen > 255) {
        free(b);
        return b ? NL_ERR : NL_ENOMEM;
    }
    nl_num_nibs(0x02B62, b);
    nl_num_nibs((unsigned long)(l - 5), b + 5);
    b[k++] = (uint8_t)(idlen & 15);
    b[k++] = (uint8_t)(idlen >> 4);
    for (int i = 0; i < idlen; i++) {
        b[k++] = id[i] & 15;
        b[k++] = id[i] >> 4;
    }
    b[k++] = (uint8_t)(idlen & 15);
    b[k++] = (uint8_t)(idlen >> 4);
    memcpy(b + k, obj, (size_t)n);
    k += n;
    nl_num_nibs(0x02911, b + k);
    b[k + 5] = 0;
    unsigned c = nl_crc(b + 5, (size_t)(k + 6 - 5), 0);       /* CKLBCRC: length .. the BINT's 0 */
    for (int i = 0; i < 4; i++)
        b[k + 6 + i] = (uint8_t)(c >> (4 * i) & 15);
    *out = b;
    *nout = l;
    return NL_OK;
}

int nl_install_p(nl_t *hp, const uint8_t *lib, long n, int port, int z)
{
    if (n < 15)
        return fail(hp, NL_ERR, "not a library");
    int t = lib[10] | lib[11] << 4, r;
    long off = 12 + (t ? 2 * t + 2 : 0);
    if (off + 3 > n)
        return fail(hp, NL_ERR, "not a library");
    int lid = lib[off] | lib[off + 1] << 4 | lib[off + 2] << 8;
    if ((r = nl_upload_port(hp, lib, n, z, port, NULL)))
        return r;
    return nl_lib_use(hp, lid, off, port);
}

int nl_put(nl_t *hp, const uint8_t *obj, long n)
{
    return nl_put_z(hp, obj, n, NULL, 0, 1, NULL);
}

int nl_upload(nl_t *hp, const uint8_t *obj, long n, int z, long *sent)
{
    if (z && n >= 400 && NL_HAS(hp, NL_CAP_F3)) {
        uint8_t *tok;
        long nt;
        int r = nl_f3_encode(obj, n, &tok, &nt, 256);
        if (r)
            return fail(hp, r, "out of memory");
        if (nt + 16 < n) {
            r = nl_put_z(hp, obj, n, tok, nt, 0, sent);
            free(tok);
            return r;
        }
        free(tok);
    }
    int r = nl_put_z(hp, obj, n, NULL, 0, 1, sent);
    return r;
}

/* ---- commands ---- */
/* obj[5:10] = num_nibs(len - 5)[:5]: the code object's length field */
static void setlen(uint8_t *o, long l)
{
    uint8_t t[6];
    nl_num_nibs((unsigned long)(l - 5), t);
    memcpy(o + 5, t, 5);
}

int nl_baud(nl_t *hp, int baud)
{
    int i, r;
    for (i = 0; i < 8 && bau[i].baud != baud; i++)
        ;
    if (i == 8)
        return fail(hp, NL_ERR, "baud %d not supported", baud);
    /* nlpoke writes the rate cell + magic #5AC3; the core takes it when it takes over again,
     * so E's reply comes at the new rate */
    uint8_t *o;
    long l;
    if ((r = code(hp, "nlpoke", nl_ram(hp, NL_RATE), 5, &o, &l)))
        return r;
    uint8_t *ob = realloc(o, (size_t)l + 5);
    if (!ob) {
        free(o);
        return fail(hp, NL_ENOMEM, "out of memory");
    }
    static const uint8_t mg[4] = { 3, 0xC, 0xA, 5 };
    ob[l] = (uint8_t)bau[i].code;
    memcpy(ob + l + 1, mg, 4);
    l += 5;
    setlen(ob, l);
    nl_hold(hp);
    r = nl_put(hp, ob, l);
    free(ob);
    if (r)
        return r;
    r = frame(hp, 'E', NULL, 0);
    hp->nocancel = 0;
    if (r)
        return r;
    nlp_drain(hp);
    nl_speed(hp, baud);
    return status(hp, 10.0);
}

/* nlpoke with its n nibbles: the code object that writes d at addr */
static int poke_obj(nl_t *hp, long addr, const uint8_t *d, long n, uint8_t **out, long *len)
{
    uint8_t *o;
    long l;
    int r = code(hp, "nlpoke", addr, n, &o, &l);
    if (r)
        return r;
    uint8_t *ob = realloc(o, (size_t)(l + n));
    if (!ob) {
        free(o);
        return fail(hp, NL_ENOMEM, "out of memory");
    }
    memcpy(ob + l, d, (size_t)n);
    l += n;
    setlen(ob, l);
    *out = ob;
    *len = l;
    return NL_OK;
}

int nl_write(nl_t *hp, long addr, const uint8_t *d, long n)
{
    uint8_t *o = NULL;
    long l = 0;
    int r = poke_obj(hp, addr, d, n, &o, &l);
    if (r)
        return r;
    r = nl_exec(hp, o, l, 600.0);
    free(o);
    return r;
}

int nl_depth(nl_t *hp, long *depth)
{
    uint8_t b[5 * 32];
    int r = nl_read(hp, nl_ram(hp, NL_DSKTOP), 5, b);
    if (r)
        return r;
    long p = (long)nl_nibs_num(b), d = 0;
    for (;;) {
        if ((r = nl_read(hp, p + 5 * d, 5 * 32, b)))
            return r;
        for (int i = 0; i < 32; i++)
            if (nl_nibs_num(b + 5 * i) == 0) {
                *depth = d + i;
                return NL_OK;
            }
        d += 32;
    }
}

/* size and address nlsize left at NL_SIZEOUT; NL_ERR when it found no object */
static int sizeout(nl_t *hp, long level, long *size, long *addr)
{
    uint8_t rb[10];
    int r = nl_read(hp, nl_ram(hp, NL_SIZEOUT), 10, rb);
    if (r)
        return r;
    *size = (long)nl_nibs_num(rb);
    *addr = (long)nl_nibs_num(rb + 5);
    if (*size == 0)
        return fail(hp, NL_ERR, "no object on level %ld", level);
    return NL_OK;
}

int nl_level(nl_t *hp, long level, long *size, long *addr)
{
    uint8_t *o;
    long l;
    int r = code(hp, "nlsize", level, -1, &o, &l);
    if (r)
        return r;
    r = nl_exec(hp, o, l, 600.0);
    free(o);
    return r ? r : sizeout(hp, level, size, addr);
}

/* sz nibbles from addr in chunks (progress and cancel): r, R for small ones */
static int fetch(nl_t *hp, long sz, long addr, uint8_t **obj, long *n)
{
    int r = NL_OK;
    uint8_t *d = malloc((size_t)sz);
    if (!d)
        return fail(hp, NL_ENOMEM, "out of memory");
    report(hp, 0, sz);
    for (long k = 0; k < sz; k += 4096) {
        long c = sz - k < 4096 ? sz - k : 4096;
        if (hp->cancel)
            r = fail(hp, NL_ECANCEL, "canceled");
        else
            r = nl_read_any(hp, addr + k, c, 0, d + k);
        if (r) {
            free(d);
            return r;
        }
        report(hp, k + c, sz);
    }
    *obj = d;
    *n = sz;
    return NL_OK;
}

int nl_get(nl_t *hp, long level, uint8_t **obj, long *n)
{
    long sz, addr;
    int r = nl_level(hp, level, &sz, &addr);
    return r ? r : fetch(hp, sz, addr, obj, n);
}

/* obj as one element of the batch (a program nested: it may leave its :: early) */
int nl_exec_getn(nl_t *hp, const uint8_t *obj, long n, int k, double timeout, uint8_t **out, long *len)
{
    return batch(hp, obj, n, k < 1 ? 1 : k, timeout, out, len);
}

int nl_exec_get(nl_t *hp, const uint8_t *obj, long n, double timeout, uint8_t **out, long *len)
{
    return batch(hp, obj, n, 1, timeout, out, len);
}

/* words (5-nibble addresses, at most 16) as a body: its length */
static int words(const unsigned long *cmd, int k, uint8_t *p)
{
    for (int i = 0; i < k; i++)
        nl_num_nibs(cmd[i], p + 5 * i);
    return 5 * k;
}

int nl_run_get(nl_t *hp, const unsigned long *cmd, int k, uint8_t **out, long *len)
{
    uint8_t p[5 * 16 + 1];      /* nl_num_nibs writes 6 */
    *len = -1;
    if (k > 16)
        return fail(hp, NL_ERR, "program too long");
    return batch(hp, p, words(cmd, k, p), 1, 60.0, out, len);
}

int nl_run(nl_t *hp, const unsigned long *cmd, int k)
{
    uint8_t p[5 * 16 + 1];
    if (k > 16)
        return fail(hp, NL_ERR, "program too long");
    return batch(hp, p, words(cmd, k, p), -1, 60.0, NULL, NULL);
}

int nl_errmsg(nl_t *hp, int num, unsigned char *out, int max, int *len)
{
    uint8_t p[16], *o;          /* nl_num_nibs writes 6 */
    long n;
    int r, k = 0;
    *len = 0;
    nl_num_nibs(0x02911, p);                /* bint num */
    nl_num_nibs((unsigned long)num, p + 5);
    nl_num_nibs(0x04D64, p + 10);           /* GETTHEMESG: #70000 = the DOERR text */
    if ((r = nl_get_body(hp, p, 15, 1, 60.0, &o, &n)) && n < 0)
        return r;
    int r2 = nl_drop_later(hp, 1);
    if (r)
        return r;
    if (n >= 10 && nl_nibs_num(o) == 0x02A2C)
        for (k = 0; k < (n - 10) / 2 && k < max; k++)
            out[k] = (unsigned char)(o[10 + 2 * k] | o[11 + 2 * k] << 4);
    free(o);
    *len = k;
    return r2;
}

/* a table code object (nlvars, nlports): p + E (one GC and a retry when the HP has no room),
 * its string read with r (address and size at NL_SIZEOUT), then DROP */
static int table(nl_t *hp, const char *name, long a, long b, uint8_t **out, long *n)
{
    static const unsigned long gc = 0x05F42, drop = 0x03244;   /* GARBAGE, DROP */
    uint8_t *o, sz[10];
    long l, k, addr;
    int r;
    *out = NULL;
    *n = 0;
    int loud = hp->loud;                    /* for the closing DROP: the screen shows the end */
    hp->loud = 0;
    for (int retry = 1;; retry = 0) {
        if ((r = code(hp, name, a, b, &o, &l)))
            return r;
        r = nl_exec(hp, o, l, 60.0);
        free(o);
        if (!r)
            break;
        if (r != NL_EHP || !retry || (r = nl_run(hp, &gc, 1)))
            return r;
    }
    if ((r = nl_read(hp, nl_ram(hp, NL_SIZEOUT), 10, sz)))
        return r;
    k = (long)nl_nibs_num(sz);
    addr = (long)nl_nibs_num(sz + 5);
    if (!(o = malloc((size_t)k + 1)))
        return fail(hp, NL_ENOMEM, "out of memory");
    if (k > 64)
        r = nl_read_z(hp, addr, k, o, NULL);
    if (k <= 64 || r == NL_EHP)             /* r: no free memory for its table */
        r = k ? nl_read(hp, addr, k, o) : NL_OK;
    if (!r) {
        hp->loud = loud;                    /* loud: dropped now (the screen shows the end), else held */
        r = loud ? nl_run(hp, &drop, 1) : nl_drop_later(hp, 1);
    }
    if (r) {
        free(o);
        return r;
    }
    *out = o;
    *n = k;
    return NL_OK;
}

int nl_table(nl_t *hp, int flags, long root, uint8_t **out, long *n)
{
    return table(hp, "nlvars", flags, nl_ram(hp, root), out, n);
}

int nl_ports(nl_t *hp, uint8_t **out, long *n)
{
    return table(hp, "nlports", -1, -1, out, n);
}

/* the string object at o[i]: its content into a copy (*out, *n) */
static int str_content(nl_t *hp, const uint8_t *o, long len, long i, uint8_t **out, long *n)
{
    if (i + 10 > len || nl_nibs_num(o + i) != 0x02A2C || (long)nl_nibs_num(o + i + 5) + i + 5 > len)
        return fail(hp, NL_ERR, "stack table: not a string");
    long k = (long)nl_nibs_num(o + i + 5) - 5;
    if (!(*out = malloc((size_t)k + 1)))
        return fail(hp, NL_ENOMEM, "out of memory");
    memcpy(*out, o + i + 10, (size_t)k);
    *n = k;
    return NL_OK;
}

int nl_stack_view(nl_t *hp, int text, uint8_t **tab, long *tn, uint8_t **peek, long *pn)
{
    return nl_stack_after(hp, NULL, 0, text, tab, tn, peek, pn);
}

int nl_stack_after(nl_t *hp, const uint8_t *pre, long npre, int text, uint8_t **tab, long *tn,
                   uint8_t **peek, long *pn)
{
    nl_viewq_t q = { pre, npre, 1, text, 0, -1, 0 };   /* (the stack table: its own marker) */
    nl_view_t v;
    int r = nl_view(hp, &q, &v);
    *tab = v.tab, *tn = v.tn, *peek = v.peek, *pn = v.pn;
    return r;
}

/* the element of list o (n nibbles) at *j: a copy of it (whole: 1) or of a string's content */
static int elem(nl_t *hp, const uint8_t *o, long n, long *j, int whole, uint8_t **out, long *len)
{
    static const uint8_t nlist[] = { 4, 7, 10, 2, 0, 11, 2, 1, 3, 0 },     /* 02A74 0312B */
                         nstr[] = { 12, 2, 10, 2, 0, 5, 0, 0, 0, 0 };     /* 02A2C 00005 */
    unsigned long w = *j + 5 <= n ? nl_nibs_num(o + *j) : 0;
    if (w == 0x055E9 || w == 0x055DF) { /* NULL{} / NULL$ (an empty result): a ROM pointer, not inline */
        const uint8_t *e = w == 0x055E9 ? nlist : nstr;
        *j += 5;
        if (!whole && w == 0x055E9)
            return fail(hp, NL_ERR, "stack table: not a string");
        if (!(*out = malloc(10)))
            return fail(hp, NL_ENOMEM, "out of memory");
        if (whole)
            memcpy(*out, e, 10), *len = 10;
        else
            *len = 0;                   /* NULL$'s content */
        return NL_OK;
    }
    long k;
    int r = nl_obsize(o, n, *j, &k, hp->msg);
    if (r || *j + k > n)
        return r ? r : fail(hp, NL_ERR, "view: an element past the list");
    if (!whole)
        r = str_content(hp, o, *j + k, *j, out, len);
    else if (!(*out = malloc((size_t)k + 1)))
        r = fail(hp, NL_ENOMEM, "out of memory");
    else
        memcpy(*out, o + *j, (size_t)k), *len = k;
    *j += k;
    return r;
}

/* inline code objects: NL_SIZEOUT's address cell (GX #802A5) := 0 (before the action) / := 1 (after
 * it): an error leaves 0 (the action failed), 1 (the first nlvars after it had no room) or the
 * address nlvars wrote (a later part failed) (AD1EX D1=(5) cell C=0 A [C=C+1 A] DAT1=C A AD1EX LOOP);
 * the cell at nibble 15: the model's (mark) */
static const char mark0[] = "CCD20120001331F5A208D2145133142164808C";
static const char mark1[] = "CCD20320001331F5A208D2E6145133142164808C";

static long hexnibs(const char *h, uint8_t *o)
{
    long n = 0;
    for (; h[n]; n++)
        o[n] = (uint8_t)(h[n] <= '9' ? h[n] - '0' : h[n] - 'A' + 10);
    return n;
}

static long mark(const nl_t *hp, const char *h, uint8_t *o)
{
    long n = hexnibs(h, o), a = nl_ram(hp, NL_SIZEOUT + 5);
    for (int i = 0; i < 5; i++)
        o[15 + i] = (uint8_t)(a >> 4 * i & 15);
    return n;
}

int nl_view(nl_t *hp, const nl_viewq_t *q, nl_view_t *v)
{
    static const unsigned long gc = 0x05F42;   /* GARBAGE */
    uint8_t *b = NULL, *sv = NULL, *pk = NULL, *vv = NULL, *o = NULL, sz[10], pa[6];
    long nb = 0, nsv, npk = 0, nvv = 0, n = 0;
    int st = !!q->stack, text = st && q->text, r, loud = hp->loud;
    int k = st + text + !!q->path + (q->vflags >= 0);
    int mk = (st && k > 1) || q->pre;           /* the markers: an error can be told apart */
    memset(v, 0, sizeof *v);
    nsv = 0;
    if (!k)
        return NL_OK;
    if (st && (r = code(hp, "nlvars", NL_VSTACK, nl_ram(hp, NL_CONTEXT), &sv, &nsv)))
        return r;
    if (text && (r = code(hp, "nlpeek", -1, -1, &pk, &npk)))
        goto out;
    if (q->vflags >= 0 && (r = code(hp, "nlvars", q->vflags, nl_ram(hp, q->vroot), &vv, &nvv)))
        goto out;
    if (!(b = malloc((size_t)(80 + q->npre + 11 + nsv + npk + 5 + nvv + 1)))) {
        r = fail(hp, NL_ENOMEM, "out of memory");
        goto out;
    }
    if (mk)
        nb = mark(hp, mark0, b);
    memcpy(b + nb, q->pre, (size_t)q->npre), nb += q->npre;
    if (q->pre)                                 /* the action ran */
        nb += mark(hp, mark1, b + nb);
    if (q->pre && loud)                         /* the screen: the program's result, not ours */
        romptr(b + nb, NL_LIB, NL_DRAW), nb += 11;
    hp->loud = 0;
    memcpy(b + nb, sv, (size_t)nsv), nb += nsv;
    memcpy(b + nb, pk, (size_t)npk), nb += npk; /* (right after the table: it skips one level) */
    if (!st)                                    /* no stack table: the variables' nlvars marks it */
        memcpy(b + nb, vv, (size_t)nvv), nb += nvv;
    if (q->path)                                /* (after it then: it can't fail) */
        nl_num_nibs((unsigned long)nl_rom(hp, 0x1A125), pa), memcpy(b + nb, pa, 5), nb += 5;     /* xPATH */
    if (st)
        memcpy(b + nb, vv, (size_t)nvv), nb += nvv;
    for (int retry = 1;; retry = 0) {
        r = nl_exec_getn(hp, b, nb, k, q->pre ? 86400.0 : 60.0, &o, &n);   /* a user program: no limit */
        if (r != NL_EHP || n >= 0)
            break;
        unsigned long cell = 0;
        if (mk && (r = nl_read(hp, nl_ram(hp, NL_SIZEOUT), 10, sz)))
            goto out;
        if (mk)
            cell = nl_nibs_num(sz + 5);
        if (cell > 1 && (cell < NL_RAM0(hp) || nl_nibs_num(sz) % 8))
            cell = 0;   /* not nlvars' table: the ROM's port code (copied into RAM up to #80309, over
                           #802A0) ran in the action and it failed (e.g. :0:X PURGE: Object In Use) */
        if (q->pre && cell == 0) {              /* the action failed: nothing of ours */
            v->tn = -1;
            r = NL_EHP;
            goto out;
        }
        if (q->pre && cell == 1) {              /* it ran, the first nlvars had no room (nothing of
                                                   ours): a GC, the views again without it */
            nl_viewq_t q2 = *q;
            q2.pre = NULL, q2.npre = 0;
            if (!(r = nl_run(hp, &gc, 1)))
                r = nl_view(hp, &q2, v);
            goto out;
        }
        if (!st) {                              /* the variables' nlvars failed: nothing ours */
            v->part = 1;
            goto out;
        }
        if (k > 1 && cell > 1) {
            /* the stack's nlvars ran, a later part failed: the user's depth from its table, the rest
               is ours; the stack only (the caller reads what is missing on its own) */
            long d, u = (long)nl_nibs_num(sz) / 8;
            if ((r = nl_depth(hp, &d)) || d < u) {
                r = r ? r : fail(hp, NL_ERR, "stack: depth %ld below the table's %ld", d, u);
                goto out;
            }
            if (!(r = fetch(hp, (long)nl_nibs_num(sz), (long)nl_nibs_num(sz + 5), &v->tab, &v->tn)))
                r = nl_drop_later(hp, (int)(d - u));
            v->part = 1;
            goto out;
        }
        if (!retry || (r = nl_run(hp, &gc, 1)))  /* nlvars: no room (nothing pushed) */
            break;
    }
    if (r)
        goto out;
    nl_drop_later(hp, 1);                       /* the one result, or the list { [T] [L] [P] [V] } */
    long j = 0;
    if (k > 1 && (n < 10 || nl_nibs_num(o) != 0x02A74))
        r = fail(hp, NL_ERR, "view: not a list");
    else if (k > 1)
        j = 5;
    if (!r && st)
        r = elem(hp, o, n, &j, 0, &v->tab, &v->tn);
    if (!r && text)
        r = elem(hp, o, n, &j, 1, &v->peek, &v->pn);
    if (!r && q->vflags >= 0 && !st)
        r = elem(hp, o, n, &j, 0, &v->vars, &v->vn);
    if (!r && q->path)
        r = elem(hp, o, n, &j, 1, &v->path, &v->pathn);
    if (!r && q->vflags >= 0 && st)
        r = elem(hp, o, n, &j, 0, &v->vars, &v->vn);
out:
    if (r && r != NL_EHP)
        nl_view_free(v), v->tn = 0;
    free(b), free(sv), free(pk), free(vv), free(o);
    return r;
}

void nl_view_free(nl_view_t *v)
{
    free(v->tab), free(v->peek), free(v->path), free(v->vars);
    v->tab = v->peek = v->path = v->vars = NULL;
}

static int run_code(nl_t *hp, const char *name)     /* P of a patch-free code object, no E */
{
    uint8_t *o;
    long l;
    int r = code(hp, name, -1, -1, &o, &l);
    if (r)
        return r;
    r = nl_put(hp, o, l);
    free(o);
    return r;
}

int nl_install(nl_t *hp, const uint8_t *lib, long n, int port, int z)
{
    int r = nl_upload(hp, lib, n, z, NULL);
    return r ? r : nl_install_top(hp, port);
}

int nl_install_top(nl_t *hp, int port)
{
    uint8_t re[21];
    int r;
    nl_real_nibs(port, re);
    nl_hold(hp);                        /* port number + nlinst + E: never split */
    if ((r = nl_put(hp, re, 21)) || (r = run_code(hp, "nlinst")))
        return r;
    return nl_eval(hp, 60.0, NULL, 0, 0.3);
}

int nl_purge(nl_t *hp, long libnum)
{
    uint8_t re[21];
    nl_real_nibs(libnum, re);
    nl_hold(hp);                        /* lib number + nlpurge + E: never split */
    int r = nl_put(hp, re, 21);
    if (r || (r = run_code(hp, "nlpurge")))
        return r;
    return nl_eval(hp, 60.0, NULL, 0, 0.3);
}

int nl_copy_port(nl_t *hp, long addr, long n, int k, int m)
{
    long v[4] = { addr, n, k, m };
    uint8_t *o;
    long l;
    if (m < 1 || m == k)
        return fail(hp, NL_ERR, "copy from port %d into port %d", k, m);
    int r = nl_code4(hp->wmodel, "nlcopy", v, &o, &l, hp->msg);
    if (r)
        return r == NL_ENOMEM ? fail(hp, r, "out of memory") : r;
    r = nl_exec(hp, o, l, 60.0);
    free(o);
    return r;
}

int nl_lib_use(nl_t *hp, int lid, long off, int port)
{
    uint8_t re[21], *o;
    long l;
    int r = code(hp, "nllib", off, lid, &o, &l);
    if (r)
        return r;
    nl_real_nibs(port, re);
    nl_hold(hp);                        /* port number + nllib + E: never split */
    if (!(r = nl_put(hp, re, 21)))
        r = nl_put(hp, o, l);
    free(o);
    return r ? r : nl_eval(hp, 60.0, NULL, 0, 0.3);
}

int nl_quit(nl_t *hp)
{
    int r = frame(hp, 'Q', NULL, 0);
    return r ? r : status(hp, 2.0);
}

int nl_sleep(nl_t *hp)
{
    int r = frame(hp, 'Z', NULL, 0);
    return r ? r : status(hp, 2.0);
}

/* NIBLINK replaced: lib, %port and :: %6BB nlpurge nlinst ROMPTR 6BB 0 ; pushed, then X: NLSRV's
   loop ends and EVALs that program, so nothing points into the old library (port 0 runs in place:
   during E its purge is Object In Use). An older NLSRV's X restarts it unchanged, the program left
   on the stack: dropped, then the old way (purge, install, X: ports other than 0 only). */
int nl_update(nl_t *hp, const uint8_t *lib, long n, int port, const char **how)
{
    unsigned long crc = 0;
    long d0, d, lp, li;
    uint8_t *op = NULL, *oi = NULL, *w = NULL, re[21];
    for (int i = 0; i < 4; i++)
        crc |= (unsigned long)lib[n - 4 + i] << (4 * i);
    int r = nl_depth(hp, &d0);
    if (r || (r = nl_upload(hp, lib, n, 0, NULL)))     /* the running server may be old: P */
        return r;
    if ((r = code(hp, "nlpurge", -1, -1, &op, &lp)) || (r = code(hp, "nlinst", -1, -1, &oi, &li)))
        goto out;
    if (!(w = malloc((size_t)(5 + 21 + lp + li + 11 + 5 + 1)))) {   /* (+1: nl_num_nibs writes 6) */
        r = fail(hp, NL_ENOMEM, "out of memory");
        goto out;
    }
    nl_num_nibs(0x02D9D, w);
    nl_real_nibs(0x6BB, w + 5);
    memcpy(w + 26, op, (size_t)lp);
    memcpy(w + 26 + lp, oi, (size_t)li);
    romptr(w + 26 + lp + li, 0x6BB, 0);
    nl_num_nibs(0x0312B, w + 37 + lp + li);
    nl_real_nibs(port, re);
    nl_hold(hp);                        /* %port + program + X: never split */
    if ((r = nl_put(hp, re, 21)) || (r = nl_put(hp, w, 42 + lp + li)) ||
        (r = frame(hp, 'X', NULL, 0)) || (r = status(hp, 2.0)))
        goto out;
    nap(0.5);           /* the old loop ends, the program replaces the library and starts it */
    if ((r = nl_wake(hp, 30, how)) || hp->wcrc == crc)
        goto out;
    if ((r = nl_depth(hp, &d)) || (d > d0 && ((r = nl_drop_later(hp, (int)(d - d0))) || (r = nl_flush(hp)))))
        goto out;
    if ((r = nl_purge(hp, 0x6BB)) || (r = nl_install(hp, lib, n, port, 0)) ||
        (r = frame(hp, 'X', NULL, 0)) || (r = status(hp, 2.0)))
        goto out;
    nap(0.5);
    r = nl_wake(hp, 30, how);
out:
    free(op);
    free(oi);
    free(w);
    return r;
}

int nl_dump(nl_t *hp, long addr, long n, double timeout, nl_dumpres_t *res)
{
    uint8_t *o;
    long l;
    int r = code(hp, "nlsend", addr, n, &o, &l);
    if (r)
        return r;
    nl_hold(hp);
    r = nl_put(hp, o, l);
    free(o);
    if (!r) {
        r = frame(hp, 'E', NULL, 0);
        hp->nocancel = 0;
    }
    if (r)
        return r;
    double te = now(), t1 = -1, tl = 0, end = te + timeout;
    nl_f3dec_t dec;
    long nb = 0;
    nl_f3dec_init(&dec, -1, NULL);
    while (!dec.done) {
        double t = end - now();
        if (hp->cancel) {
            quiet(hp, 0.5);
            r = fail(hp, NL_ECANCEL, "canceled");
            goto bad;
        }
        int f = t <= 0 ? 0 : fill(hp, t < 0.2 ? t : 0.2);     /* short waits: cancel check */
        if (f == 0 && t > 0)
            continue;
        if (f < 0)
            r = sysfail(hp, "read");
        else if (f == 0)
            r = fail(hp, NL_ETIMEOUT, "dump timeout: %ld bytes, %ld of %ld nibbles", nb, dec.len, dec.n);
        if (f <= 0)
            goto bad;
        tl = now();
        if (t1 < 0)
            t1 = tl;
        size_t i;
        for (i = 0; i < hp->pendn; i++) {
            uint8_t x = hp->pend[i];
            nb++;
            if (nl_f3dec_feed(&dec, x & 15) || nl_f3dec_feed(&dec, x >> 4)) {
                r = fail(hp, NL_ERR, "dump stream bad after %ld bytes: %s", nb, dec.err);
                goto bad;
            }
            if (dec.n == 0) {           /* the E reply still follows: take it, the link stays in step */
                take(hp, i + 1);
                status(hp, 30);
                r = fail(hp, NL_ERR, "NLSEND: not enough free memory");
                goto bad;
            }
            if (dec.done) {
                i++;
                break;
            }
        }
        if (dec.n > 0)
            report(hp, dec.len, dec.n);
        take(hp, i);        /* what is left: the status byte, if already here */
    }
    if (dec.n != n) {
        r = fail(hp, NL_ERR, "NLSEND echoed n = %ld, asked %ld", dec.n, n);
        goto bad;
    }
    if ((r = status(hp, 30)))
        goto bad;
    res->data = dec.out;
    res->n = dec.n;
    res->bytes = nb;
    res->t_first = t1 - te;
    res->t_total = tl - te;
    res->t_stream = tl - t1;
    return NL_OK;
bad:
    nl_f3dec_free(&dec);
    return r;
}

/* ---- for nl_dbg.c (nl_int.h) ---- */
int nl__frame(nl_t *hp, char cmd, const uint8_t *nibs, size_t n)
{
    static int flog = -1;               /* NL_FRAMELOG: each debugger frame (tests: what a step sends) */
    if (flog < 0)
        flog = getenv("NL_FRAMELOG") != NULL;
    if (flog)
        fprintf(stderr, "frame: %c %05lX %ld\n", cmd, n >= 5 ? nl_nibs_num(nibs) : 0UL,
                n >= 11 ? (long)nl_nibs_num(nibs + 6) : 0L);
    if (n <= 16)
        return frame(hp, cmd, nibs, n);
    hp->st_req++;
    int r = catch_up(hp);
    if (r)
        return r;
    drain(hp);
    uint8_t *buf = malloc(n / 2 + 4);
    if (!buf)
        return fail(hp, NL_ENOMEM, "out of memory");
    unsigned c = nl_crc(nibs, n, 0);
    buf[0] = (uint8_t)cmd;
    size_t k = nl_nibs_to_bytes(nibs, n, buf + 1);
    buf[1 + k] = (uint8_t)(c & 255);
    buf[2 + k] = (uint8_t)(c >> 8);
    r = send_frame(hp, buf, 3 + k);
    free(buf);
    return r;
}
int nl__status(nl_t *hp, double timeout)
{
    return status(hp, timeout);
}
int nl__data(nl_t *hp, long n, uint8_t *out)
{
    return data(hp, n, out);
}

int nl__datav(nl_t *hp, long n1, long (*rest)(const uint8_t *, void *), void *ud, uint8_t *out, long cap)
{
    size_t nb = ((size_t)cap + 1) / 2;
    uint8_t *b = malloc(nb ? nb : 1), crcb[2];
    if (!b)
        return fail(hp, NL_ENOMEM, "out of memory");
    int r = recv_n(hp, b, ((size_t)n1 + 1) / 2, 2.0);
    if (!r) {
        nl_bytes_to_nibs(b, ((size_t)n1 + 1) / 2, (size_t)n1, out);
        long n2 = rest(out, ud);
        if (n2 < 0 || n1 + n2 > cap)    /* (each part starts on a byte: odd n1 too) */
            r = fail(hp, NL_EPROTO, "reply: bad length");
        else if (!(r = recv_n(hp, b, ((size_t)n2 + 1) / 2, 2.0 + (double)n2 / 1000))) {
            nl_bytes_to_nibs(b, ((size_t)n2 + 1) / 2, (size_t)n2, out + n1);
            if (!(r = recv_n(hp, crcb, 2, 2.0)) &&
                (unsigned)(crcb[0] | crcb[1] << 8) != nl_crc(out, (size_t)(n1 + n2), 0))
                r = fail(hp, NL_EPROTO, "CRC of the reply wrong");
        }
    }
    free(b);
    return r;
}
int nl__bau(int baud)
{
    for (size_t i = 0; i < sizeof bau / sizeof *bau; i++)
        if (bau[i].baud == baud)
            return bau[i].code;
    return 6;
}
