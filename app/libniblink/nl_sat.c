/* nl_sat.c: Saturn instruction decoder for the remote debugger: length, sasm-style text and the
 * class the stepper needs (what touches PC or RSTK). */
#include <stdio.h>
#include <string.h>
#include "niblink.h"

static const char *fld[16] = { "P", "WP", "XS", "X", "S", "M", "B", "W",
                               "P", "WP", "XS", "X", "S", "M", "B", "W" };
static const char *aat[16] = { "A=A+B", "B=B+C", "C=C+A", "D=D+C", "A=A+A", "B=B+B", "C=C+C", "D=D+D",
                               "B=B+A", "C=C+B", "A=A+C", "C=C+D", "A=A-1", "B=B-1", "C=C-1", "D=D-1" };
static const char *abt[16] = { "A=0", "B=0", "C=0", "D=0", "A=B", "B=C", "C=A", "D=C",
                               "B=A", "C=B", "A=C", "C=D", "ABEX", "BCEX", "ACEX", "CDEX" };
static const char *bat[16] = { "A=A-B", "B=B-C", "C=C-A", "D=D-C", "A=A+1", "B=B+1", "C=C+1", "D=D+1",
                               "B=B-A", "C=C-B", "A=A-C", "C=C-D", "A=B-A", "B=C-B", "C=A-C", "D=C-D" };
static const char *bbt[16] = { "ASL", "BSL", "CSL", "DSL", "ASR", "BSR", "CSR", "DSR",
                               "A=-A", "B=-B", "C=-C", "D=-D", "A=-A-1", "B=-B-1", "C=-C-1", "D=-D-1" };
static const char *teq[16] = { "?A=B", "?B=C", "?A=C", "?C=D", "?A#B", "?B#C", "?A#C", "?C#D",
                               "?A=0", "?B=0", "?C=0", "?D=0", "?A#0", "?B#0", "?C#0", "?D#0" };
static const char *tord[16] = { "?A>B", "?B>C", "?C>A", "?D>C", "?A<B", "?B<C", "?C<A", "?D<C",
                                "?A>=B", "?B>=C", "?C>=A", "?D>=C", "?A<=B", "?B<=C", "?C<=A", "?D<=C" };
static const char *logic[16] = { "A=A&B", "B=B&C", "C=C&A", "D=D&C", "B=B&A", "C=C&B", "A=A&C", "C=C&D",
                                 "A=A!B", "B=B!C", "C=C!A", "D=D!C", "B=B!A", "C=C!B", "A=A!C", "C=C!D" };
static const char *ptr13[16] = { "D0=A", "D1=A", "AD0EX", "AD1EX", "D0=C", "D1=C", "CD0EX", "CD1EX",
                                 "D0=AS", "D1=AS", "AD0XS", "AD1XS", "D0=CS", "D1=CS", "CD0XS", "CD1XS" };
static const char *dat[8] = { "DAT0=A", "DAT1=A", "A=DAT0", "A=DAT1", "DAT0=C", "DAT1=C", "C=DAT0", "C=DAT1" };

static unsigned long long val(const uint8_t *n, int k)   /* k nibbles, low first (up to 16) */
{
    unsigned long long v = 0;
    while (k--)
        v = v << 4 | n[k];
    return v;
}
static long sext(unsigned long v, int k)
{
    unsigned long m = 1UL << (4 * k - 1);
    return (long)(v ^ m) - (long)m;
}
static const char *fa(int a)            /* field code, F = A; 8-E select no nibble (Emu48 F_l = 0) */
{
    static const char *none[7] = { "#8", "#9", "#A", "#B", "#C", "#D", "#E" };
    return a == 15 ? "A" : a >= 8 ? none[a - 8] : fld[a];
}
static int rn(int t)                                      /* R register of 10/11/12 t */
{
    t &= 7;
    return t > 4 ? t - 4 : t;
}

#define TXT(...) snprintf(in->text, sizeof in->text, __VA_ARGS__)
#define ADR(x) ((unsigned long)(x) & 0xFFFFF)

