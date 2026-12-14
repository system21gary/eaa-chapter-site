/*
 * The radar: range rings, the sweep, the airport's runways with the wind
 * arrow, aircraft with dead reckoning, the halo, trails, decluttering.
 */
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ui.h"
#include "geo.h"

static const char *TAG = "radar";

/* Range: 5 / 10 / 15 / 25 / 50 / 100 nm (5 and 15 since ticket 17, for
 * gliders), saved in NVS as "rng".                                       */
const uint8_t RANGES_NM[] = { 5, 10, 15, 25, 50, 100 };
lv_obj_t *range_btn_label;

/* --- The radar picture ---------------------------------------------------------
 * A canvas is an image you draw on: 480 x 480 pixels x 2 bytes = 460,800 bytes,
 * too big for internal RAM, so it lives in PSRAM. We draw the background
 * (rings, ticks, compass, distances, centre) once, and again only when the
 * range changes. Angles: 0 = north, clockwise, like a compass. The size and
 * centre (RADAR_SIZE, RADAR_CX, ...) are in ui.h.                           */

/* The radar's centre: an airport from airports.c. EGBB until you pick another.
 * (Ticket 18 remembers your choice through a reboot.)                       */
const airport_t *centre;
lv_obj_t *radar_canvas;
int wx_arrow_deg = -1;                /* ticket 23: where the wind comes from (the arrow); -1: none */
lv_color_t *radar_buf;

/* A point 'r' pixels from the centre at compass bearing 'deg'.
 * (Ticket 13: r may have a fraction, for aircraft gliding a pixel at a time.) */
static void radar_point(float r, float deg, lv_point_t *p)
{
    float a = deg * (float)M_PI / 180.0f;
    p->x = RADAR_CX + (lv_coord_t)lroundf(r * sinf(a));
    p->y = RADAR_CY - (lv_coord_t)lroundf(r * cosf(a));   /* screen y grows downwards */
}

void radar_draw_background(void)
{
    if (radar_canvas == NULL) return;
    int64_t t0 = esp_timer_get_time();
    lv_canvas_fill_bg(radar_canvas, lv_color_black(), LV_OPA_COVER);

    lv_draw_arc_dsc_t ring;                                 /* 3 rings: 1/3, 2/3, full range */
    lv_draw_arc_dsc_init(&ring);
    ring.color = C_RADAR;
    ring.width = 2;
    for (int i = 1; i <= 3; i++) {
        ring.opa = (i == 3) ? LV_OPA_COVER : LV_OPA_60;
        lv_canvas_draw_arc(radar_canvas, RADAR_CX, RADAR_CY, RADAR_R * i / 3, 0, 360, &ring);
    }

    lv_draw_line_dsc_t tick;                                /* ticks: every 10 deg, longer every 30 */
    lv_draw_line_dsc_init(&tick);
    tick.color = C_RADAR;
    tick.width = 2;
    for (int deg = 0; deg < 360; deg += 10) {
        lv_point_t p[2];
        radar_point(RADAR_R, deg, &p[0]);
        radar_point(RADAR_R - (deg % 30 == 0 ? 14 : 6), deg, &p[1]);
        lv_canvas_draw_line(radar_canvas, p, 2, &tick);
    }

    lv_draw_label_dsc_t lbl;                                /* N E S W just inside the ring */
    lv_draw_label_dsc_init(&lbl);
    lbl.color = C_RADAR;
    lbl.font = FONT_BIG;
    static const char *DIRS[] = { "N", "E", "S", "W" };
    for (int i = 0; i < 4; i++) {
        lv_point_t p;
        radar_point(RADAR_R - 34, i * 90, &p);
        lv_canvas_draw_text(radar_canvas, p.x - 9, p.y - 13, 24, &lbl, DIRS[i]);
    }

    lbl.font = FONT_PANE;                                   /* ring distances, along 45 deg */
    lbl.color = lv_palette_main(LV_PALETTE_GREEN);
    for (int i = 1; i <= 3; i++) {
        char d[8];
        float nm = RANGES_NM[range_idx] * i / 3.0f;
        snprintf(d, sizeof(d), nm < 10 ? "%.1f" : "%.0f", nm);
        lv_point_t p;
        radar_point(RADAR_R * i / 3, 45, &p);
        lv_canvas_draw_text(radar_canvas, p.x + 4, p.y - 22, 60, &lbl, d);
    }

    /* The centre: the airport's code under its runway diagram (stage 4: the
     * runways themselves are drawn by their own object, above the aircraft).
     * Ticket 23: above it instead when the wind arrow comes from the south. */
    lbl.align = LV_TEXT_ALIGN_CENTER;
    lv_canvas_draw_text(radar_canvas, RADAR_CX - 40, WIND_FROM_SOUTH(wx_arrow_deg) ? RADAR_CY - 54 : RADAR_CY + 30, 80, &lbl, centre->code);
    lbl.align = LV_TEXT_ALIGN_LEFT;

    lbl.color = lv_palette_main(LV_PALETTE_GREY);           /* adsb.fi's terms: credit them */
    lv_canvas_draw_text(radar_canvas, 6, RADAR_SIZE - 26, 160, &lbl, "Data: adsb.fi");

    lv_obj_invalidate(radar_canvas);                        /* tell LVGL to repaint it */
    ESP_LOGI(TAG, "Radar background drawn for %u nm in %" PRId64 " ms",
             RANGES_NM[range_idx], (esp_timer_get_time() - t0) / 1000);
}

/* --- The sweep ---------------------------------------------------------------------
 * One bright beam and a tail of fainter lines behind it, turning once every
 * 4 seconds. 12.5 frames a second is plenty for a sweep (the spec says 10-15).
 *
 * Ticket 13: the 13 lines are now drawn by ONE object that paints them itself
 * (a draw event), and each frame we tell LVGL exactly which box changed: the
 * centre plus every line's far end, before and after the move. Before, each
 * line was its own lv_line object, and an lv_line's area always starts at its
 * top-left corner (0, 0 here) and reaches its furthest point. So every frame
 * LVGL repainted from the screen's corner out to the lines: about 115,000
 * pixels, nearly the whole radar. Now it is about 39,000.                  */
#define SWEEP_PERIOD_MS 4000
#define SWEEP_TAIL        12                 /* fading lines behind the beam */
#define SWEEP_TAIL_STEP 2.5f                 /* degrees between them        */
#define SWEEP_STEP_DEG  (360.0f * SWEEP_FRAME_MS / SWEEP_PERIOD_MS)   /* 7.2 per frame */
#define FRAME_BUDGET_MS   70

