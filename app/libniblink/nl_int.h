/* nl_int.h: nl_hp.c internals for the other library files (not part of the API) */
#ifndef NL_INT_H
#define NL_INT_H
int nl__frame(nl_t *hp, char cmd, const uint8_t *nibs, size_t n);   /* any length */
int nl__status(nl_t *hp, double timeout);       /* K, NL_EHP for E + number */
int nl__data(nl_t *hp, long n, uint8_t *out);
int nl__guarded(int ng, long addr, long n);             /* touches I/O or the bank switcher (reads change them); ng: nl_model nguard */
int nl__read_guarded(int ng, int (*rd)(void *, long, long, uint8_t *), void *ctx, long addr, long n, uint8_t *out);   /* n nibbles + CRC */
/* n1 nibbles (even), then rest(first n1, ud) more, then the CRC over all; out holds cap */
int nl__datav(nl_t *hp, long n1, long (*rest)(const uint8_t *, void *), void *ud, uint8_t *out, long cap);
int nl__bau(int baud);                          /* BAU code of a rate */
#endif
