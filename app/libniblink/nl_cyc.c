/* nl_cyc.c: Saturn instruction cycle counts of the HP48GX for the remote debugger. Port of the
 * measured GX table (Jazz cycles.a): units of 0.25 cycle, even/odd PC and address effects included.
 * Unknown (unmeasured) opcodes give 0. */
#include "niblink.h"

/* field selector cost: 2*(size-1) with WP = 2*P; ma: code F (= A field) is allowed (cost 8) */
static int fcost(int f, int p, int ma)
{
    if (ma && f == 15)
        return 8;
    switch (f & 7) {
    case 1: return 2 * p;                       /* WP */
    case 3: return 4;                           /* X */
    case 5: return 22;                          /* M */
    case 6: return 2;                           /* B */
    case 7: return 30;                          /* W */
    default: return 0;                          /* P, XS, S */
    }
}

/* field selector -> nibble count - 1 for the DATn=r/r=DATn forms */
static int fnib(int f, int p)
{
    switch (f & 7) {
    case 1: return p;
    case 3: return 2;
    case 5: return 11;
    case 6: return 1;
    case 7: return 15;
    default: return 0;
    }
}

/* d0, d1 = the address registers, only their parity matters for DATn accesses */
int nl_sat_cycles(const uint8_t *n, unsigned long pc, int p, unsigned long a, unsigned long c,
                  unsigned long d0, unsigned long d1, int taken)
{
    int o = pc & 1, g = taken ? 20 : 0, t, r;

    p &= 15;
    switch (n[0]) {
    case 0x0:
        if (n[1] < 4 || n[1] == 15) return 30;
        if (n[1] < 6) return 11 + o;
        if (n[1] < 8) return 21 + o;
        if (n[1] < 12) return 15 + o;
        if (n[1] < 14) return 11 + o;
        return 21 + o + fcost(n[2], p, 1);      /* r=r&s, r=r!s */
    case 0x1:
        t = n[2];
        if (n[1] < 3) return 44 + 5 * o;
        if (n[1] == 3) return (t & 8 ? 20 : 22) + 5 * o;
        if (n[1] == 4) {                        /* DATn=r, r=DATn in A and B */
            int odd = ((t & 1 ? d1 : d0) & 1);
            if (t & 8)
                return (t & 2 ? 54 : odd ? 66 : 46) + 6 * o;
            return (t & 2 ? odd ? 72 : 66 : 71) + 6 * o;
        }
        if (n[1] == 5) {                        /* DATn=r, r=DATn with field or count */
            int nn = t & 8 ? n[3] : fnib(n[3], p), odd = ((t & 1 ? d1 : d0) & 1);
            r = 65 + o + 5 * nn;
            if (t & 2)
                return nn & 1 ? r + 3 : r + (odd ? 6 : 0);
            return nn & 1 ? r - 5 + (odd ? 20 : 0) : r + 5;
        }
        switch (n[1]) {
        case 0xB: case 0xF: return 32 + 6 * o;  /* D0=(5), D1=(5) */
        case 0xA: case 0xE: return 30;          /* D0=(4), D1=(4) */
        case 0x9: case 0xD: return 20;          /* D0=(2), D1=(2) */
        default: return 20 + 5 * o;             /* D0=D0+ .. D1=D1- */
        }
    case 0x2: return 10;
    case 0x3:                                   /* LC: n[1]+1 nibbles */
        r = 15 + 5 * n[1];
        return n[1] & 1 ? r : r - 3 + 6 * o;
    case 0x4: case 0x5: return 12 + 6 * o + g;
    case 0x6: return 40;
    case 0x7: return 41 + o;
    case 0x8:
        switch (n[1]) {
        case 0x0:
            switch (n[2]) {
            case 0x0: return 14 + 5 * o;
            case 0x1: return 18 + 5 * o;
            case 0x5: case 0x6: return 34 + 6 * o;
            case 0x8:
                switch (n[3]) {
                case 0x0: case 0xF: return 21 + o;
                case 0x1: return 23 + 7 * o;
                case 0x2:                       /* LA: n[4]+1 nibbles */
                    r = 30 + 5 * n[4];
                    return n[4] & 1 ? r - 3 + 6 * o : r;
                case 0x4: case 0x5: case 0x8: case 0x9: return 24 + 5 * o;
                case 0x6: case 0x7: case 0xA: case 0xB: return 36 + 5 * o + g;
                case 0xC: return 82 + (a & 1 ? 7 : 0);  /* PC=(A) */
                case 0xE: return 82 + (c & 1 ? 7 : 0);  /* PC=(C) */
                default: return 0;              /* BUSCB, BUSCD */
                }
            case 0x9: return 22 + 5 * o;
            case 0xC: case 0xD: case 0xF: return 23 + o;
            case 0xE: return 26 + 6 * o;
            default: return 0;                  /* A=IN, C=IN, UNCNFG, SHUTDN, RESET, BUSCC */
            }
        case 0x1:
            t = n[2];
            if (t < 8) return 48 + 5 * o;
            if (t == 8) {                       /* r=r+CON, r=r-CON: single nibble fields are slower */
                int f = n[3] & 7;
                if (f == 0 || f == 2 || f == 4 || (f == 1 && p == 0)) return 61 + o;
                return 29 + o + fcost(n[3], p, 1);
            }
            if (t == 9) return 26 + 5 * o + fcost(n[3], p, 1);
            if (t == 10) return 31 + o + fcost(n[3], p, 1);
            if (t == 11) return (n[3] & 2 ? 49 : 29) + o;
            return 46 + 5 * o;
        case 0x2: return 12 + 6 * o;
        case 0x3: case 0x8: case 0x9: return 24 + 5 * o + g;
        case 0x4: case 0x5: return 14 + 5 * o;
        case 0x6: case 0x7: return 26 + 5 * o + g;
        case 0xA: case 0xB: return 34 + 5 * o + g;
        case 0xC: return 50;
        case 0xD: return 52 + 6 * o;
        case 0xE: return 51 + o;
        default: return 53 + 7 * o;
        }
    case 0x9:                                   /* 9 a t yy: field a (a >= 8: the ordering tests) */
        return 26 + 5 * o + fcost(n[1], p, 0) + g;
    case 0xA: return 14 + 5 * o + fcost(n[1], p, 0);
    case 0xB:                                   /* B a t: a >= 8 with t < 8 are the shifts rSL/rSR */
        return (n[1] & 8 && n[2] < 8 ? 16 : 14) + 5 * o + fcost(n[1], p, 0);
    case 0xF: if (n[1] < 8) return 21 + o;      /* rSL, rSR */
        /* fall through */
    default: return 19 + o;                     /* C, D, E, F: A field */
    }
}