static lv_obj_t *sweep_obj;                  /* one transparent 480 x 480 object */
static float sweep_deg;
static uint32_t frames;
static int64_t frame_us_total, frame_us_max, stats_since;
lv_timer_t *sweep_timer;

/* Ticket 13: LVGL tells us after every refresh how many pixels it redrew.
 * Time per frame mostly follows this number, so it says where time goes. */
static uint64_t refr_px;

void refr_monitor_cb(lv_disp_drv_t *drv, uint32_t ms, uint32_t px)
{
    refr_px += px;                               /* add up; the report divides by frames */
}

static void blips_glow(int64_t now, bool sweep_running);   /* with the aircraft, below */

/* Run the sweep only when it is switched on AND someone can see it. */
void sweep_update_running(void)
{
    bool run = sweep_on && !screen_dark && sweep_timer;
    if (sweep_obj) {
        if (run) lv_obj_clear_flag(sweep_obj, LV_OBJ_FLAG_HIDDEN);
        else     lv_obj_add_flag(sweep_obj, LV_OBJ_FLAG_HIDDEN);
    }
    if (sweep_timer) {
        if (run) lv_timer_resume(sweep_timer);
        else     lv_timer_pause(sweep_timer);
    }
    blips_glow(esp_timer_get_time(), run);       /* no sweep: every aircraft bright */
    stats_since = esp_timer_get_time();          /* fresh statistics after a change */
    frames = 0;
    frame_us_total = frame_us_max = 0;
    refr_px = 0;
}

/* Grow box 'a' to hold the whole sweep at angle 'deg': its lines start at the
 * centre (already in the box) and end at these points.                    */
static void sweep_box_add(float deg, lv_area_t *a)
{
    for (int i = 0; i <= SWEEP_TAIL; i++) {
        lv_point_t p;
        radar_point(RADAR_R - 2, deg - i * SWEEP_TAIL_STEP, &p);
        a->x1 = LV_MIN(a->x1, p.x);
        a->y1 = LV_MIN(a->y1, p.y);
        a->x2 = LV_MAX(a->x2, p.x);
        a->y2 = LV_MAX(a->y2, p.y);
    }
}

/* LVGL calls this when it repaints any part of the sweep object. It draws all
 * 13 lines; LVGL clips them to the part being repainted. The radar sits at
 * the screen's top-left, so radar pixels and screen pixels are the same.  */
static void sweep_draw_cb(lv_event_t *e)
{
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = lv_palette_lighten(LV_PALETTE_GREEN, 2);
    lv_point_t c = { RADAR_CX, RADAR_CY };
    for (int i = SWEEP_TAIL; i >= 0; i--) {     /* faintest first, so the beam ends on top */
        lv_point_t p;
        radar_point(RADAR_R - 2, sweep_deg - i * SWEEP_TAIL_STEP, &p);
        d.width = (i == 0) ? 3 : 2;
        d.opa = (lv_opa_t)(220 - i * 200 / SWEEP_TAIL);   /* fades out */
        lv_draw_line(ctx, &d, &c, &p);
    }
}

