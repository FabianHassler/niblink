/* dbgtext.c: the debugger's text, pure (no Nuklear, no worker lock): the window draws it, a text
 * front end can print the same lines. Entry names come from the shared table syms (gui.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "worker.h"
#include "objview.h"
#include "dbgtext.h"

const char *dbg_obname(unsigned long p, const uint8_t *so)
{
    unsigned long pro = 0;
    for (int k = 0; k < 5; k++)
        pro |= (unsigned long)(so[k] & 15) << 4 * k;
    if (pro != 0x02D9D && pro != 0x02DCC && pro != ((p + 5) & 0xFFFFF))
        return NULL;
    return nl_syms_name(&syms, p);
}

/* "Break at": 1-5 hex digits, ROMPTR lib cmd (hex) or XLIB lib cmd (decimal), an entry name
   (entries.txt, own names first), a User RPL command (its entry xNAME); -1: none of these (maybe a
   library command's name: DBG_FIND on the HP) */
long bp_parse(const char *t)
{
    char *e, x[48];
    unsigned long l, c;
    while (*t == ' ' || *t == '=' || *t == '#')
        t++;
    long a = strtol(t, &e, 16);
    if (*t && !*e && e - t <= 5)
        return a;
    int hex = !strncasecmp(t, "ROMPTR ", 7);
    if (hex || !strncasecmp(t, "XLIB ", 5)) {
        l = strtoul(t + (hex ? 7 : 5), &e, hex ? 16 : 10);
        c = strtoul(e, &e, hex ? 16 : 10);
        while (*e == ' ')
            e++;
        return !*e && l < 0x1000 && c < 0x1000 ? (long)(WDBG_ROMP | l << 12 | c) : -1;
    }
    if ((a = nl_syms_addr(&syms, t)) >= 0)
        return a;
    snprintf(x, sizeof x, "x%s", t);
    return nl_syms_addr(&syms, x);
}

/* quarter cycles as cycles: 7, 7.25, 7.5, 7.75 */
static void cyc_fmt(long long q, char *o, size_t n)
{
    static const char *fr[4] = { "", ".25", ".5", ".75" };
    snprintf(o, n, "%lld%s", q / 4, fr[q & 3]);
}

/* " (3 hits)", " (0 of 5)", " (3 hits, stops from hit 2)": a breakpoint's count in the list (*N:
   the first N-1 hits pass, every later one stops); none while both are unused */
int bp_cnttext(long stop, long hit, char *o, size_t n)
{
    int k = stop > 1 && !hit ? snprintf(o, n, " (0 of %ld)", stop) :
            stop > 1 ? snprintf(o, n, " (%ld hit%s, stops from hit %ld)", hit, hit == 1 ? "" : "s", stop) :
            hit ? snprintf(o, n, " (%ld hit%s)", hit, hit == 1 ? "" : "s") : 0;
    return k < 0 ? 0 : k >= (int)n ? (int)n - 1 : k;
}

/* a breakpoint's text: ROMPTR lib cmd, or the address and its entry name */
void bp_text(unsigned long a, char *o, size_t n)
{
    const char *nm = a & WDBG_ROMP ? NULL : nl_syms_name(&syms, a);
    if (a & WDBG_ROMP)
        snprintf(o, n, "ROMPTR %03lX %03lX", a >> 12 & 0xFFF, a & 0xFFF);
    else
        snprintf(o, n, "%05lX%s%s", a, nm ? " " : "", nm ? nm : "");
}

const char *dbg_regname[16] = { "A", "B", "C", "D", "R0", "R1", "R2", "R3", "R4",
                                     "D0", "D1", "PC", "P", "ST", "CY", "MODE" };
uint64_t dbg_regval(const nl_regs_t *g, int i, int *nib)
{
    *nib = 16;
    switch (i) {
    case 0: return g->a;
    case 1: return g->b;
    case 2: return g->c;
    case 3: return g->d;
    case 4: case 5: case 6: case 7: case 8: return g->r[i - 4];
    case 9: *nib = 5; return g->d0;
    case 10: *nib = 5; return g->d1;
    case 11: *nib = 5; return g->pc;
    case 12: *nib = 1; return (uint64_t)g->p;
    case 13: *nib = 4; return g->st;
    case 14: *nib = 1; return (uint64_t)g->cy;
    default: *nib = 1; return (uint64_t)g->dec;
    }
}

void dbg_hex(const uint8_t *n, int k, char *o)
{
    for (int i = 0; i < k; i++)
        o[i] = "0123456789ABCDEF"[n[i] & 15];
    o[k] = 0;
}

const char *dbg_name(void *ud, unsigned long a)
{
    (void)ud;
    return nl_syms_name(&syms, a);
}

/* the next object's kind (worker: nl_dbg_rpl_kind): a line for the Code pane and a short tag */
const char *nk_desc(int nk, int noin, const char **tag)
{
    *tag = nk == NL_NK_RPL ? "RPL" : nk == NL_NK_CODE || nk == NL_NK_PRIM ? "ML" : "";
    switch (nk) {
    case NL_NK_RPL:  return noin ? "next: an RPL program (IN? on: Into runs it as a whole)"
                                 : "next: an RPL program: Into enters it";
    case NL_NK_CODE: return "next: a code object (machine code): Into runs it, ML steps its instructions";
    case NL_NK_PRIM: return "next: machine code: Into runs it, ML steps its instructions";
    case NL_NK_DATA: return "next: data: pushed on the stack";
    case NL_NK_ID:   return "next: a name: Into enters its program, if it holds one";
    case NL_NK_LAM:  return "next: a local variable: recalled";
    case NL_NK_ROMP: return "next: a library command: Into enters it, if it is a program";
    case NL_NK_FPTR: return noin ? "next: a flash command (FLASHPTR): IN? on: Into runs it as a whole"
                                 : "next: a flash command (FLASHPTR): Into enters it, if it is a program";
    case NL_NK_EVAL: return "next: evaluates another object: Into follows it";
    case NL_NK_SEMI: return "next: the end of this program: back to the caller";
    }
    return NULL;
}

