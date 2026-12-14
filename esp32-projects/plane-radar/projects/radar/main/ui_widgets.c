/*
 * The look: panes, text, buttons, list rows and cells, used by every part
 * of the screen.
 */
#include "ui.h"

/* --- Screen layout (spec Part 5.1, 800 x 480 landscape) ----------------------
 *   Radar  x 0..480,   y 0..480   circle d=460 centred (240,240), corners black
 *   List   x 488..800, y 0..300
 *   Detail x 488..644, y 308..480
 *   Status x 652..800, y 308..480                                            */

#define C_EDGE     lv_color_hex(0x25405f)

/* A pane: a plain box at an exact position, with a thin border, no scrolling. */
lv_obj_t *pane(int x, int y, int w, int h)
{
    lv_obj_t *p = lv_obj_create(lv_scr_act());
    lv_obj_set_pos(p, x, y);
    lv_obj_set_size(p, w, h);
    lv_obj_set_style_bg_color(p, C_PANE, 0);
    lv_obj_set_style_border_color(p, C_EDGE, 0);
    lv_obj_set_style_border_width(p, 1, 0);
    lv_obj_set_style_radius(p, 6, 0);
    lv_obj_set_style_pad_all(p, 8, 0);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    return p;
}

/* A label with font and colour in one call. */
lv_obj_t *text(lv_obj_t *parent, const char *t, const lv_font_t *font, lv_color_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, t);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    return l;
}

/* A button with a text label, in a flex row or column. */
lv_obj_t *button(lv_obj_t *parent, const char *t, int w, int h, lv_event_cb_t cb, lv_obj_t **label_out)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = text(b, t, FONT_PANE, lv_color_white());
    lv_obj_center(l);
    if (label_out) *label_out = l;
    return b;
}

void list_styles_init(void)
{
    lv_style_init(&style_row);
    lv_style_set_height(&style_row, 32);              /* 20 px text in a 32 px row */
    lv_style_set_pad_column(&style_row, 4);
    lv_style_set_radius(&style_row, 4);
    lv_style_set_bg_color(&style_row, lv_palette_darken(LV_PALETTE_BLUE, 3));
    lv_style_set_bg_opa(&style_row, LV_OPA_TRANSP);   /* invisible until selected... */
    lv_style_init(&style_cell);
    lv_style_set_text_font(&style_cell, FONT_PANE);
    lv_style_set_text_color(&style_cell, lv_color_white());
}

/* One column of a row: fixed width, so the columns line up like a table. */
lv_obj_t *cell(lv_obj_t *row, const char *t, int w, lv_text_align_t align, lv_color_t color)
{
    lv_obj_t *c = lv_label_create(row);
    lv_obj_add_style(c, &style_cell, 0);
    lv_label_set_long_mode(c, LV_LABEL_LONG_CLIP);
    lv_label_set_text(c, t);
    lv_obj_set_width(c, w);
    lv_obj_set_style_text_align(c, align, 0);
    lv_obj_set_style_text_color(c, color, 0);
    return c;
}

/* A row container: no background, columns side by side, centred vertically. */
lv_obj_t *list_row(lv_obj_t *parent)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_add_style(row, &style_row, 0);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    return row;
}

/* A plain flex row that wraps onto a second line if it has to. */
lv_obj_t *flex_row(lv_obj_t *parent)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 10, 0);
    lv_obj_set_style_pad_row(r, 10, 0);
    return r;
}
