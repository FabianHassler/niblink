/* niblink: command line of the niblink server link; the commands below.
 *   niblink PORT wake | depth | read ADDR N | readz ADDR N | write ADDR HEXNIBBLES | quit
 *                | get LEVEL [FILE] | put [--raw] HEXNIBBLES|FILE | eval | tim
 *                | install LIBFILE [PORT] | purge LIBNUM | update LIBFILE [PORT]
 *                | dump ADDR N [FILE.nib] [--rom [ROMFILE]]
 * ADDR in hex, N in nibbles (decimal or 0x..), HEXNIBBLES in memory order.
 * FILE = HP48 binary (HPHP48-x header); get writes one, put reads one. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include "niblink.h"

static const char usage[] =
    "usage: niblink PORT wake | depth | read ADDR N | readz ADDR N | write ADDR HEXNIBBLES | quit\n"
    "                    | get LEVEL [FILE] | put [--raw] HEXNIBBLES|FILE | eval | tim\n"
    "                    | install LIBFILE [PORT] | purge LIBNUM | update LIBFILE [PORT]\n"
    "                    | dump ADDR N [FILE.nib] [--rom [ROMFILE]]\n"
    "ADDR in hex, N in nibbles (decimal or 0x..), HEXNIBBLES in memory order.\n"
    "FILE = HP48 binary (HPHP48-x header); get writes one, put reads one.\n";

static nl_t hp;

static int die(const char *what, int r)
{
    (void)r;
    fprintf(stderr, "niblink: %s%s%s\n", what ? what : "", what ? ": " : "", hp.msg);
    return 1;
}

static double mono(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void print_hex(const uint8_t *n, long len)
{
    for (long i = 0; i < len; i++)
        putchar("0123456789ABCDEF"[n[i] & 15]);
    putchar('\n');
}

/* hex digits in memory order -> nibbles; NULL on a bad digit */
static uint8_t *parse_hex(const char *s, long *n)
{
    long l = (long)strlen(s);
    uint8_t *o = malloc((size_t)l + 1);
    for (long i = 0; o && i < l; i++) {
        char c = s[i];
        if (c >= '0' && c <= '9') o[i] = (uint8_t)(c - '0');
        else if (c >= 'A' && c <= 'F') o[i] = (uint8_t)(c - 'A' + 10);
        else if (c >= 'a' && c <= 'f') o[i] = (uint8_t)(c - 'a' + 10);
        else { free(o); o = NULL; }
    }
    *n = l;
    return o;
}

static int num(const char *s, int base, long *v)
{
    char *e;
    *v = strtol(s, &e, base);
    return *s && !*e;
}

static int badnum(const char *s)
{
    fprintf(stderr, "niblink: bad number '%s'\n", s);
    return 1;
}