/* "         NAME:" above a line that has an entry label */
void dbg_labline(const char *nm, char *o, size_t n)
{
    snprintf(o, n, "         %s:", nm);
}

/* "NAME+OFF" (just NAME at 0) */
void dbg_nameoff(const char *nm, unsigned long off, char *o, size_t n)
{
    snprintf(o, n, off ? "%s+%lX" : "%s", nm, off);
}

/* the mnemonic of a decoded instruction: the opcode padded to 7, then its operands */
void dbg_mnem(const nl_ins_t *in, char *o, size_t n)
{
    const char *tab = strchr(in->text, '\t');
    if (tab)
        snprintf(o, n, "%-7.*s %s", (int)(tab - in->text), in->text, tab + 1);
    else
        snprintf(o, n, "%s", in->text);
}

/* the Code pane's ML line: ">" at the current one, "*" at a breakpoint, address, hex, mnemonic */
void dbg_codeline(int cur, int isbp, unsigned long a, const char *hx, const char *mn, char *o, size_t n)
{
    snprintf(o, n, "%s%s%05lX  %-11s %s", cur ? ">" : " ", isbp ? "*" : " ", a, hx, mn);
}

/* an instruction executed before, gray: its line when listed (hx, mn), else the name+offset, else the address */
void dbg_prevline(unsigned long a, const char *hx, const char *mn, const char *nm, unsigned long off, char *o, size_t n)
{
    if (hx)
        snprintf(o, n, "  %05lX  %-11s %s", a, hx, mn);
    else if (nm && off)
        snprintf(o, n, "  %05lX  %s+%lX", a, nm, off);
    else
        snprintf(o, n, "  %05lX", a);
}

/* an RPL stream line: the address, (cur 2, the Code pane: a column for the line's kind, tag) and the
   token indented by its nesting */
void dbg_streamline(int cur, unsigned long a, const char *tag, int depth, const char *tok, char *o, size_t n)
{
    int ind = 2 * (depth < 12 ? depth : 12);
    if (cur == 2)
        snprintf(o, n, "%05lX %-3s %*s%s", a, tag, ind, "", tok);
    else
        snprintf(o, n, "%05lX  %*s%s", a, ind, "", tok);
}

/* the Cycles line: the last operation's and the total (part: the total is a lower bound) */
void dbg_cycline(long long last, long long total, int part, char *o, size_t n)
{
    char c1[24], c2[24];
    cyc_fmt(last, c1, sizeof c1);
    cyc_fmt(total, c2, sizeof c2);
    snprintf(o, n, "Cycles %s  total %s%s", c1, part ? ">=" : "", c2);
}

/* RPL return stack level i (1 based): the address and its name+offset */
void dbg_rsline(int i, unsigned long a, char *o, size_t n)
{
    unsigned long off = 0;
    const char *nm = nl_syms_near(&syms, a, 0x400, &off);
    char nmo[96] = "";
    if (nm)
        dbg_nameoff(nm, off, nmo, sizeof nmo);
    snprintf(o, n, "%d: %05lX  %s", i, a, nmo);
}

/* LAMS: "frame 1  (protection 3)" */
void dbg_framline(int fr, unsigned long prot, char *o, size_t n)
{
    snprintf(o, n, "frame %d  (protection %lX)", fr, prot);
}

/* LAMS: "2: NAME = value" of the lam at v->lam[i] (the names and values flattened as RPL) */
void dbg_lamline(const wdbg_t *v, int i, int n2, char *o, size_t n)
{
    char nm[64], val[160];
    if (!ov_rpl_line(v->lam[i].nm, 24, dbg_name, NULL, nm, sizeof nm))
        snprintf(nm, sizeof nm, "%05lX", v->lam[i].name);
    const char *sym = nl_syms_name(&syms, v->lam[i].ob);
    if (sym)
        snprintf(val, sizeof val, "%s", sym);
    else if (v->lam[i].ob < 0x200 ||
             !ov_rpl_line(v->lam[i].val, WDBG_SO, dbg_name, NULL, val, sizeof val))
        snprintf(val, sizeof val, "%05lX", v->lam[i].ob);
    snprintf(o, n, "%d: %s = %s", n2, strncmp(nm, "LAM ", 4) ? nm : nm + 4, val);
}

/* LOOPS: index, stop, protection */
void dbg_loopline(int i, unsigned long idx, unsigned long stop, unsigned long prot, char *o, size_t n)
{
    snprintf(o, n, "%d: %5lu  %5lu   (%lX)", i, idx, stop, prot);
}

int dbg_lams_mine(const wdbg_t *v, int *hid)
{
    int mine = v->nlam, fr = -1;
    *hid = 0;
    for (int i = 0; i < v->nlam; i++)
        if (v->env0 && v->lam[i].fa == v->env0 && mine == v->nlam)
            mine = i;
    for (int i = mine; i < v->nlam; i++)
        if (v->lam[i].frame != fr)
            fr = v->lam[i].frame, (*hid)++;
    return mine;
}