void sweep_create(void)
{
    sweep_obj = lv_obj_create(lv_scr_act());
    lv_obj_remove_style_all(sweep_obj);                 /* no background, no border */
    lv_obj_set_pos(sweep_obj, 0, 0);
    lv_obj_set_size(sweep_obj, RADAR_SIZE, RADAR_SIZE);
    lv_obj_clear_flag(sweep_obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(sweep_obj, sweep_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    stats_since = esp_timer_get_time();
}

/* Runs in the LVGL task every 80 ms: move the sweep, repaint just the box it
 * moved through, draw at once, time it.                                   */
void sweep_timer_cb(lv_timer_t *t)
{
    int64_t t0 = esp_timer_get_time();
    lv_area_t box = { RADAR_CX, RADAR_CY, RADAR_CX, RADAR_CY };
    sweep_box_add(sweep_deg, &box);                     /* where it was ...        */
    sweep_deg = fmodf(sweep_deg + SWEEP_STEP_DEG, 360.0f);
    sweep_box_add(sweep_deg, &box);                     /* ... and where it is now */
    box.x1 -= 3;                                        /* the lines' width        */
    box.y1 -= 3;
    box.x2 += 3;
    box.y2 += 3;
    lv_obj_invalidate_area(sweep_obj, &box);            /* repaint only this box   */
    blips_glow(t0, true);                               /* light up what it passed */
    lv_refr_now(NULL);                         /* draw this frame now, so we can time it */
    int64_t us = esp_timer_get_time() - t0;

    frames++;
    frame_us_total += us;
    if (us > frame_us_max) frame_us_max = us;
    if (t0 - stats_since >= 5000000) {         /* report every 5 seconds */
        float secs = (t0 - stats_since) / 1e6f;
        int64_t avg_ms = frame_us_total / frames / 1000;
        ESP_LOGI(TAG, "Radar: %.1f fps, frame %" PRId64 " ms average, %" PRId64 " ms worst, %u k pixels a frame",
                 frames / secs, avg_ms, frame_us_max / 1000, (unsigned)(refr_px / frames / 1000));
        if (avg_ms > FRAME_BUDGET_MS) {
            ESP_LOGW(TAG, "Radar frames over the %d ms budget: the screen may feel sluggish", FRAME_BUDGET_MS);
        }
        frames = 0;
        frame_us_total = frame_us_max = 0;
        refr_px = 0;
        stats_since = t0;
    }
}

/* --- The airport's runways (ticket 18, stage 4) -----------------------------------
 * Instead of a cross at the centre: the airport's runways, as a small
 * diagram generated with the airport table (tools/make_airports.py): how
 * many, which way they point, and their relative lengths. Not to scale, so
 * it reads the same at 5 nm and at 100 nm. Its own object, created after
 * the aircraft, so it is drawn on top of them; not clickable, so a tap
 * still reaches an aircraft underneath.                                   */
#define RWY_SCALE 0.9f                       /* diagram units -> pixels: at most 25 px each way */
lv_obj_t *rwy_obj;

/* Ticket 23, stage 3: the wind on the radar. An arrow on the side the wind
 * comes FROM, pointing at the airport, with its speed ("12", "12G22"); and
 * the runway it favours (most headwind) drawn green. Fainter when the
 * report is a stand-in's (another airport's) or over 90 minutes old.
 * Set by wx_radar_update(), with the weather, below.                     */
#define WIND_TIP_R   34                      /* just clear of the runways (25 px + edge) */
#define WIND_TAIL_R  60
#define WIND_TEXT_R  76
int  wx_fav = -1;                     /* the favoured runway: its index at the centre, or -1 */
/* Ticket 24: the runway in use (from the traffic: runway_use.c), as the
 * radar shows it: a bar across the end they start from (landing or taking
 * off), and its name beside the airport's code. Amber with a tailwind.  */
ru_result_t *use;                     /* the latest answer, in PSRAM */
int  use_rwy = -1;                    /* what the radar shows: runway index, or -1 */
uint8_t use_end;
char use_names[16];
bool use_tail;
char wx_arrow_text[16];
bool wx_arrow_dim;

static void wind_arrow_draw(lv_draw_ctx_t *ctx)
{
    if (wx_arrow_deg < 0) return;
    float a = wx_arrow_deg * (float)M_PI / 180.0f, sn = sinf(a), cs = cosf(a);
    lv_point_t tail, tip;
    radar_point(WIND_TAIL_R, wx_arrow_deg, &tail);
    radar_point(WIND_TIP_R, wx_arrow_deg, &tip);
    /* the head: two points 10 px back from the tip, 6 px either side of the shaft */
    float bx = RADAR_CX + (WIND_TIP_R + 10) * sn, by = RADAR_CY - (WIND_TIP_R + 10) * cs;
    lv_point_t h1 = { (lv_coord_t)lroundf(bx + 6 * cs), (lv_coord_t)lroundf(by + 6 * sn) };
    lv_point_t h2 = { (lv_coord_t)lroundf(bx - 6 * cs), (lv_coord_t)lroundf(by - 6 * sn) };
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.round_start = d.round_end = 1;
    for (int pass = 0; pass < 2; pass++) {               /* a dark edge first, like the runways */
        d.color = pass ? lv_palette_main(LV_PALETTE_CYAN) : lv_color_black();
        d.width = pass ? 3 : 6;
        d.opa = pass ? (wx_arrow_dim ? LV_OPA_50 : LV_OPA_COVER) : LV_OPA_60;
        lv_draw_line(ctx, &d, &tail, &tip);
        lv_draw_line(ctx, &d, &h1, &tip);
        lv_draw_line(ctx, &d, &h2, &tip);
    }
    lv_point_t tp;
    radar_point(WIND_TEXT_R, wx_arrow_deg, &tp);
    lv_area_t box = { tp.x - 34, tp.y - 10, tp.x + 34, tp.y + 10 };
    lv_draw_label_dsc_t l;
    lv_draw_label_dsc_init(&l);
    l.font = &lv_font_montserrat_16;
    l.color = lv_palette_main(LV_PALETTE_CYAN);
    l.opa = wx_arrow_dim ? LV_OPA_50 : LV_OPA_COVER;
    l.align = LV_TEXT_ALIGN_CENTER;
    lv_draw_label(ctx, &l, &box, wx_arrow_text, NULL);
}

static void rwy_draw_cb(lv_event_t *e)
{
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    wind_arrow_draw(ctx);                                   /* ticket 23: the wind, outside the runways */
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.round_start = d.round_end = 1;
    if (centre == NULL || centre->rwy_count == 0) {         /* no runways known: the old cross */
        d.color = lv_palette_main(LV_PALETTE_GREEN);
        d.width = 2;
        lv_point_t h1 = { RADAR_CX - 8, RADAR_CY }, h2 = { RADAR_CX + 8, RADAR_CY };
        lv_point_t v1 = { RADAR_CX, RADAR_CY - 8 }, v2 = { RADAR_CX, RADAR_CY + 8 };
        lv_draw_line(ctx, &d, &h1, &h2);
        lv_draw_line(ctx, &d, &v1, &v2);
        return;
    }
    for (int pass = 0; pass < 2; pass++) {                  /* a dark edge first, then the runway */
        d.color = pass ? lv_color_hex(0xcfd8dc) : lv_color_black();
        d.width = pass ? 4 : 7;
        d.opa = pass ? LV_OPA_COVER : LV_OPA_70;
        for (int i = 0; i < centre->rwy_count; i++) {
            const runway_t *r = &RUNWAYS[centre->rwy_first + i];
            if (pass) d.color = i == wx_fav ? lv_palette_lighten(LV_PALETTE_GREEN, 1) : lv_color_hex(0xcfd8dc);   /* ticket 23 */
            lv_point_t p1 = { RADAR_CX + (lv_coord_t)lroundf(r->x1 * RWY_SCALE), RADAR_CY + (lv_coord_t)lroundf(r->y1 * RWY_SCALE) };
            lv_point_t p2 = { RADAR_CX + (lv_coord_t)lroundf(r->x2 * RWY_SCALE), RADAR_CY + (lv_coord_t)lroundf(r->y2 * RWY_SCALE) };
            lv_draw_line(ctx, &d, &p1, &p2);
        }
    }
    if (use_rwy < 0 || use_rwy >= centre->rwy_count) return;
    /* Ticket 24: the runway in use. A bar across the end they start from:
     * (x1, y1) is the 'le' end (runway_info_t), where "15" starts; "33"
     * starts from the other end.                                          */
    const runway_t *r = &RUNWAYS[centre->rwy_first + use_rwy];
    float x1 = r->x1 * RWY_SCALE, y1 = r->y1 * RWY_SCALE, x2 = r->x2 * RWY_SCALE, y2 = r->y2 * RWY_SCALE;
    if (use_end) { float t = x1; x1 = x2; x2 = t; t = y1; y1 = y2; y2 = t; }
    float len = hypotf(x2 - x1, y2 - y1);
    lv_color_t c = use_tail ? lv_palette_main(LV_PALETTE_AMBER) : lv_color_white();
    if (len > 1) {
        float ux = (x2 - x1) / len, uy = (y2 - y1) / len;  /* along the runway, their way */
        lv_point_t b1 = { RADAR_CX + (lv_coord_t)lroundf(x1 - 6 * uy), RADAR_CY + (lv_coord_t)lroundf(y1 + 6 * ux) };
        lv_point_t b2 = { RADAR_CX + (lv_coord_t)lroundf(x1 + 6 * uy), RADAR_CY + (lv_coord_t)lroundf(y1 - 6 * ux) };
        for (int pass = 0; pass < 2; pass++) {
            d.color = pass ? c : lv_color_black();
            d.width = pass ? 3 : 6;
            d.opa = pass ? LV_OPA_COVER : LV_OPA_70;
            lv_draw_line(ctx, &d, &b1, &b2);
        }
    }
    lv_point_t sz;                                          /* the name, just after the code */
    lv_txt_get_size(&sz, centre->code, FONT_PANE, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_coord_t y = WIND_FROM_SOUTH(wx_arrow_deg) ? RADAR_CY - 54 : RADAR_CY + 30;   /* where the code is */
    lv_area_t box = { RADAR_CX + sz.x / 2 + 6, y + 3, RADAR_CX + 111, y + 23 };
    lv_draw_label_dsc_t l;
    lv_draw_label_dsc_init(&l);
    l.font = &lv_font_montserrat_16;
    l.color = c;
    lv_draw_label(ctx, &l, &box, use_names, NULL);
}

void runways_create(void)
{
    rwy_obj = lv_obj_create(lv_scr_act());
    lv_obj_remove_style_all(rwy_obj);
    lv_obj_set_size(rwy_obj, 224, 224);                     /* ticket 23: room for the wind arrow and its speed */
    lv_obj_set_pos(rwy_obj, RADAR_CX - 112, RADAR_CY - 112);
    lv_obj_clear_flag(rwy_obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(rwy_obj, rwy_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
}

/* The aircraft table (traffic.h): used by the radar below and the list further down. */
aircraft_t traffic[TRAFFIC_MAX];
size_t traffic_n;
int selected = -1;                       /* index into traffic[], -1 = none */

/* --- Aircraft on the radar ----------------------------------------------------------
 * Each aircraft is a small box holding a triangle (pointing along its track),
 * a callsign label, and a red dot used instead when it is beyond the range.
 * The boxes live in a transparent 480 x 480 layer over the canvas and sweep,
 * which also clips anything that would spill into the list pane.
 *
 * Ticket 13:
 *  - An aircraft KEEPS its blip from one update to the next (matched by its
 *    hex code), even though the list re-sorts every 5 s. Only newcomers and
 *    leavers change blips.
 *  - A blip changes only what changed (position, colour, text, ...). Every
 *    change makes LVGL repaint that spot, and with more than 32 spots in one
 *    frame LVGL gives up and repaints the whole screen.
 *  - Between updates each aircraft glides along its track (dead reckoning).
 *  - The sweep lights each aircraft up as it passes; it dims over 2 seconds. */
#define BLIP_C 15                                 /* icon centre inside its box */
#define BLIP_W 150                                /* box width: icon + callsign  */
#define DR_MAX_S 15                               /* never guess further ahead than STALE */
typedef struct {
    lv_obj_t  *box, *icon, *label, *dot;
    lv_point_t pts[5];                            /* the icon's outline: lv_line keeps a pointer */
    char       hex[7];                            /* which aircraft it shows; "" = free */
    int        ac;                                /* where that aircraft is in traffic[]; -1 = none */
    /* What is on the screen now, so that only changes are made: */
    bool       shown, fresh, inside, flip, sel;
    lv_coord_t x, y;
    float      brg;                               /* its bearing on screen, for the glow */
    int        track, cat;                        /* track and category drawn (ticket 17) */
    uint32_t   col;
    char       text[sizeof(traffic[0].callsign)];
    uint8_t    glow;                              /* 0 bright, 1 fading, 2 dim */
    int64_t    lit_us;                            /* when the sweep last passed over it */
    lv_coord_t tw;                                /* callsign width in pixels */
    bool       crowded, label_on;                 /* label hidden to avoid an overlap? */
    uint8_t    waits;                             /* turns its label has waited */
} blip_t;
static blip_t blips[TRAFFIC_MAX];
static lv_obj_t *radar_layer;
int64_t fix_us;              /* when the current positions arrived; 0 = demo (no gliding) */

/* Colour by altitude (the spec, from mianos/adsb-monitor). Emergencies win.
 * Ticket 17: OGN traffic (gliders, mostly below 8,000 ft) gets finer bands,
 * and grey when it isn't moving (parked at the airfield).                */
lv_color_t altitude_color(const aircraft_t *a)
{
    if (traffic_is_emergency(a)) return lv_palette_main(LV_PALETTE_RED);
    if (a->on_ground)            return lv_palette_main(LV_PALETTE_GREY);
    if (a->source == AC_SOURCE_OGN) {
        if (a->gs_kt < 5)        return lv_palette_main(LV_PALETTE_GREY);
        if (a->alt_ft < 1500)    return lv_palette_main(LV_PALETTE_ORANGE);
        if (a->alt_ft < 3000)    return lv_palette_main(LV_PALETTE_YELLOW);
        if (a->alt_ft < 5000)    return lv_palette_main(LV_PALETTE_GREEN);
        if (a->alt_ft < 8000)    return lv_palette_main(LV_PALETTE_BLUE);
        return lv_palette_main(LV_PALETTE_PURPLE);
    }
    if (a->alt_ft < 2000)        return lv_palette_main(LV_PALETTE_ORANGE);
    if (a->alt_ft < 10000)       return lv_palette_main(LV_PALETTE_YELLOW);
    if (a->alt_ft < 20000)       return lv_palette_main(LV_PALETTE_GREEN);
    if (a->alt_ft < 30000)       return lv_palette_main(LV_PALETTE_BLUE);
    return lv_palette_main(LV_PALETTE_PURPLE);
}

/* The icon's outline; returns how many points. Powered: a triangle, nose
 * 11 px ahead along the track, tail corners 9 px back. Ticket 17, gliders
 * (category 1): long straight wings across the track, and a fuselage.   */
static int icon_points(lv_point_t *p, float track_deg, int category)
{
    float t = track_deg * (float)M_PI / 180.0f;
    float fx = sinf(t), fy = -cosf(t);             /* forward, on screen */
    if (category == 1) {
        const float pts[5][2] = { { 0, -12 }, { 0, 12 }, { 0, 0 }, { 6, 0 }, { -10, 0 } };   /* {forward, right} */
        for (int i = 0; i < 5; i++) {               /* wing tip, wing tip, centre, nose, tail */
            p[i].x = BLIP_C + (lv_coord_t)lroundf(pts[i][0] * fx - pts[i][1] * fy);
            p[i].y = BLIP_C + (lv_coord_t)lroundf(pts[i][0] * fy + pts[i][1] * fx);
        }
        return 5;
    }
    const float ang[3] = { track_deg, track_deg + 145.0f, track_deg - 145.0f };
    const int   len[3] = { 11, 9, 9 };
    for (int i = 0; i < 3; i++) {
        float r = ang[i] * (float)M_PI / 180.0f;
        p[i].x = BLIP_C + (lv_coord_t)lroundf(len[i] * sinf(r));
        p[i].y = BLIP_C - (lv_coord_t)lroundf(len[i] * cosf(r));
    }
    p[3] = p[0];                                   /* close the outline */
    return 4;
}

static void blip_clicked_cb(lv_event_t *e)
{
    const blip_t *b = &blips[(int)(intptr_t)lv_event_get_user_data(e)];
    if (b->ac >= 0) select_aircraft(b->ac);
}

/* Where is this aircraft now? Its last report, moved on along its track at
 * its ground speed for as long as the report is old: the time since it
 * arrived, plus how old it already was then (pos_age_s). Demo traffic and
 * aircraft on the ground stay put.                                        */
static void dr_position(const aircraft_t *a, int64_t now, double *lat, double *lon)
{
    *lat = a->lat;
    *lon = a->lon;
    if (fix_us == 0 || a->on_ground || a->gs_kt == 0) return;
    float secs = (now - fix_us) / 1e6f + a->pos_age_s;
    if (secs > DR_MAX_S) secs = DR_MAX_S;
    geo_move(a->lat, a->lon, a->track_deg, a->gs_kt * secs / 3600.0f, lat, lon);   /* knots x hours = nm */
}

/* --- The halo (lesson 19; ticket 21, stage 3: twice the icon) ------------------------
 * One halo, shared: only one aircraft is selected at a time. It lives on the
 * radar layer, not inside an aircraft's 30 px box (which would clip it), and
 * is made before the aircraft, so it sits under them. 44 px across, about
 * twice the icon: 20% over the whole circle, 25% more over the middle 30 px,
 * so it fades towards the edge. It follows its aircraft as it moves.       */
#define HALO_D 44
static lv_obj_t *halo;
static lv_coord_t halo_x = -1000, halo_y = -1000;
static uint32_t halo_col;

static void halo_create(void)
{
    halo = lv_obj_create(radar_layer);
    lv_obj_remove_style_all(halo);
    lv_obj_set_size(halo, HALO_D, HALO_D);
    lv_obj_set_style_radius(halo, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(halo, LV_OPA_20, 0);
    lv_obj_clear_flag(halo, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);   /* taps reach the aircraft */
    lv_obj_add_flag(halo, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *core = lv_obj_create(halo);
    lv_obj_remove_style_all(core);
    lv_obj_set_size(core, 30, 30);
    lv_obj_center(core);
    lv_obj_set_style_radius(core, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(core, LV_OPA_30, 0);
    lv_obj_clear_flag(core, LV_OBJ_FLAG_CLICKABLE);
}

/* Put the halo on blip b (centred on its icon, in its colour); only what changed. */
static void halo_follow(const blip_t *b)
{
    lv_coord_t x = b->x + (b->flip ? BLIP_W - 2 * BLIP_C : 0) + BLIP_C - HALO_D / 2;
    lv_coord_t y = b->y + BLIP_C - HALO_D / 2;
    if (x != halo_x || y != halo_y) { lv_obj_set_pos(halo, x, y); halo_x = x; halo_y = y; }
    if (b->col != halo_col) {
        lv_color_t c = lv_color_hex(b->col & 0xFFFFFF);
        lv_obj_set_style_bg_color(halo, c, 0);
        lv_obj_set_style_bg_color(lv_obj_get_child(halo, 0), c, 0);
        halo_col = b->col;
    }
}

/* After a selection change, or everything moved: on the selected one, or hidden. */
static void halo_update(void)
{
    if (halo == NULL) return;
    for (int s = 0; s < TRAFFIC_MAX; s++) {
        if (blips[s].shown && blips[s].sel) {
            halo_follow(&blips[s]);
            lv_obj_clear_flag(halo, LV_OBJ_FLAG_HIDDEN);
            return;
        }
    }
    lv_obj_add_flag(halo, LV_OBJ_FLAG_HIDDEN);
}

/* The selected aircraft gets a thicker outline (and the halo, above). */
static void blip_select_state(blip_t *b)
{
    bool sel = b->ac >= 0 && b->ac == selected;
    if (!b->fresh && sel == b->sel) return;
    lv_obj_set_style_line_width(b->icon, sel ? 4 : 3, 0);
    if (sel) lv_obj_move_foreground(b->box);      /* on top of its neighbours */
    b->sel = sel;
}

/* --- Trails ------------------------------------------------------------------------
 * A breadcrumb trail behind each aircraft: where it was over the last 3
 * minutes, one point every 10 s, fading with age (the spec). Trails are kept
 * by hex code, in PSRAM, so an aircraft keeps its trail when the list
 * re-sorts; a trail is forgotten 60 s after its aircraft was last seen.
 * Each trail is three lines: older (faint), newer, and a short tip from the
 * newest point to where the aircraft is now. Mostly only the tip changes.
 * Lesson from the sweep: an lv_line's area runs from its own top-left corner
 * to its furthest point, so each line is placed AT the corner of its points,
 * with the points measured from there. LVGL then repaints just that box. */
#define TRAIL_POINTS    18                        /* 3 minutes ...          */
#define TRAIL_STEP_S    10                        /* ... one point every 10 s */
#define TRAIL_SLOTS     40                        /* more than 30: aircraft come and go */
#define TRAIL_FORGET_S  60                        /* spec: forget after 60 s unseen */
#define TRAIL_PIECE_MAX (TRAIL_POINTS / 2 + 1)
typedef struct {
    char    hex[7];                               /* "" = free */
    uint8_t n;                                    /* points stored, oldest first */
    int64_t added_us, seen_us;
    double  lat[TRAIL_POINTS], lon[TRAIL_POINTS];
} trail_t;
typedef struct {
    lv_obj_t  *line;
    lv_point_t pts[TRAIL_PIECE_MAX];              /* lv_line keeps a pointer: kept here */
    uint8_t    n;                                 /* 0 = hidden */
    lv_coord_t x, y;
    uint32_t   col;
    lv_opa_t   opa;
} trail_piece_t;
static trail_t *trails;                           /* TRAIL_SLOTS, in PSRAM */
static trail_piece_t (*trail_lines)[3];           /* 3 per blip, in PSRAM */

static trail_t *trail_find(const char *hex)
{
    for (int k = 0; trails && hex[0] && k < TRAIL_SLOTS; k++) {
        if (strcmp(trails[k].hex, hex) == 0) return &trails[k];
    }
    return NULL;
}

/* A new batch arrived: every aircraft adds a point if its last is 10 s old;
 * trails of aircraft not seen for 60 s are forgotten.                     */
void trails_update(int64_t now)
{
    if (trails == NULL) return;
    for (size_t i = 0; i < traffic_n; i++) {
        const aircraft_t *a = &traffic[i];
        trail_t *t = trail_find(a->hex);
        if (t == NULL) {                          /* new: a free slot, or the stalest one */
            t = &trails[0];
            for (int k = 0; k < TRAIL_SLOTS; k++) {
                if (trails[k].hex[0] == '\0') {
                    t = &trails[k];
                    break;
                }
                if (trails[k].seen_us < t->seen_us) t = &trails[k];
            }
            memset(t, 0, sizeof(*t));
            memcpy(t->hex, a->hex, sizeof(t->hex));
        }
        t->seen_us = now;
        if (t->n > 0 && now - t->added_us < TRAIL_STEP_S * 1000000LL) continue;
        if (t->n == TRAIL_POINTS) {               /* full: the oldest point drops off */
            memmove(t->lat, t->lat + 1, (TRAIL_POINTS - 1) * sizeof(double));
            memmove(t->lon, t->lon + 1, (TRAIL_POINTS - 1) * sizeof(double));
            t->n--;
        }
        t->lat[t->n] = a->lat;
        t->lon[t->n] = a->lon;
        t->n++;
        t->added_us = now;
    }
    for (int k = 0; k < TRAIL_SLOTS; k++) {
        if (trails[k].hex[0] && now - trails[k].seen_us > TRAIL_FORGET_S * 1000000LL) {
            trails[k].hex[0] = '\0';
            trails[k].n = 0;
        }
    }
}

/* Where (lat, lon) is on the radar, in pixels; false if beyond the range. */
static bool radar_xy(double lat, double lon, lv_point_t *p)
{
    float dist, brg;
    geo_flat(centre->lat, centre->lon, lat, lon, &dist, &brg);
    float range = RANGES_NM[range_idx];
    radar_point(LV_MIN(dist, range) / range * RADAR_R, brg, p);
    return dist <= range;
}

/* Set one trail line to these screen points (hide it if fewer than 2),
 * changing only what changed.                                            */
static void trail_piece_set(trail_piece_t *tp, const lv_point_t *p, int n, lv_color_t col, lv_opa_t opa)
{
    if (n < 2) {
        if (tp->n) {
            lv_obj_add_flag(tp->line, LV_OBJ_FLAG_HIDDEN);
            tp->n = 0;
        }
        return;
    }
    lv_coord_t x = p[0].x, y = p[0].y;           /* the box's top-left corner ... */
    for (int i = 1; i < n; i++) {
        x = LV_MIN(x, p[i].x);
        y = LV_MIN(y, p[i].y);
    }
    x -= 2;                                       /* ... with room for the line's width */
    y -= 2;
    lv_point_t rel[TRAIL_PIECE_MAX];
    for (int i = 0; i < n; i++) {
        rel[i].x = p[i].x - x;                    /* points measured from the corner */
        rel[i].y = p[i].y - y;
    }
    if (n != tp->n || x != tp->x || y != tp->y || memcmp(rel, tp->pts, n * sizeof(lv_point_t)) != 0) {
        if (tp->n == 0) lv_obj_clear_flag(tp->line, LV_OBJ_FLAG_HIDDEN);
        memcpy(tp->pts, rel, n * sizeof(lv_point_t));
        lv_obj_set_pos(tp->line, x, y);
        lv_line_set_points(tp->line, tp->pts, n);
        tp->n = n;
        tp->x = x;
        tp->y = y;
    }
    if (lv_color_to32(col) != tp->col) {
        lv_obj_set_style_line_color(tp->line, col, 0);
        tp->col = lv_color_to32(col);
    }
    if (opa != tp->opa) {
        lv_obj_set_style_line_opa(tp->line, opa, 0);
        tp->opa = opa;
    }
}

/* Draw blip s's trail up to 'now_pt' (where the aircraft is drawn now).
 * Only the part inside the range ring is drawn; none for edge dots.      */
static void trail_show(int s, const lv_point_t *now_pt, bool inside, lv_color_t col)
{
    if (trail_lines == NULL) return;
    const trail_t *t = (inside && blips[s].ac >= 0) ? trail_find(blips[s].hex) : NULL;
    lv_point_t q[TRAIL_POINTS];
    int m = 0;                                    /* points inside the ring, oldest first */
    if (t) {
        int j = t->n;
        while (j > 0 && radar_xy(t->lat[j - 1], t->lon[j - 1], &q[j - 1])) j--;   /* newest back */
        m = t->n - j;
        memmove(q, q + j, m * sizeof(lv_point_t));
    }
    int half = (m - 1) / 2;                       /* older: 0..half, newer: half..m-1 */
    trail_piece_set(&trail_lines[s][0], q, m >= 2 ? half + 1 : 0, col, LV_OPA_30);
    trail_piece_set(&trail_lines[s][1], q + half, m >= 2 ? m - half : 0, col, LV_OPA_50);
    lv_point_t tip[2];
    if (m >= 1) {
        tip[0] = q[m - 1];
        tip[1] = *now_pt;
    }
    trail_piece_set(&trail_lines[s][2], tip, m >= 1 ? 2 : 0, col, LV_OPA_50);
}

static void trails_create(void)
{
    trails = heap_caps_calloc(TRAIL_SLOTS, sizeof(trail_t), MALLOC_CAP_SPIRAM);
    trail_lines = heap_caps_calloc(TRAFFIC_MAX, sizeof(*trail_lines), MALLOC_CAP_SPIRAM);
    if (trails == NULL || trail_lines == NULL) {
        ESP_LOGE(TAG, "No PSRAM for trails: running without them");
        free(trails);
        free(trail_lines);
        trails = NULL;
        trail_lines = NULL;
        return;
    }
    for (int s = 0; s < TRAFFIC_MAX; s++) {
        for (int k = 0; k < 3; k++) {
            lv_obj_t *l = lv_line_create(radar_layer);   /* before the blips: underneath them */
            lv_obj_clear_flag(l, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_line_width(l, 2, 0);
            lv_obj_set_style_line_rounded(l, true, 0);
            trail_lines[s][k].line = l;
        }
    }
}

/* The label is shown when the aircraft is inside the ring and not crowded out. */
static void blip_label_state(blip_t *b)
{
    bool on = b->inside && !b->crowded;
    if (!b->fresh && on == b->label_on) return;
    if (on) lv_obj_clear_flag(b->label, LV_OBJ_FLAG_HIDDEN);
    else    lv_obj_add_flag(b->label, LV_OBJ_FLAG_HIDDEN);
    b->label_on = on;
}

/* Show blip 's' where its aircraft is now (or hide it if it is free),
 * changing only what changed.                                              */
static void blip_show(int s, int64_t now)
{
    blip_t *b = &blips[s];
    if (radar_layer == NULL) return;
    if (b->ac < 0) {
        if (b->shown) {
            lv_obj_add_flag(b->box, LV_OBJ_FLAG_HIDDEN);
            b->shown = false;
        }
        trail_show(s, NULL, false, lv_color_black());   /* and its trail */
        return;
    }
    const aircraft_t *a = &traffic[b->ac];
    double lat, lon;
    float dist, brg;
    dr_position(a, now, &lat, &lon);
    geo_flat(centre->lat, centre->lon, lat, lon, &dist, &brg);
    float range = RANGES_NM[range_idx];
    bool inside = dist <= range;
    lv_point_t p;
    radar_point(inside ? dist / range * RADAR_R : RADAR_R, brg, &p);   /* nm -> pixels */
    b->brg = brg;

    bool flip = p.x > RADAR_SIZE - BLIP_W;       /* near the right edge: label on the left */
    int icon_x = flip ? BLIP_W - 2 * BLIP_C : 0; /* icon's place inside the box */
    if (b->fresh || flip != b->flip) {
        lv_obj_set_pos(b->icon, icon_x, 0);
        lv_obj_set_pos(b->dot, icon_x + BLIP_C - 5, BLIP_C - 5);
        lv_obj_set_pos(b->label, flip ? 0 : 2 * BLIP_C + 2, 3);
        lv_obj_set_style_text_align(b->label, flip ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_LEFT, 0);
        b->flip = flip;
    }
    lv_coord_t x = p.x - icon_x - BLIP_C, y = p.y - BLIP_C;
    if (b->fresh || x != b->x || y != b->y) {    /* most of the time: only this */
        lv_obj_set_pos(b->box, x, y);
        b->x = x;
        b->y = y;
    }
    if (b->fresh || inside != b->inside) {
        if (inside) {
            lv_obj_clear_flag(b->icon, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(b->dot, LV_OBJ_FLAG_HIDDEN);
        } else {                                   /* beyond range: red dot on the edge */
            lv_obj_add_flag(b->icon, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(b->dot, LV_OBJ_FLAG_HIDDEN);
        }
        b->inside = inside;
    }
    blip_label_state(b);
    if (b->sel && halo && !b->fresh) halo_follow(b);   /* stage 3: the halo goes with it */
    if (inside) {
        lv_color_t col = altitude_color(a);
        if (b->fresh || a->track_deg != b->track || a->category != b->cat) {
            int np = icon_points(b->pts, a->track_deg, a->category);
            lv_line_set_points(b->icon, b->pts, np);
            b->track = a->track_deg;
            b->cat = a->category;
        }
        if (b->fresh || lv_color_to32(col) != b->col) {
            lv_obj_set_style_line_color(b->icon, col, 0);
            lv_obj_set_style_text_color(b->label, col, 0);
            b->col = lv_color_to32(col);
        }
        if (b->fresh || strcmp(a->callsign, b->text) != 0) {
            lv_label_set_text(b->label, a->callsign);
            strlcpy(b->text, a->callsign, sizeof(b->text));
            lv_point_t size;                       /* its width, for the overlap check */
            lv_txt_get_size(&size, a->callsign, FONT_PANE, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            b->tw = size.x;
        }
    }
    trail_show(s, &p, inside, altitude_color(a));
    blip_select_state(b);
    if (!b->shown) {
        lv_obj_clear_flag(b->box, LV_OBJ_FLAG_HIDDEN);
        b->shown = true;
    }
    b->fresh = false;
}

/* Give every aircraft in traffic[] a blip. Aircraft already on the radar keep
 * theirs (same hex code), whatever their new place in the list; newcomers
 * take a free blip; blips of aircraft that have gone become free.          */
void blips_assign(void)
{
    bool has_blip[TRAFFIC_MAX] = { false };
    for (int s = 0; s < TRAFFIC_MAX; s++) {
        blip_t *b = &blips[s];
        b->ac = -1;
        for (size_t i = 0; b->hex[0] && i < traffic_n; i++) {
            if (!has_blip[i] && strcmp(traffic[i].hex, b->hex) == 0) {
                b->ac = (int)i;                    /* same aircraft, maybe a new row */
                has_blip[i] = true;
                break;
            }
        }
        if (b->ac < 0) b->hex[0] = '\0';           /* it has gone: the blip is free */
    }
    int s = 0;
    for (size_t i = 0; i < traffic_n; i++) {
        if (has_blip[i]) continue;
        while (s < TRAFFIC_MAX && blips[s].ac >= 0) s++;   /* the next free blip */
        if (s == TRAFFIC_MAX) break;                       /* can't happen: 30 and 30 */
        blip_t *b = &blips[s];
        b->ac = (int)i;
        memcpy(b->hex, traffic[i].hex, sizeof(b->hex));
        b->fresh = true;                           /* a different aircraft: set everything */
        b->glow = UINT8_MAX;
        b->lit_us = 0;
        b->crowded = false;
        b->waits = 0;
    }
}

/* Selection changed: update the (at most two) blips whose state differs. */
void blips_highlight(void)
{
    for (int s = 0; s < TRAFFIC_MAX && radar_layer; s++) {
        if (blips[s].shown) blip_select_state(&blips[s]);
    }
    halo_update();                                 /* stage 3 */
}

/* The sweep lights an aircraft up as it passes over it; it dims over 2 s.
 * Called every sweep frame. Only blips whose step changes are touched: a
 * spot or two per frame.                                                  */
static const lv_opa_t GLOW_OPA[] = { LV_OPA_COVER, LV_OPA_80, LV_OPA_60 };

static void blips_glow(int64_t now, bool sweep_running)
{
    for (int s = 0; s < TRAFFIC_MAX && radar_layer; s++) {
        blip_t *b = &blips[s];
        if (!b->shown) continue;
        uint8_t g = 0;                             /* no sweep, or selected: always bright */
        if (sweep_running && !b->sel) {
            float behind = fmodf(sweep_deg - b->brg + 360.0f, 360.0f);  /* degrees since the beam passed */
            if (behind < SWEEP_STEP_DEG) b->lit_us = now;               /* it just did */
            int64_t age = now - b->lit_us;
            g = age < 1000000 ? 0 : age < 2000000 ? 1 : 2;
        }
        if (g == b->glow) continue;
        lv_obj_set_style_line_opa(b->icon, GLOW_OPA[g], 0);
        lv_obj_set_style_text_opa(b->label, GLOW_OPA[g], 0);
        lv_obj_set_style_bg_opa(b->dot, GLOW_OPA[g], 0);
        b->glow = g;
    }
}

void blips_create(void)
{
    radar_layer = lv_obj_create(lv_scr_act());
    lv_obj_remove_style_all(radar_layer);
    lv_obj_set_pos(radar_layer, 0, 0);
    lv_obj_set_size(radar_layer, RADAR_SIZE, RADAR_SIZE);
    lv_obj_clear_flag(radar_layer, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    trails_create();                                  /* first, so trails sit under the aircraft */
    halo_create();                                    /* stage 3: then the halo, still under them */
    for (int i = 0; i < TRAFFIC_MAX; i++) {          /* all 30, so live data can fill them */
        blip_t *b = &blips[i];
        b->ac = -1;
        b->fresh = true;
        b->glow = UINT8_MAX;
        b->box = lv_obj_create(radar_layer);
        lv_obj_remove_style_all(b->box);
        lv_obj_set_size(b->box, BLIP_W, 2 * BLIP_C);
        lv_obj_clear_flag(b->box, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(b->box, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);  /* hidden until used */
        lv_obj_add_event_cb(b->box, blip_clicked_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        b->icon = lv_line_create(b->box);
        lv_obj_set_style_line_width(b->icon, 3, 0);
        lv_obj_set_style_line_rounded(b->icon, true, 0);
        b->label = lv_label_create(b->box);
        lv_obj_set_style_text_font(b->label, FONT_PANE, 0);
        lv_obj_set_width(b->label, BLIP_W - 2 * BLIP_C - 4);
        lv_label_set_long_mode(b->label, LV_LABEL_LONG_CLIP);
        b->dot = lv_obj_create(b->box);
        lv_obj_remove_style_all(b->dot);
        lv_obj_set_size(b->dot, 10, 10);
        lv_obj_set_style_radius(b->dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(b->dot, lv_palette_main(LV_PALETTE_RED), 0);
        lv_obj_set_style_bg_opa(b->dot, LV_OPA_COVER, 0);
    }
}

/* Everything again, e.g. after the range or the centre changed. */
void blips_place(void)
{
    if (radar_layer == NULL) return;
    blips_assign();
    int64_t now = esp_timer_get_time();
    for (int s = 0; s < TRAFFIC_MAX; s++) {
        blips[s].fresh = true;
        blip_show(s, now);
    }
    halo_update();                                 /* stage 3 */
}

/* Gliding: every 100 ms (MOTION_TICK_MS), the next 3 blips move to where their
 * aircraft is now. Each blip moves once a second, and each refresh has only a
 * few changed spots (LVGL redraws every 30 ms). A blip whose pixel position
 * hasn't changed costs nothing: at 100 nm range a jet moves a pixel every 3 s. */
#define MOTION_PER_TICK 3

void motion_timer_cb(lv_timer_t *t)
{
    static int next;
    int64_t now = esp_timer_get_time();
    for (int k = 0; k < MOTION_PER_TICK; k++) {
        blip_show(next, now);
        next = (next + 1) % TRAFFIC_MAX;
    }
}

/* Labels that would overlap take turns (the spec: label-collision cycling).
 * Every 3 s (DECLUTTER_MS): the selected aircraft's label first, then the
 * others, those that have waited longest first. A label that would overlap one
 * already placed is hidden this time, and so gets priority next time.       */
static bool areas_overlap(const lv_area_t *a, const lv_area_t *b)
{
    return a->x1 <= b->x2 && b->x1 <= a->x2 && a->y1 <= b->y2 && b->y1 <= a->y2;
}

void declutter_timer_cb(lv_timer_t *t)
{
    int order[TRAFFIC_MAX], n = 0;
    for (int s = 0; s < TRAFFIC_MAX; s++) {
        if (blips[s].shown && blips[s].inside) order[n++] = s;
    }
    for (int i = 1; i < n; i++) {                  /* sort: selected, then longest wait */
        int s = order[i], j = i;
        int key = blips[s].sel ? 1000 : blips[s].waits;
        while (j > 0 && (blips[order[j - 1]].sel ? 1000 : blips[order[j - 1]].waits) < key) {
            order[j] = order[j - 1];
            j--;
        }
        order[j] = s;
    }
    lv_area_t placed[TRAFFIC_MAX];
    int np = 0;
    for (int k = 0; k < n; k++) {
        blip_t *b = &blips[order[k]];
        lv_area_t r;                               /* where its text is on the screen */
        r.x1 = b->x + (b->flip ? (BLIP_W - 2 * BLIP_C - 4) - b->tw : 2 * BLIP_C + 2);
        r.y1 = b->y + 3;
        r.x2 = r.x1 + b->tw + 2;                   /* + a 2 px gap */
        r.y2 = r.y1 + 24;
        bool clash = false;
        for (int j = 0; j < np && !clash; j++) clash = areas_overlap(&r, &placed[j]);
        b->crowded = clash;
        if (clash) {
            if (b->waits < UINT8_MAX) b->waits++;
        } else {
            b->waits = 0;
            placed[np++] = r;
        }
        blip_label_state(b);
    }
}

void show_range(void)
{
    lv_label_set_text_fmt(range_btn_label, "%u nm", RANGES_NM[range_idx]);
    radar_draw_background();                                 /* ring distances change with range */
    blips_place();                                           /* and so does where everyone sits */
    adsb_refresh_now();                                      /* and the fetch radius: ask now */
}

void range_btn_cb(lv_event_t *e)           /* tap: next range, remember it */
{
    range_idx = (range_idx + 1) % RANGE_COUNT;
    show_range();
    settings_save_u8("rng", range_idx);
}
