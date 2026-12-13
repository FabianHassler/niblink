/* theme.h: Light / Dark / Auto. Dark = Nuklear's default style (unchanged), Light = an own table.
 * The app's own colors are roles: pal[C_...] holds the current theme's value. The HP's LCD and
 * the drawn HP keys keep their colors in both themes. */
#ifndef THEME_H
#define THEME_H
#include "nkcfg.h"

enum {
    C_TEXT,     /* normal text where a color is given */
    C_DIM,      /* secondary text (types, hints) */
    C_HIDDEN,   /* hidden entries, read-only fields */
    C_FAINT,    /* least important (empty notes) */
    C_OK,       /* connected, awake */
    C_WARN,     /* asleep, working */
    C_ERR,      /* not connected */
    C_ERRTEXT,  /* error messages, breakpoints, differences */
    C_NOTE,     /* warnings in dialogs, backup names */
    C_PORT,     /* port folders and objects */
    C_LINK,     /* headings, names (help, debugger) */
    C_LINKDIM,  /* the debugger's secondary names */
    C_CHG,      /* debugger: changed since the last view */
    C_CUR,      /* debugger: the current line's text */
    C_CURBG,    /* debugger: the current line's background */
    C_BOX,      /* debugger: a filled box */
    C_BG,       /* behind the windows */
    C_N
};
enum { TH_AUTO, TH_LIGHT, TH_DARK };

extern struct nk_color pal[C_N];
extern int theme_is_dark;

/* the theme for mode (TH_AUTO: the system's, SDL_GetSystemTheme): fills pal, returns dark 0/1 */
int theme_set(int mode);
/* the current theme's Nuklear style on ctx (the font stays) */
void theme_style(struct nk_context *ctx);
/* nk_widget_disable_begin/end; light: gray text on the normal face (Nuklear's factor darkens) */
void theme_disable(struct nk_context *ctx, int on);

#endif