int main(int argc, char **argv)
{
    long addr, n, v;
    int r;
    if (argc < 3) {
        fputs(usage, stderr);
        return 1;
    }
    const char *cmd = argv[2];
    static const char *const cmds[] = { "wake", "depth", "read", "readz", "write", "get", "put", "eval", "tim",
        "install", "purge", "update", "dump", "quit" };
    int known = 0;
    for (size_t i = 0; i < sizeof cmds / sizeof *cmds; i++)
        known |= !strcmp(cmd, cmds[i]);
    if (!known) {
        fputs(usage, stderr);
        return 1;
    }
    if (nl_open(&hp, argv[1], 9600))
        return die(NULL, 0);
    int rc = 0;
    argv += 2;
    argc -= 2;                          /* argv[0] = cmd */
    const char *how;
    if ((r = nl_wake(&hp, 30, &how)))   /* every command: W's reply gives the model (GX / SX) */
        rc = die(NULL, r);
    else if (!strcmp(cmd, "wake")) {
        puts(how);
    } else if (!strcmp(cmd, "depth")) {
        if ((r = nl_depth(&hp, &v)))
            rc = die(NULL, r);
        else
            printf("%ld\n", v);
    } else if (!strcmp(cmd, "read") || !strcmp(cmd, "readz")) {
        long a;
        if (argc < 3) { fputs(usage, stderr); rc = 1; }
        else if (!num(argv[1], 16, &a) || !num(argv[2], 0, &n) || n < 0) rc = badnum(argv[1]);
        else {
            uint8_t *d = malloc((size_t)n + 1);
            r = cmd[4] ? nl_read_z(&hp, a, n, d, NULL) : nl_read(&hp, a, n, d);
            if (r) rc = die(NULL, r);
            else print_hex(d, n);
            free(d);
        }
    } else if (!strcmp(cmd, "write")) {
        uint8_t *d;
        if (argc < 3) { fputs(usage, stderr); rc = 1; }
        else if (!num(argv[1], 16, &addr)) rc = badnum(argv[1]);
        else if (!(d = parse_hex(argv[2], &n))) rc = badnum(argv[2]);
        else {
            if ((r = nl_write(&hp, addr, d, n))) rc = die(NULL, r);
            else puts("ok");
            free(d);
        }
    } else if (!strcmp(cmd, "get")) {
        uint8_t *o;
        long lvl = 1;
        if (argc > 1 && !num(argv[1], 10, &lvl)) rc = badnum(argv[1]);
        else if ((r = nl_get(&hp, lvl, &o, &n))) rc = die(NULL, r);
        else {
            if (argc > 2) {
                if ((r = nl_write_hpfile(argv[2], o, n, hp.wmodel, hp.msg))) rc = die(NULL, r);
                else printf("%ld nibbles\n", n);
            } else
                print_hex(o, n);
            free(o);
        }
    } else if (!strcmp(cmd, "put")) {
        int raw = 0, k = 0;
        const char *a[8];
        for (int i = 1; i < argc && k < 8; i++) {
            if (!strcmp(argv[i], "--raw")) raw = 1;
            else a[k++] = argv[i];
        }
        uint8_t *o = NULL;
        struct stat st;
        if (!k) { fputs(usage, stderr); rc = 1; }
        else {
            if (!stat(a[0], &st))
                r = nl_read_hpfile(a[0], &o, &n, hp.msg);
            else
                r = (o = parse_hex(a[0], &n)) ? 0 : (snprintf(hp.msg, NL_MSGLEN, "bad hex nibbles"), NL_ERR);
            if (r) rc = die(NULL, r);
            else {
                double t = mono();
                long sent = n;
                r = raw ? nl_put(&hp, o, n) : nl_upload(&hp, o, n, 1, &sent);
                if (r) rc = die(NULL, r);
                else printf("ok, %ld nibbles, %ld sent, %.2f s\n", n, sent, mono() - t);
            }
            free(o);
        }
    } else if (!strcmp(cmd, "eval")) {
        if ((r = nl_eval(&hp, 600.0, NULL, 0, 0.3)) || (r = nl_depth(&hp, &v)))
            rc = die(NULL, r);
        else
            printf("ok, depth %ld\n", v);
    } else if (!strcmp(cmd, "tim")) {
        double ms;
        if ((r = nl_tim(&hp, 600.0, &ms)))
            rc = die(NULL, r);
        else
            printf("%.2f ms\n", ms);
    } else if (!strcmp(cmd, "install") || !strcmp(cmd, "update")) {
        uint8_t *lib;
        long port = cmd[0] == 'i' ? 2 : 7;
        if (argc < 2) { fputs(usage, stderr); rc = 1; }
        else if (argc > 2 && !num(argv[2], 10, &port)) rc = badnum(argv[2]);
        else if ((r = nl_read_hpfile(argv[1], &lib, &n, hp.msg))) rc = die(NULL, r);
        else {
            const char *how;
            r = cmd[0] == 'i' ? nl_install(&hp, lib, n, (int)port, 1) : nl_update(&hp, lib, n, (int)port, &how);
            if (r) rc = die(NULL, r);
            else puts(cmd[0] == 'i' ? "ok" : how);
            free(lib);
        }
    } else if (!strcmp(cmd, "purge")) {
        if (argc < 2) { fputs(usage, stderr); rc = 1; }
        else if (!num(argv[1], 0, &v)) rc = badnum(argv[1]);
        else if ((r = nl_purge(&hp, v))) rc = die(NULL, r);
        else puts("ok");
    } else if (!strcmp(cmd, "dump")) {
        const char *rom = NULL, *home = getenv("HOME"), *outf = NULL;
        char romdef[1024];
        const char *rest[8];
        int nr = 0, want_rom = 0;
        long a;
        if (argc < 3) { fputs(usage, stderr); return 1; }
        if (!num(argv[1], 16, &a)) return badnum(argv[1]);
        if (!num(argv[2], 0, &n) || n <= 0) return badnum(argv[2]);
        snprintf(romdef, sizeof romdef, "%s/Documents/emu48/rom/gxrom-r", home ? home : "");
        for (int i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "--rom")) {
                want_rom = 1;
                rom = i + 1 < argc ? argv[++i] : romdef;
            } else if (nr < 8)
                rest[nr++] = argv[i];
        }
        if (!want_rom && a < 0x80000) rom = romdef;
        if (nr) outf = rest[0];
        nl_dumpres_t d;
        if ((r = nl_dump(&hp, a, n, 120, &d))) return die(NULL, r);
        printf("%ld nibbles in %ld bytes (%.3f of raw); E->first %.3f s, E->last %.3f s, first->last %.3f s; %.0f nibbles/s\n",
               n, d.bytes, 2.0 * (double)d.bytes / (double)(n > 1 ? n : 1), d.t_first, d.t_total, d.t_stream,
               (double)n / d.t_total);
        if (outf) {
            FILE *f = fopen(outf, "wb");
            if (!f || fwrite(d.data, 1, (size_t)n, f) != (size_t)n || fclose(f)) {
                fprintf(stderr, "niblink: %s: write error\n", outf);
                rc = 1;
            }
        }
        FILE *rf = rom ? fopen(rom, "rb") : NULL;
        if (rf) {
            fseek(rf, 0, SEEK_END);
            long rl = ftell(rf);
            fseek(rf, 0, SEEK_SET);
            uint8_t *rb = malloc((size_t)rl + 1);
            if (rb && fread(rb, 1, (size_t)rl, rf) == (size_t)rl) {
                long bad = 0, first = -1;
                for (long i = 0; i < n; i++) {
                    long p = a + i;
                    int x = (p >> 1) < rl ? (rb[p >> 1] >> (4 * (p & 1))) & 15 : -1;
                    if (d.data[i] != x) {
                        if (!bad) first = i;
                        bad++;
                    }
                }
                if (!bad) puts("compare with ROM: all equal");
                else printf("compare with ROM: %ld differ, first at nibble %ld\n", bad, first);
            }
            free(rb);
            fclose(rf);
        }
        free(d.data);
    } else if (!strcmp(cmd, "quit")) {
        if ((r = nl_quit(&hp))) rc = die(NULL, r);
        else puts("ok");
    }
    nl_close(&hp);
    return rc;
}
