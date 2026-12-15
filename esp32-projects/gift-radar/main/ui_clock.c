/*
 * Mom's Radar · ui_clock.c: an analogue clock, drawn by hand.
 *
 * A plain object that paints itself (a draw event, like 1.0's sweep): the
 * face, the minute marks, 1 to 12 in big figures, and the hands. It is only
 * repainted when a hand moves: every second with a second hand, otherwise
 * once a minute.
 */
#include <math.h>
#include <stdio.h>
#include <time.h>
#include "ui.h"

typedef struct { uint8_t flags; time_t shown; } face_t;

static lv_point_t at(lv_coord_t cx, lv_coord_t cy, float r, float deg)
{
    float a = deg * (float)M_PI / 180.0f;
    lv_point_t p = { cx + (lv_coord_t)lroundf(r * sinf(a)), cy - (lv_coord_t)lroundf(r * cosf(a)) };
    return p;
}

static void hand(lv_draw_ctx_t *ctx, lv_coord_t cx, lv_coord_t cy, float deg, float len, float tail,
                 int width, lv_color_t color)
{
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = color;
    d.width = width;
    d.round_start = d.round_end = 1;
    lv_point_t a = at(cx, cy, -tail, deg), b = at(cx, cy, len, deg);
    lv_draw_line(ctx, &d, &a, &b);
}

static void face_draw_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target(e);
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    const face_t *f = lv_obj_get_user_data(o);
    bool dark = f->flags & CLOCK_DARK;
    lv_area_t box;
    lv_obj_get_coords(o, &box);
    lv_coord_t size = lv_area_get_width(&box);
    lv_coord_t cx = box.x1 + size / 2, cy = box.y1 + size / 2;
    float r = size / 2.0f - 2;
    lv_color_t ink = dark ? lv_color_hex(0xeceff1) : lv_color_hex(0x10151c);

    lv_draw_rect_dsc_t face;                                   /* the face and its rim */
    lv_draw_rect_dsc_init(&face);
    face.radius = LV_RADIUS_CIRCLE;
    face.bg_color = dark ? lv_color_hex(0x0d1420) : lv_color_hex(0xfdfaf2);
    face.border_color = dark ? lv_color_hex(0x546e7a) : C_WEATHER;
    face.border_width = size >= 300 ? 8 : 6;
    lv_draw_rect(ctx, &face, &box);

    lv_draw_line_dsc_t tick;                                   /* minute marks, longer for the hours */
    lv_draw_line_dsc_init(&tick);
    tick.color = ink;
    for (int m = 0; m < 60; m++) {
        bool hour = m % 5 == 0;
        tick.width = hour ? (size >= 300 ? 5 : 4) : 2;
        float in = r - face.border_width - (hour ? r * 0.10f : r * 0.045f);
        lv_point_t a = at(cx, cy, in, m * 6.0f), b = at(cx, cy, r - face.border_width - 2, m * 6.0f);
        lv_draw_line(ctx, &tick, &a, &b);
    }

    lv_draw_label_dsc_t num;                                   /* 1 to 12, big */
    lv_draw_label_dsc_init(&num);
    num.font = size >= 360 ? FONT_HUGE : size >= 220 ? FONT_28 : FONT_PANE;
    num.color = ink;
    num.align = LV_TEXT_ALIGN_CENTER;
    lv_coord_t fh = lv_font_get_line_height(num.font);
    for (int h = 1; h <= 12; h++) {
        char t[3];
        snprintf(t, sizeof(t), "%d", h);
        lv_point_t p = at(cx, cy, r * 0.70f, h * 30.0f);
        lv_area_t a = { p.x - fh, p.y - fh / 2, p.x + fh, p.y + fh / 2 };
        lv_draw_label(ctx, &num, &a, t, NULL);
    }

    time_t now = time(NULL);
    if (!clock_set()) return;                                  /* no hands until the real time is known */
    struct tm t;
    localtime_r(&now, &t);
    float mins = t.tm_min + t.tm_sec / 60.0f;
    hand(ctx, cx, cy, (t.tm_hour % 12 + mins / 60.0f) * 30.0f, r * 0.50f, r * 0.10f, size >= 300 ? 14 : 9, ink);
    hand(ctx, cx, cy, mins * 6.0f, r * 0.78f, r * 0.10f, size >= 300 ? 9 : 6, ink);
    if (f->flags & CLOCK_SECONDS)
        hand(ctx, cx, cy, t.tm_sec * 6.0f, r * 0.82f, r * 0.18f, 3, lv_palette_main(LV_PALETTE_RED));
    lv_draw_rect_dsc_t cap;                                    /* the middle */
    lv_draw_rect_dsc_init(&cap);
    cap.radius = LV_RADIUS_CIRCLE;
    cap.bg_color = (f->flags & CLOCK_SECONDS) ? lv_palette_main(LV_PALETTE_RED) : ink;
    lv_coord_t c = size >= 300 ? 12 : 8;
    lv_area_t ca = { cx - c, cy - c, cx + c, cy + c };
    lv_draw_rect(ctx, &cap, &ca);
}

lv_obj_t *clock_face_create(lv_obj_t *parent, int x, int y, int size, uint8_t flags)
{
    lv_obj_t *o = plain(parent, x, y, size, size);
    face_t *f = lv_mem_alloc(sizeof(face_t));
    f->flags = flags;
    f->shown = 0;
    lv_obj_set_user_data(o, f);
    lv_obj_add_event_cb(o, face_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    return o;
}

void clock_face_tick(lv_obj_t *o)
{
    face_t *f = lv_obj_get_user_data(o);
    time_t now = time(NULL);
    time_t step = (f->flags & CLOCK_SECONDS) ? now : now / 60;
    if (step == f->shown) return;
    f->shown = step;
    lv_obj_invalidate(o);
}
