/* theme.c: the two palettes, Nuklear's style for the light theme, disabled widgets in light */
#include <SDL3/SDL.h>
#include "theme.h"

struct nk_color pal[C_N];
int theme_is_dark = 1;

static const struct nk_color dark[C_N] = {
    [C_TEXT] = {200, 200, 200, 255}, [C_DIM] = {150, 150, 150, 255}, [C_HIDDEN] = {130, 130, 130, 255},
    [C_FAINT] = {110, 110, 110, 255}, [C_OK] = {60, 200, 80, 255}, [C_WARN] = {240, 160, 40, 255},
    [C_ERR] = {220, 60, 50, 255}, [C_ERRTEXT] = {240, 110, 100, 255}, [C_NOTE] = {230, 170, 90, 255},
    [C_PORT] = {120, 180, 230, 255}, [C_LINK] = {120, 170, 255, 255}, [C_LINKDIM] = {80, 105, 150, 255},
    [C_CHG] = {255, 125, 105, 255}, [C_CUR] = {255, 210, 90, 255}, [C_CURBG] = {70, 62, 36, 255},
    [C_BOX] = {62, 62, 70, 255}, [C_BG] = {40, 40, 40, 255},
};
static const struct nk_color light[C_N] = {
    [C_TEXT] = {40, 40, 40, 255}, [C_DIM] = {105, 105, 105, 255}, [C_HIDDEN] = {150, 150, 150, 255},
    [C_FAINT] = {165, 165, 165, 255}, [C_OK] = {30, 160, 60, 255}, [C_WARN] = {225, 135, 0, 255},
    [C_ERR] = {215, 50, 40, 255}, [C_ERRTEXT] = {190, 40, 30, 255}, [C_NOTE] = {165, 95, 0, 255},
    [C_PORT] = {25, 100, 175, 255}, [C_LINK] = {25, 95, 195, 255}, [C_LINKDIM] = {110, 135, 175, 255},
    [C_CHG] = {200, 50, 30, 255}, [C_CUR] = {125, 80, 0, 255}, [C_CURBG] = {250, 236, 180, 255},
    [C_BOX] = {218, 218, 226, 255}, [C_BG] = {236, 236, 236, 255},
};

/* Nuklear's color table for light (dark: its default) */
static const struct nk_color nk_light[NK_COLOR_COUNT] = {
    [NK_COLOR_TEXT] = {40, 40, 40, 255},
    [NK_COLOR_WINDOW] = {236, 236, 236, 255},
    [NK_COLOR_HEADER] = {222, 222, 222, 255},
    [NK_COLOR_BORDER] = {190, 190, 190, 255},
    [NK_COLOR_BUTTON] = {250, 250, 250, 255},
    [NK_COLOR_BUTTON_HOVER] = {238, 238, 238, 255},
    [NK_COLOR_BUTTON_ACTIVE] = {215, 215, 215, 255},
    [NK_COLOR_TOGGLE] = {205, 205, 205, 255},
    [NK_COLOR_TOGGLE_HOVER] = {190, 190, 190, 255},
    [NK_COLOR_TOGGLE_CURSOR] = {50, 110, 200, 255},
    [NK_COLOR_SELECT] = {236, 236, 236, 255},
    [NK_COLOR_SELECT_ACTIVE] = {190, 210, 240, 255},
    [NK_COLOR_SLIDER] = {212, 212, 212, 255},
    [NK_COLOR_SLIDER_CURSOR] = {150, 150, 150, 255},
    [NK_COLOR_SLIDER_CURSOR_HOVER] = {130, 130, 130, 255},
    [NK_COLOR_SLIDER_CURSOR_ACTIVE] = {110, 110, 110, 255},
    [NK_COLOR_PROPERTY] = {250, 250, 250, 255},
    [NK_COLOR_EDIT] = {255, 255, 255, 255},
    [NK_COLOR_EDIT_CURSOR] = {30, 30, 30, 255},
    [NK_COLOR_COMBO] = {250, 250, 250, 255},
    [NK_COLOR_CHART] = {225, 225, 225, 255},
    [NK_COLOR_CHART_COLOR] = {50, 110, 200, 255},
    [NK_COLOR_CHART_COLOR_HIGHLIGHT] = {215, 50, 40, 255},
    [NK_COLOR_SCROLLBAR] = {228, 228, 228, 255},
    [NK_COLOR_SCROLLBAR_CURSOR] = {190, 190, 190, 255},
    [NK_COLOR_SCROLLBAR_CURSOR_HOVER] = {170, 170, 170, 255},
    [NK_COLOR_SCROLLBAR_CURSOR_ACTIVE] = {150, 150, 150, 255},
    [NK_COLOR_TAB_HEADER] = {222, 222, 222, 255},
    [NK_COLOR_KNOB] = {225, 225, 225, 255},
    [NK_COLOR_KNOB_CURSOR] = {150, 150, 150, 255},
    [NK_COLOR_KNOB_CURSOR_HOVER] = {130, 130, 130, 255},
    [NK_COLOR_KNOB_CURSOR_ACTIVE] = {110, 110, 110, 255},
};

