/* nl_port_posix.c: nl_port.h for macOS and Linux (termios, poll, a pty for the virtual serial cable) */
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include "nl_port.h"
#ifdef __linux__
#include <linux/serial.h>                 /* TIOCGSERIAL: is a ttyS* real */
/* termios2 (any rate, e.g. 15360): the kernel's struct; <asm/termbits.h> clashes with <termios.h> */
struct nl_termios2 {
    tcflag_t c_iflag, c_oflag, c_cflag, c_lflag;
    cc_t c_line, c_cc[19];
    speed_t c_ispeed, c_ospeed;
};
#ifndef BOTHER
#define BOTHER 0010000
#endif
#define NL_TCGETS2 _IOR('T', 0x2A, struct nl_termios2)    /* (own names: glibc's TCGETS2 needs its */
#define NL_TCSETS2 _IOW('T', 0x2B, struct nl_termios2)    /*  struct termios2, not declared here) */
#endif

static int sysfail(nl_t *hp, const char *what)
{
    snprintf(hp->msg, NL_MSGLEN, "%s: %s", what, strerror(errno));
    return NL_EIO;
}

/* the virtual serial cable (NL_VPORT): a pty, made once and kept until the program ends (closing a
   connection only detaches it), so its device (vname, Emu48's wire setting) stays the same through
   disconnects and other devices. Its other end stays open here too, so the emulator may close and
   reopen it (a pty whose other end nobody holds reads as hung up) */
static int vm = -1, vs = -1;            /* the pty: this end, the emulator's end */
static char vn[64];                     /* the emulator's end's device */

/* pacing (nl_vport_pace): the cable as an 8N1 line at vbaud (nlp_speed), both ways. Sent: each
   byte goes when the line is free for it (wline); received: what the emulator wrote waits in rq,
   byte i ready at rnext + i * 10 / vbaud (a real line's last bit) */
static int vpace, vbaud = 9600;
static double wline, rline, rnext;      /* line free again (out / in), rq[0] ready */
static uint8_t rq[1 << 16];
static size_t rqn;
#define BT (10.0 / vbaud)

void nl_vport_pace(int on)
{
    vpace = on;
    rqn = 0;
}

const char *nl_vport_name(void)
{
    return vn;
}

int nl_vport_make(char *msg)
{
    if (vm >= 0)
        return NL_OK;
    const char *sn;
    struct termios a;
    int m = posix_openpt(O_RDWR | O_NOCTTY), s = -1;
    if (m < 0 || grantpt(m) || unlockpt(m) || !(sn = ptsname(m)) || (s = open(sn, O_RDWR | O_NOCTTY)) < 0) {
        if (msg)
            snprintf(msg, NL_MSGLEN, "virtual serial port: %s", strerror(errno));
        if (m >= 0)
            close(m);
        return NL_EIO;
    }
    if (!tcgetattr(s, &a)) {
        cfmakeraw(&a);
        a.c_cflag |= CLOCAL | CREAD;
        tcsetattr(s, TCSANOW, &a);
    }
    fcntl(m, F_SETFL, fcntl(m, F_GETFL) | O_NONBLOCK);
    vm = m, vs = s;
    snprintf(vn, sizeof vn, "%s", sn);
    const char *p = getenv("NL_PACE");  /* paced from the start (tests: Emu48 at real speed) */
    vpace = p && atoi(p) > 0;
    return NL_OK;
}

static int vport_open(nl_t *hp)
{
    int r = nl_vport_make(hp->msg);
    if (r)
        return r;
    hp->fd = vm;
    snprintf(hp->vname, sizeof hp->vname, "%s", vn);
    return NL_OK;
}