/* a test: yy at k, length k + 2 */
static void test(nl_ins_t *in, unsigned long pc, const uint8_t *n, int k, const char *what)
{
    unsigned long yy = val(n + k, 2);
    in->len = k + 2;
    in->cls = NL_I_TEST;
    in->yy = k;
    if (yy == 0) {
        in->target = -1;
        TXT("%s, RTNYES", what);
    } else {
        in->target = (long)ADR(pc + k + sext(yy, 2));
        TXT("%s, GOYES %05lX", what, (unsigned long)in->target);
    }
}

int nl_sat_decode(const uint8_t *n, unsigned long pc, nl_ins_t *in)
{
    unsigned a = n[1], b = n[2], c = n[3];
    memset(in, 0, sizeof *in);
    in->target = -1;
    in->cls = NL_I_PLAIN;
    in->len = 2;
    switch (n[0]) {
    case 0x0:
        switch (a) {
        case 0x0: in->cls = NL_I_RET; in->cy = -1; in->xm = 1; TXT("RTNSXM"); break;
        case 0x1: in->cls = NL_I_RET; in->cy = -1; TXT("RTN"); break;
        case 0x2: in->cls = NL_I_RET; in->cy = 1; TXT("RTNSC"); break;
        case 0x3: in->cls = NL_I_RET; in->cy = 0; TXT("RTNCC"); break;
        case 0x4: TXT("SETHEX"); break;
        case 0x5: TXT("SETDEC"); break;
        case 0x6: in->cls = NL_I_RSTKC; TXT("RSTK=C"); break;
        case 0x7: in->cls = NL_I_CRSTK; TXT("C=RSTK"); break;
        case 0x8: TXT("CLRST"); break;
        case 0x9: TXT("C=ST"); break;
        case 0xA: TXT("ST=C"); break;
        case 0xB: TXT("CSTEX"); break;
        case 0xC: TXT("P=P+1"); break;
        case 0xD: TXT("P=P-1"); break;
        case 0xE: in->len = 4; TXT("%s\t%s", logic[c], fa(b)); break;
        case 0xF: in->cls = NL_I_RET; in->cy = -1; TXT("RTI"); break;
        }
        break;
    case 0x1:
        in->len = 3;
        switch (a) {
        case 0x0: TXT(b & 8 ? "R%d=C" : "R%d=A", rn(b)); break;
        case 0x1: TXT(b & 8 ? "C=R%d" : "A=R%d", rn(b)); break;
        case 0x2: TXT(b & 8 ? "CR%dEX" : "AR%dEX", rn(b)); break;
        case 0x3: TXT("%s", ptr13[b]); break;
        case 0x4: TXT("%s\t%s", dat[b & 7], b & 8 ? "B" : "A"); break;
        case 0x5:
            in->len = 4;
            if (b & 8)
                TXT("%s\t%u", dat[b & 7], c + 1);
            else
                TXT("%s\t%s", dat[b & 7], fa(c));
            break;
        case 0x6: TXT("D0=D0+\t%u", b + 1); break;
        case 0x7: TXT("D1=D1+\t%u", b + 1); break;
        case 0x8: TXT("D0=D0-\t%u", b + 1); break;
        case 0xC: TXT("D1=D1-\t%u", b + 1); break;
        case 0x9: case 0xA: case 0xB: case 0xD: case 0xE: case 0xF: {
            int k = (a & 3) == 1 ? 2 : (a & 3) == 2 ? 4 : 5;
            in->len = 2 + k;
            TXT("D%d=(%d)\t#%0*llX", a >= 0xD, k, k, val(n + 2, k));
            break;
        }
        }
        break;
    case 0x2:
        TXT("P=\t%u", a);
        break;
    case 0x3: {
        int k = (int)a + 1;
        in->len = 2 + k;
        TXT("LC(%d)\t#%0*llX", k, k & 31, k <= 15 ? val(n + 2, k) : 0);   /* (k <= 16) */
        if (k == 16) {
            char h[17];
            for (int i = 0; i < 16; i++)
                h[i] = "0123456789ABCDEF"[n[17 - i]];
            h[16] = 0;
            TXT("LC(16)\t#%s", h);
        }
        break;
    }
    case 0x4:
    case 0x5: {
        unsigned long off = val(n + 1, 2);
        int c1 = n[0] == 4;
        in->len = 3;
        in->cls = NL_I_JUMPC;
        in->cy = c1;
        if (off == 0) {
            in->target = -1;
            TXT(c1 ? "RTNC" : "RTNNC");
        } else {
            in->target = (long)ADR(pc + 1 + sext(off, 2));
            TXT("%s\t%05lX", c1 ? "GOC" : "GONC", (unsigned long)in->target);
        }
        break;
    }
    case 0x6:
        in->len = 4;
        in->cls = NL_I_JUMP;
        in->target = (long)ADR(pc + 1 + sext(val(n + 1, 3), 3));
        TXT("GOTO\t%05lX", (unsigned long)in->target);
        break;
    case 0x7:
        in->len = 4;
        in->cls = NL_I_CALL;
        in->target = (long)ADR(pc + 4 + sext(val(n + 1, 3), 3));
        TXT("GOSUB\t%05lX", (unsigned long)in->target);
        break;
    case 0x8:
        switch (a) {
        case 0x0:
            in->len = 3;
            switch (b) {
            case 0x0: TXT("OUT=CS"); break;
            case 0x1: TXT("OUT=C"); break;
            case 0x2: in->in = 1; TXT("A=IN"); break;
            case 0x3: in->in = 2; TXT("C=IN"); break;
            case 0x4: TXT("UNCNFG"); break;
            case 0x5: TXT("CONFIG"); break;
            case 0x6: TXT("C=ID"); break;
            case 0x7: TXT("SHUTDN"); break;
            case 0x8:
                in->len = 4;
                switch (c) {
                case 0x0: TXT("INTON"); break;
                case 0x1: in->len = 5; TXT("RSI"); break;
                case 0x2: {
                    int k = n[4] + 1;
                    in->len = 5 + k;
                    if (k <= 15)
                        TXT("LA(%d)\t#%0*llX", k, k, val(n + 5, k));
                    else
                        TXT("LA(16)");
                    break;
                }
                case 0x3: TXT("BUSCB"); break;
                case 0x4: in->len = 5; TXT("ABIT=0\t%u", n[4]); break;
                case 0x5: in->len = 5; TXT("ABIT=1\t%u", n[4]); break;
                case 0x8: in->len = 5; TXT("CBIT=0\t%u", n[4]); break;
                case 0x9: in->len = 5; TXT("CBIT=1\t%u", n[4]); break;
                case 0x6: case 0x7: case 0xA: case 0xB: {
                    char w[16];
                    snprintf(w, sizeof w, "?%cBIT=%d\t%u", c < 8 ? 'A' : 'C', c & 1, n[4]);
                    test(in, pc, n, 5, w);
                    break;
                }
                case 0xC: in->cls = NL_I_PCIND; in->reg = 0; TXT("PC=(A)"); break;
                case 0xD: TXT("BUSCD"); break;
                case 0xE: in->cls = NL_I_PCIND; in->reg = 2; TXT("PC=(C)"); break;
                case 0xF: TXT("INTOFF"); break;
                }
                break;
            case 0x9: TXT("C+P+1"); break;
            case 0xA: TXT("RESET"); break;
            case 0xB: TXT("BUSCC"); break;
            case 0xC: in->len = 4; TXT("C=P\t%u", c); break;
            case 0xD: in->len = 4; TXT("P=C\t%u", c); break;
            case 0xE: TXT("SREQ?"); break;
            case 0xF: in->len = 4; TXT("CPEX\t%u", c); break;
            }
            break;
        case 0x1:
            in->len = 3;
            if (b < 8) {
                TXT("%c%s", "ABCD"[b & 3], b < 4 ? "SLC" : "SRC");
            } else if (b == 0x8) {
                in->len = 6;
                TXT("%c=%c%cCON\t%s,%u", "ABCD"[n[4] & 3], "ABCD"[n[4] & 3], n[4] & 8 ? '-' : '+',
                    fa(c), n[5] + 1);
            } else if (b == 0x9) {
                in->len = 5;
                TXT("%cSRB.F\t%s", "ABCD"[n[4] & 3], fa(c));
            } else if (b == 0xA) {
                int s = n[4], r = n[5];
                in->len = 6;
                if (s == 0)
                    TXT("R%d=%c.F\t%s", rn(r), r & 8 ? 'C' : 'A', fa(c));
                else if (s == 1)
                    TXT("%c=R%d.F\t%s", r & 8 ? 'C' : 'A', rn(r), fa(c));
                else
                    TXT("%cR%dEX.F\t%s", r & 8 ? 'C' : 'A', rn(r), fa(c));
            } else if (b == 0xB) {
                in->len = 4;
                in->reg = c & 1 ? 2 : 0;
                switch (c) {
                case 0x2: case 0x3: in->cls = NL_I_PCR; TXT("PC=%c", c & 1 ? 'C' : 'A'); break;
                case 0x4: case 0x5: in->cls = NL_I_RPC; TXT("%c=PC", c & 1 ? 'C' : 'A'); break;
                case 0x6: case 0x7: in->cls = NL_I_PCEX; TXT("%cPCEX", c & 1 ? 'C' : 'A'); break;
                default: in->cls = NL_I_BAD; TXT("?81B%X", c); break;
                }
            } else {
                TXT("%cSRB", "ABCD"[b & 3]);
            }
            break;
        case 0x2:
            in->len = 3;
            if (b == 1) TXT("XM=0");
            else if (b == 2) TXT("SB=0");
            else if (b == 4) TXT("SR=0");
            else if (b == 8) TXT("MP=0");
            else if (b == 15) TXT("CLRHST");
            else TXT("HS=0\t%u", b);
            break;
        case 0x3: {
            char w[16];
            if (b == 1 || b == 2 || b == 4 || b == 8)
                snprintf(w, sizeof w, "?%s=0", b == 1 ? "XM" : b == 2 ? "SB" : b == 4 ? "SR" : "MP");
            else
                snprintf(w, sizeof w, "?HS=0\t%u", b);
            test(in, pc, n, 3, w);
            break;
        }
        case 0x4: in->len = 3; TXT("ST=0\t%u", b); break;
        case 0x5: in->len = 3; TXT("ST=1\t%u", b); break;
        case 0x6: case 0x7: case 0x8: case 0x9: {
            char w[16];
            if (a == 6) snprintf(w, sizeof w, "?ST=0\t%u", b);
            if (a == 7) snprintf(w, sizeof w, "?ST=1\t%u", b);
            if (a == 8) snprintf(w, sizeof w, "?P#\t%u", b);
            if (a == 9) snprintf(w, sizeof w, "?P=\t%u", b);
            test(in, pc, n, 3, w);
            break;
        }
        case 0xA: case 0xB: {
            char w[16];
            snprintf(w, sizeof w, "%s\tA", a == 0xA ? teq[b] : tord[b]);
            test(in, pc, n, 3, w);
            break;
        }
        case 0xC: case 0xE:
            in->len = 6;
            in->cls = a == 0xC ? NL_I_JUMP : NL_I_CALL;
            in->target = (long)ADR(pc + (a == 0xC ? 2 : 6) + sext(val(n + 2, 4), 4));
            TXT("%s\t%05lX", a == 0xC ? "GOLONG" : "GOSUBL", (unsigned long)in->target);
            break;
        case 0xD: case 0xF:
            in->len = 7;
            in->cls = a == 0xD ? NL_I_JUMP : NL_I_CALL;
            in->target = (long)val(n + 2, 5);
            TXT("%s\t%05lX", a == 0xD ? "GOVLNG" : "GOSBVL", (unsigned long)in->target);
            break;
        }
        break;
    case 0x9: {
        char w[16];
        snprintf(w, sizeof w, "%s\t%s", a < 8 ? teq[b] : tord[b], fld[a]);
        test(in, pc, n, 3, w);
        break;
    }
    case 0xA:
        in->len = 3;
        TXT("%s\t%s", a < 8 ? aat[b] : abt[b], fld[a]);
        break;
    case 0xB:
        in->len = 3;
        TXT("%s\t%s", a < 8 ? bat[b] : bbt[b], fld[a]);
        break;
    case 0xC: TXT("%s\tA", aat[a]); break;
    case 0xD: TXT("%s\tA", abt[a]); break;
    case 0xE: TXT("%s\tA", bat[a]); break;
    case 0xF: TXT("%s\tA", bbt[a]); break;
    }
    return in->len;
}
