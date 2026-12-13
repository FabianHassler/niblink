/* objview.h: an HP object (nibbles) -> a preview: text and/or a bitmap; hex as a separate view.
 * Input: one nibble per byte (0-15), low nibble first, as in memory. Never reads past n; a short or
 * garbage object gives a view with "... (truncated)". Text is capped (OV_MAXLINES lines). */
#ifndef OBJVIEW_H
#define OBJVIEW_H

enum { OV_TEXT, OV_GROB };
#define OV_MAXLINES 2000

typedef struct objview {
    int kind;            /* OV_TEXT, or OV_GROB (text holds a caption then) */
    char title[96];      /* "Real", "String, 3 lines", "Grob 131 x 64", "List, 5 objects" */
    char *text;          /* UTF-8, lines separated by \n, malloc'ed ("" if none) */
    int w, h;            /* OV_GROB */
    unsigned char *pix;  /* OV_GROB: w*h bytes, 1 = dark */
} objview_t;

int ov_decode(const unsigned char *nibs, long n, objview_t *v);   /* 0 ok, -1 out of memory */
char *ov_hex(const unsigned char *nibs, long n);                   /* malloc'ed dump, NULL: no memory */
void ov_free(objview_t *v);

/* The composite walker (list, program, algebraic, unit): calls f for every element of the object
 * at nibs[0..n) (elements start at nibble 5, SEMI ends). pos/size in nibbles, prolog = the
 * element's prolog or 0 for a 5-nibble pointer (ptr = its address). f returns nonzero to stop.
 * Returns the element count; *trunc = 1 if the data ended before the SEMI. A decompiler plugs in here. */
typedef int (*ov_elem_fn)(void *ud, long pos, long size, unsigned prolog, unsigned long ptr);
long ov_walk(const unsigned char *nibs, long n, ov_elem_fn f, void *ud, int *trunc);

/* the one-line value of a simple object (real, complex, long real/complex, bint, binary, char,
 * string, name, ROMPTR) at nibs[0..n); 0 if not simple or incomplete */
int ov_short(const unsigned char *nibs, long n, char *out, int cap);

/* RPL as the inner loop sees it (debugger memory views). name(ud, a): an entry name or NULL.
 * ov_rpl_token: the token at nibs[i..n): a composite's prolog alone (:: { SYMBOL UNIT, *nest = 1),
 * ";" (*nest = -1), TAG name, a simple value in SysRPL form (% 1, C% 1 2, $ "a", ID X), "CODE 40" for other sized objects, an entry name or
 * PTR xxxxx; returns its nibbles (may run past n when cut), 0 when fewer than 5 are left.
 * ov_rpl_line: one object flattened ("{ % 1 ID X }", ":: DUP ..."), cut at cap; 0 nothing there. */
typedef const char *(*ov_name_fn)(void *ud, unsigned long a);
long ov_rpl_token(const unsigned char *nibs, long n, long i, ov_name_fn name, void *ud, char *out, int cap,
                  int *nest);
int ov_rpl_line(const unsigned char *nibs, long n, ov_name_fn name, void *ud, char *out, int cap);

#endif
