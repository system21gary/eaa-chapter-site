/*
 * Mom's Radar · the look: plain boxes, text, and the big buttons.
 */
#include <string.h>
#include "ui.h"

/* A box with no style, no scrolling, and deaf to touches (they go to its parent). */
lv_obj_t *plain(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return o;
}

lv_obj_t *text(lv_obj_t *parent, const char *t, const lv_font_t *font, lv_color_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, t);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    return l;
}

/* A label at (x, y), 'w' wide, that wraps onto more lines. */
lv_obj_t *text_at(lv_obj_t *parent, int x, int y, int w, const lv_font_t *font, lv_color_t color)
{
    lv_obj_t *l = text(parent, "", font, color);
    lv_obj_set_pos(l, x, y);
    lv_obj_set_width(l, w);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    return l;
}

void set_text(lv_obj_t *l, const char *t)
{
    if (l && strcmp(lv_label_get_text(l), t) != 0) lv_label_set_text(l, t);
}

/* A button that looks like a key standing up off the screen:
 *  - its face lit from above: the colour 45% lighter at the top, to the
 *    colour itself at the bottom;
 *  - a gloss over the top: a soft white sheen (the first child, made
 *    by big_button);
 *  - the key's side: a thick bottom edge in a much darker shade;
 *  - a crisp dark outline and a deep soft shadow under it.
 * Pressed, the key goes down onto its side: it moves down by the side's
 * height, the side all but vanishes, the shadow tucks in and the face
 * darkens. Called again to change the colour (the nav buttons, ui.c). */
void button_paint(lv_obj_t *b, lv_color_t c)
{
    int h = lv_obj_get_style_height(b, LV_PART_MAIN);
    int side = h / 20 < 5 ? 5 : h / 20 > 10 ? 10 : h / 20;       /* 5 px (+ -) to 10 px (big ones) */
    lv_obj_set_style_bg_color(b, lv_color_lighten(c, LV_OPA_40), 0);
    lv_obj_set_style_bg_grad_color(b, c, 0);
    lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_border_side(b, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(b, side, 0);
    lv_obj_set_style_border_color(b, lv_color_darken(c, LV_OPA_60), 0);
    lv_obj_set_style_border_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_outline_width(b, 2, 0);
    lv_obj_set_style_outline_pad(b, 0, 0);
    lv_obj_set_style_outline_color(b, lv_color_darken(c, LV_OPA_80), 0);
    lv_obj_set_style_outline_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_color(b, lv_color_black(), 0);
    lv_obj_set_style_shadow_opa(b, LV_OPA_80, 0);
    lv_obj_set_style_shadow_width(b, 20, 0);
    lv_obj_set_style_shadow_ofs_y(b, 10, 0);
    /* pressed: down onto its side */
    lv_obj_set_style_bg_color(b, c, LV_STATE_PRESSED);
    lv_obj_set_style_bg_grad_color(b, lv_color_darken(c, LV_OPA_20), LV_STATE_PRESSED);
    lv_obj_set_style_translate_y(b, side - 2, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(b, 2, LV_STATE_PRESSED);
    lv_obj_set_style_shadow_ofs_y(b, 3, LV_STATE_PRESSED);
    lv_obj_set_style_shadow_width(b, 8, LV_STATE_PRESSED);
}

/* A big, rounded, coloured button with its words in the middle (its last
 * child: lv_obj_get_child(b, -1) for the words).                       */
lv_obj_t *big_button(lv_obj_t *parent, const char *t, const lv_font_t *font, lv_color_t color,
                     int w, int h, lv_event_cb_t cb, void *user)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_radius(b, 18, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_t *g = lv_obj_create(b);                              /* the gloss: under the words */
    lv_obj_remove_style_all(g);
    lv_obj_clear_flag(g, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(g, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_set_pos(g, 5, 4);
    lv_obj_set_size(g, w - 10, h * 2 / 5);
    lv_obj_set_style_radius(g, 14, 0);
    lv_obj_set_style_bg_color(g, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(g, LV_OPA_20, 0);
    button_paint(b, color);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user);
    lv_obj_t *l = text(b, t, font, lv_color_white());
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(l);
    return b;
}