int nlp_open(nl_t *hp, const char *dev)
{
    struct termios a;
    if (!strcmp(dev, NL_VPORT) || (vn[0] && !strcmp(dev, vn)))   /* (its device: the same cable) */
        return vport_open(hp);
    /* exclusive: another program on the same device fails instead of sharing the line */
    hp->fd = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (hp->fd < 0 && errno != EBUSY)
        return sysfail(hp, dev);
    if (hp->fd < 0 || flock(hp->fd, LOCK_EX | LOCK_NB) < 0) {
        snprintf(hp->msg, NL_MSGLEN, "device in use: %s (another NibLink?)", dev);
        if (hp->fd >= 0)
            close(hp->fd);
        hp->fd = -1;
        return NL_EIO;
    }
    ioctl(hp->fd, TIOCEXCL);
    if (tcgetattr(hp->fd, &a) < 0) {
        sysfail(hp, dev);
        close(hp->fd);
        hp->fd = -1;
        return NL_EIO;
    }
    a.c_iflag = a.c_oflag = a.c_lflag = 0;
    a.c_cflag = CS8 | CREAD | CLOCAL;
    cfsetispeed(&a, B9600);
    cfsetospeed(&a, B9600);
    if (tcsetattr(hp->fd, TCSANOW, &a) < 0) {
        sysfail(hp, "tcsetattr");
        close(hp->fd);
        hp->fd = -1;
        return NL_EIO;
    }
    tcflush(hp->fd, TCIOFLUSH);
    return NL_OK;
}

void nlp_close(nl_t *hp)
{
    if (hp->fd >= 0 && !hp->vname[0])  /* (the virtual cable stays: detached only) */
        close(hp->fd);
    hp->fd = -1;
    hp->vname[0] = 0;
}

void nlp_speed(nl_t *hp, int baud)
{
    if (hp->fd == vm && vm >= 0 && baud > 0)
        vbaud = baud;
#ifdef __APPLE__
    speed_t s = (speed_t)baud;      /* IOSSIOSPEED; a pty refuses it: ignored */
    (void)ioctl(hp->fd, _IOW('T', 2, speed_t), &s);
#elif defined(__linux__)
    struct nl_termios2 t;           /* any rate (15360) through termios2 + BOTHER; a pty takes it too */
    if (baud > 0 && ioctl(hp->fd, NL_TCGETS2, &t) == 0) {
        t.c_cflag = (t.c_cflag & ~(tcflag_t)CBAUD) | BOTHER;
        t.c_cflag = (t.c_cflag & ~(tcflag_t)(CBAUD << 16)) | (BOTHER << 16);   /* (input rate too) */
        t.c_ispeed = t.c_ospeed = (speed_t)baud;
        (void)ioctl(hp->fd, NL_TCSETS2, &t);
    }
#else
    (void)hp, (void)baud;
#endif
}

int nlp_write(nl_t *hp, const uint8_t *b, size_t n)
{
    int pace = vpace && hp->fd == vm;
    if (pace && wline < nlp_now())      /* the line idle: the first byte starts now */
        wline = nlp_now();
    while (n) {
        size_t m = n;
        if (pace) {                     /* the bytes that have arrived by now (last bit) */
            double t = nlp_now();
            if (t < wline + BT) {
                if (hp->cancel)
                    return NL_ECANCEL;
                nlp_nap(wline + BT - t);
                continue;
            }
            m = (size_t)((t - wline) / BT);
            if (m > n)
                m = n;
        }
        ssize_t k = write(hp->fd, b, m);
        if (k < 0) {
            if (errno == EAGAIN || errno == EINTR) {
                if (hp->cancel)         /* full (the virtual cable: Emu48's end closed) */
                    return NL_ECANCEL;
                struct pollfd p = { hp->fd, POLLOUT, 0 };
                (void)poll(&p, 1, 250);
                continue;
            }
            return sysfail(hp, "write");
        }
        b += k;
        n -= (size_t)k;
        if (pace)
            wline += (double)k * BT;
    }
    nlp_drain(hp);
    return NL_OK;
}

/* the virtual cable: tcdrain on the pty's master can wait forever, so drained = the emulator has
   read it (FIONREAD on its end, which we keep open); no progress for 2 s (its end closed: Emu48's
   UART off) or Cancel ends the wait */
