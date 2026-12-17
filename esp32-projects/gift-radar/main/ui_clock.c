/*
 * Mom's Radar · ui_clock.c: an analogue clock, drawn by hand.
 *
 * A plain object that paints itself (a draw event, like 1.0's sweep): the
 * face, the minute marks, 1 to 12 in big figures, and the hands. It is only
 * repainted when a hand moves: once a minute, or, with a second hand, 10
 * times a second so the second hand sweeps round smoothly instead of
 * ticking (only while it can be seen: not on a hidden window or at night).
 *
 * Every repaint draws the time the face was last repainted for (f->at), not
 * the time now: LVGL also repaints parts of it on their own (something
 * over or under it changed), and a part drawn with a later time breaks the
 * hands up (December 2026: the big clock's minute hand near 12 shrank to a
 * sliver as the Weather clock underneath repainted its corner every second).
 *
 * It can also be digital (CLOCK_DIGITAL, clock_face_digital()): the same
 * face and rim, but rounded square, with "3:42" in big figures and a small
 * "pm" beside them, on the same line. Always 12-hour, whatever the settings say; repainted
 * once a minute.
 */
#include <math.h>
#include <stdio.h>
#include <sys/time.h>
#include <time.h>
#include "ui.h"

#define SWEEP_MS 100                                           /* the second hand: 10 steps a second */

typedef struct {
    uint8_t flags;
    time_t shown;                          /* the second (or minute) last repainted for */
    struct timeval at;                     /* the time the hands show */
} face_t;

#define TIME_KNOWN(s) ((s) > 1700000000)   /* as clock_set(): after 2023 */

/* The whole face again, for the time now. */
static void face_refresh(lv_obj_t *o, face_t *f)
{
    gettimeofday(&f->at, NULL);
    lv_obj_invalidate(o);
}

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

/* The digital face: "3:42" (no leading zero) with "pm" small after it, on
 * the same baseline, the two together centred in the box; "--:--" until the time is known. */