int theme_set(int mode)
{
    int d = mode == TH_DARK || (mode == TH_AUTO && SDL_GetSystemTheme() != SDL_SYSTEM_THEME_LIGHT);
    theme_is_dark = d;
    SDL_memcpy(pal, d ? dark : light, sizeof pal);
    return d;
}

void theme_style(struct nk_context *ctx)
{
    nk_style_from_table(ctx, theme_is_dark ? NULL : nk_light);
    if (theme_is_dark) {                /* ticks and radio dots blue as in light (the default dark gray
                                           on gray looked like an empty box) */
        struct nk_style_item c = nk_style_item_color(nk_light[NK_COLOR_TOGGLE_CURSOR]);
        ctx->style.checkbox.cursor_normal = ctx->style.checkbox.cursor_hover = c;
        ctx->style.option.cursor_normal = ctx->style.option.cursor_hover = c;
    }
}

/* light: the faces keep their color (factor 1), the text turns gray */
static struct nk_color *dis_cols(struct nk_context *ctx, int i)
{
    struct nk_style *s = &ctx->style;
    struct nk_color *c[] = { &s->button.text_normal, &s->button.text_hover, &s->button.text_active,
                             &s->contextual_button.text_normal, &s->contextual_button.text_hover,
                             &s->contextual_button.text_active, &s->menu_button.text_normal,
                             &s->menu_button.text_hover, &s->menu_button.text_active,
                             &s->selectable.text_normal, &s->selectable.text_hover, &s->option.text_normal,
                             &s->option.text_hover, &s->text.color, NULL };
    return c[i];
}

void theme_disable(struct nk_context *ctx, int on)
{
    struct nk_style *s = &ctx->style;
    if (!on) {
        nk_widget_disable_end(ctx);
        if (!theme_is_dark)
            for (int i = 0; dis_cols(ctx, i); i++)
                nk_style_pop_color(ctx);
        return;
    }
    nk_widget_disable_begin(ctx);
    if (theme_is_dark) {                /* a grayed menu item: gray text on the menu, no darker box */
        s->contextual_button.color_factor_background = 1.0f;
        return;
    }
    for (int i = 0; dis_cols(ctx, i); i++)
        nk_style_push_color(ctx, dis_cols(ctx, i), pal[C_HIDDEN]);
    s->button.color_factor_text = s->button.color_factor_background = 1.0f;
    s->contextual_button.color_factor_text = s->contextual_button.color_factor_background = 1.0f;
    s->menu_button.color_factor_text = s->menu_button.color_factor_background = 1.0f;
    s->option.color_factor = 1.0f;
    s->selectable.color_factor = 1.0f;  /* (0.5 darkened the gray to black) */
}