void nlp_drain(nl_t *hp)
{
    if (hp->fd != vm) {
        tcdrain(hp->fd);
        return;
    }
    int q, last = -1;
    double end = 0;
    while (!hp->cancel && ioctl(vs, FIONREAD, &q) == 0 && q > 0) {
        if (q != last)
            last = q, end = nlp_now() + 2.0;
        else if (nlp_now() >= end)
            break;
        nlp_nap(0.001);
    }
}

void nlp_flush_out(nl_t *hp)
{
    if (hp->fd == vm)
        tcflush(hp->fd, TCOFLUSH);
}

/* the paced cable: what the emulator wrote into rq, then the bytes that have arrived by now */
static int vread(uint8_t *b, size_t n, int ms)
{
    double end = nlp_now() + ms / 1000.0;
    for (;;) {
        double t = nlp_now();
        ssize_t k = rqn < sizeof rq ? read(vm, rq + rqn, sizeof rq - rqn) : 0;
        if (k > 0) {
            if (!rqn)
                rnext = (rline > t ? rline : t) + BT;
            rqn += (size_t)k;
        } else if (k < 0 && errno != EAGAIN && errno != EINTR)
            return -1;
        if (rqn && t >= rnext) {
            size_t a = 1 + (size_t)((t - rnext) / BT);
            if (a > rqn)
                a = rqn;
            if (a > n)
                a = n;
            memcpy(b, rq, a);
            memmove(rq, rq + a, rqn - a);
            rqn -= a;
            rline = rnext + (double)(a - 1) * BT;
            rnext = rline + BT;
            return (int)a;
        }
        if (t >= end)
            return 0;
        double w = (rqn && rnext < end ? rnext : end) - t;
        if (rqn)
            nlp_nap(w);
        else {
            struct pollfd p = { vm, POLLIN, 0 };
            if (poll(&p, 1, (int)(w * 1000) + 1) < 0 && errno != EINTR)
                return -1;
        }
    }
}

int nlp_read(nl_t *hp, uint8_t *b, size_t n, int ms)
{
    if (vpace && hp->fd == vm)
        return vread(b, n, ms);
    struct pollfd p = { hp->fd, POLLIN, 0 };
    int r = poll(&p, 1, ms);
    if (r < 0)
        return errno == EINTR ? 0 : -1;
    if (r == 0)
        return 0;
    ssize_t k = read(hp->fd, b, n);
    if (k < 0)
        return errno == EAGAIN || errno == EINTR ? 0 : -1;
    return k == 0 ? -1 : (int)k;
}

void nlp_flush_in(nl_t *hp)
{
    if (hp->fd == vm)
        rqn = 0;
    tcflush(hp->fd, TCIFLUSH);
}

double nlp_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

void nlp_nap(double s)
{
    struct timespec ts;
    ts.tv_sec = (time_t)s;
    ts.tv_nsec = (long)((s - (double)ts.tv_sec) * 1e9);
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR)
        ;
}

int nl_port_list(char (*out)[NL_DEVLEN], int max)
{
#ifdef __APPLE__
    static const char *pat[] = { "/dev/cu.*" };
#else
    static const char *pat[] = { "/dev/ttyUSB*", "/dev/ttyACM*", "/dev/ttyAMA*", "/dev/ttyS*" };
#endif
    int n = 0;
    for (size_t k = 0; k < sizeof pat / sizeof *pat; k++) {
        glob_t g;
        if (glob(pat[k], 0, NULL, &g))
            continue;
        for (size_t i = 0; i < g.gl_pathc && n < max; i++) {
#ifdef __linux__
            if (!strncmp(g.gl_pathv[i], "/dev/ttyS", 9)) {   /* 32 of them on a PC, mostly no hardware */
                struct serial_struct ss;
                int fd = open(g.gl_pathv[i], O_RDWR | O_NOCTTY | O_NONBLOCK), real = 0;
                if (fd >= 0) {
                    real = ioctl(fd, TIOCGSERIAL, &ss) == 0 && ss.type != PORT_UNKNOWN;
                    close(fd);
                }
                if (!real)
                    continue;
            }
#endif
            snprintf(out[n++], NL_DEVLEN, "%s", g.gl_pathv[i]);
        }
        globfree(&g);
    }
    return n;
}
