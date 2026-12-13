/* help.h: the in-program help text (help.c), in sections. */
#ifndef HELP_H
#define HELP_H

/* the sections, in the order of the contents column; F1 names them */
enum { HS_START, HS_MODELS, HS_PC, HS_HPDIR, HS_STACK, HS_PREVIEW, HS_TEXT, HS_BACKUP, HS_CAPTURE, HS_DEBUG,
       HS_SETTINGS, HS_SELECT, HS_MENUS, HS_CANCEL, HS_ERRORS, HS_HOW, HS_CREDITS, HS_KEYS, HS_N };

typedef struct {
    const char *title;
    const char *text;   /* paragraphs, each ending in \n (no hand wrapping: the window wraps);
                           HS_KEYS: none, the shortcut table is drawn instead */
} help_sec_t;

extern const help_sec_t help_secs[HS_N];
#endif