static void digits_draw(lv_draw_ctx_t *ctx, const lv_area_t *box, lv_color_t ink, time_t now)
{
    char hm[8];
    const char *ampm = "";
    if (TIME_KNOWN(now)) {
        struct tm t;
        localtime_r(&now, &t);
        int h = t.tm_hour % 12;
        snprintf(hm, sizeof(hm), "%d:%02d", h ? h : 12, t.tm_min);
        ampm = t.tm_hour < 12 ? "am" : "pm";
    } else {
        snprintf(hm, sizeof(hm), "--:--");
    }
    const lv_font_t *big = &font_clock_56, *small = FONT_BIG;
    lv_point_t bs, ss = { 0, 0 };
    lv_txt_get_size(&bs, hm, big, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    if (*ampm) lv_txt_get_size(&ss, ampm, small, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_coord_t gap = *ampm ? 6 : 0;
    lv_coord_t x = (box->x1 + box->x2 + 1 - (bs.x + gap + ss.x)) / 2;
    lv_coord_t top = (box->y1 + box->y2 + 1 - bs.y) / 2;      /* the figures, centred */
    lv_coord_t base = top + bs.y - big->base_line;            /* their baseline */

    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.color = ink;
    d.font = big;
    lv_area_t a = { x, top, x + bs.x, top + bs.y };
    lv_draw_label(ctx, &d, &a, hm, NULL);
    if (!*ampm) return;
    d.font = small;                                            /* "pm": on the figures' baseline */
    lv_coord_t stop = base - (ss.y - small->base_line);
    lv_area_t b = { a.x2 + gap, stop, a.x2 + gap + ss.x, stop + ss.y };
    lv_draw_label(ctx, &d, &b, ampm, NULL);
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
    face.radius = (f->flags & CLOCK_DIGITAL) ? size / 8 : LV_RADIUS_CIRCLE;
    face.bg_color = dark ? lv_color_hex(0x0d1420) : lv_color_hex(0xfdfaf2);
    face.border_color = dark ? lv_color_hex(0x546e7a) : C_WEATHER;
    face.border_width = size >= 300 ? 8 : 6;
    lv_draw_rect(ctx, &face, &box);
    if (f->flags & CLOCK_DIGITAL) {
        digits_draw(ctx, &box, ink, f->at.tv_sec);
        return;
    }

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

    const struct timeval tv = f->at;                           /* when it was last repainted whole */
    if (!TIME_KNOWN(tv.tv_sec)) return;                        /* no hands until the real time is known */
    struct tm t;
    localtime_r(&tv.tv_sec, &t);
    float secs = t.tm_sec + tv.tv_usec / 1e6f;                 /* a sweep, not a tick */
    float mins = t.tm_min + secs / 60.0f;
    /* The minute hand reaches past the figures (at 0.70 r) to the minute
     * marks, so it never stops inside a figure and melts into it (11:25:
     * into the 5). Both hands get a halo in the face's colour first, so
     * where they cross a figure they read cleanly in front of it; halos
     * first, then hands, so the hands don't cut each other.            */
    float hour_deg = (t.tm_hour % 12 + mins / 60.0f) * 30.0f, min_deg = mins * 6.0f;
    int hour_w = size >= 300 ? 14 : 9, min_w = size >= 300 ? 9 : 6, halo = size >= 300 ? 8 : 6;
    hand(ctx, cx, cy, hour_deg, r * 0.50f, r * 0.10f, hour_w + halo, face.bg_color);
    hand(ctx, cx, cy, min_deg, r * 0.88f, r * 0.10f, min_w + halo, face.bg_color);
    hand(ctx, cx, cy, hour_deg, r * 0.50f, r * 0.10f, hour_w, ink);
    hand(ctx, cx, cy, min_deg, r * 0.88f, r * 0.10f, min_w, ink);
    if (f->flags & CLOCK_SECONDS)
        hand(ctx, cx, cy, secs * 6.0f, r * 0.90f, r * 0.18f, 3, lv_palette_main(LV_PALETTE_RED));
    lv_draw_rect_dsc_t cap;                                    /* the middle */
    lv_draw_rect_dsc_init(&cap);
    cap.radius = LV_RADIUS_CIRCLE;
    cap.bg_color = (f->flags & CLOCK_SECONDS) ? lv_palette_main(LV_PALETTE_RED) : ink;
    lv_coord_t c = size >= 300 ? 12 : 8;
    lv_area_t ca = { cx - c, cy - c, cx + c, cy + c };
    lv_draw_rect(ctx, &cap, &ca);
}

/* The sweep: repaint the analogue face with a second hand while it shows. */
static void sweep_cb(lv_timer_t *tm)
{
    lv_obj_t *o = tm->user_data;
    face_t *f = lv_obj_get_user_data(o);
    if ((f->flags & CLOCK_DIGITAL) || night_now || big_clock || !clock_set() || !lv_obj_is_visible(o)) return;
    face_refresh(o, f);
}

lv_obj_t *clock_face_create(lv_obj_t *parent, int x, int y, int size, uint8_t flags)
{
    lv_obj_t *o = plain(parent, x, y, size, size);
    face_t *f = lv_mem_alloc(sizeof(face_t));
    f->flags = flags;
    f->shown = 0;
    gettimeofday(&f->at, NULL);
    lv_obj_set_user_data(o, f);
    lv_obj_add_event_cb(o, face_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    if (flags & CLOCK_SECONDS) lv_timer_create(sweep_cb, SWEEP_MS, o);
    return o;
}

void clock_face_tick(lv_obj_t *o)
{
    face_t *f = lv_obj_get_user_data(o);
    time_t now = time(NULL);
    time_t step = (f->flags & CLOCK_SECONDS) && !(f->flags & CLOCK_DIGITAL) ? now : now / 60;
    if (step == f->shown) return;
    f->shown = step;
    face_refresh(o, f);
}

void clock_face_digital(lv_obj_t *o, bool on)
{
    face_t *f = lv_obj_get_user_data(o);
    uint8_t flags = on ? f->flags | CLOCK_DIGITAL : f->flags & ~CLOCK_DIGITAL;
    if (flags == f->flags) return;
    f->flags = flags;
    f->shown = 0;
    face_refresh(o, f);
}

bool clock_face_is_digital(lv_obj_t *o)
{
    const face_t *f = lv_obj_get_user_data(o);
    return f->flags & CLOCK_DIGITAL;
}
