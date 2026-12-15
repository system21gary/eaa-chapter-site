/*
 * Gift Radar · the look: plain boxes, text, and the big buttons.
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

/* A big, rounded, coloured button with its words in the middle. */
/* A button that looks like it stands up off the screen: lit from above
 * (lighter at the top, darker at the bottom), a darker lip along its
 * bottom edge, and a soft shadow under it. Pressed, it sinks: it moves
 * down 4 px, the lip and shadow shrink and the face darkens. Called
 * again to change the colour (the nav buttons, ui.c).                */
void button_paint(lv_obj_t *b, lv_color_t c)
{
    lv_obj_set_style_bg_color(b, lv_color_lighten(c, LV_OPA_30), 0);
    lv_obj_set_style_bg_grad_color(b, lv_color_darken(c, LV_OPA_30), 0);
    lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_shadow_color(b, lv_color_black(), 0);
    lv_obj_set_style_shadow_opa(b, LV_OPA_70, 0);
    lv_obj_set_style_shadow_width(b, 14, 0);
    lv_obj_set_style_shadow_ofs_y(b, 6, 0);
    lv_obj_set_style_outline_width(b, 0, 0);
    /* the lip: a thick bottom edge in the darkest shade (the nav buttons'
     * white frame replaces it: they set a border of their own)           */
    if (lv_obj_get_style_border_width(b, LV_PART_MAIN) <= 6 &&
        lv_color_to32(lv_obj_get_style_border_color(b, LV_PART_MAIN)) != lv_color_to32(lv_color_white())) {
        lv_obj_set_style_border_side(b, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_border_width(b, 6, 0);
        lv_obj_set_style_border_color(b, lv_color_darken(c, LV_OPA_60), 0);
        lv_obj_set_style_border_opa(b, LV_OPA_COVER, 0);
    }
    /* pressed: sunk in */
    lv_obj_set_style_bg_color(b, lv_color_darken(c, LV_OPA_10), LV_STATE_PRESSED);
    lv_obj_set_style_bg_grad_color(b, lv_color_darken(c, LV_OPA_40), LV_STATE_PRESSED);
    lv_obj_set_style_translate_y(b, 4, LV_STATE_PRESSED);
    lv_obj_set_style_shadow_ofs_y(b, 2, LV_STATE_PRESSED);
    lv_obj_set_style_shadow_width(b, 6, LV_STATE_PRESSED);
}

lv_obj_t *big_button(lv_obj_t *parent, const char *t, const lv_font_t *font, lv_color_t color,
                     int w, int h, lv_event_cb_t cb, void *user)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_radius(b, 18, 0);
    button_paint(b, color);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user);
    lv_obj_t *l = text(b, t, font, lv_color_white());
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(l);
    return b;
}
