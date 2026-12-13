/* hpchar.h: HP48 character set <-> UTF-8 (malloc'ed results). */
#ifndef HPCHAR_H
#define HPCHAR_H
char *hp_to_utf8(const unsigned char *s, long n);
unsigned char *utf8_to_hp(const char *s, long *n);
/* ASCII transfer files (%%HP: T(t)...): HP characters <-> the file's bytes, as the ROM's Kermit does
 * (KVIS/KINVIS, table at #30059): t >= 1 LF <-> CR LF; t >= 2 \ <-> \\ and 128-159 as \ + two
 * characters; t = 3 also 160-255 (a two-character name or \ddd). malloc'ed, *n its length. */
unsigned char *hp_to_kermit(const unsigned char *s, long n, int t, long *outn);
unsigned char *kermit_to_hp(const unsigned char *s, long n, int t, long *outn);
/* the ROM's two-character names (\pi \GS \<= ...): name -> HP character (-1 none), character ->
   name (0 none) */
int hp_from_code(const char *m);
int hp_code(unsigned char c, char *m);
#endif
