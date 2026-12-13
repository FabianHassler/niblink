/* dbgtext.h: the debugger's text lines, pure (no Nuklear, no worker lock). Entry names: the shared
 * table syms (gui.c). Each line function writes at most n bytes to o. */
#ifndef DBGTEXT_H
#define DBGTEXT_H
#include <stddef.h>
#include <stdint.h>
#include "worker.h"

extern nl_syms_t syms;

long bp_parse(const char *t);
/* a stack level's name: the entry name of a pointer to ROM code (a secondary, a code object, a
   primitive); NULL for data (a ROM bint or real shows its value, not MEMERR or %9) */
const char *dbg_obname(unsigned long p, const uint8_t *so);
int bp_cnttext(long stop, long hit, char *o, size_t n);
void bp_text(unsigned long a, char *o, size_t n);
extern const char *dbg_regname[16];
uint64_t dbg_regval(const nl_regs_t *g, int i, int *nib);
void dbg_hex(const uint8_t *n, int k, char *o);
const char *dbg_name(void *ud, unsigned long a);
const char *nk_desc(int nk, int noin, const char **tag);

void dbg_labline(const char *nm, char *o, size_t n);
void dbg_nameoff(const char *nm, unsigned long off, char *o, size_t n);
void dbg_mnem(const nl_ins_t *in, char *o, size_t n);
void dbg_codeline(int cur, int isbp, unsigned long a, const char *hx, const char *mn, char *o, size_t n);
void dbg_prevline(unsigned long a, const char *hx, const char *mn, const char *nm, unsigned long off, char *o, size_t n);
void dbg_streamline(int cur, unsigned long a, const char *tag, int depth, const char *tok, char *o, size_t n);
void dbg_cycline(long long last, long long total, int part, char *o, size_t n);
void dbg_rsline(int i, unsigned long a, char *o, size_t n);
void dbg_framline(int fr, unsigned long prot, char *o, size_t n);
void dbg_lamline(const wdbg_t *v, int i, int n2, char *o, size_t n);
/* LAMS entries of the debuggee's own frames (before the frame at env0); *hid: frames not shown */
int dbg_lams_mine(const wdbg_t *v, int *hid);
void dbg_loopline(int i, unsigned long idx, unsigned long stop, unsigned long prot, char *o, size_t n);

#endif
