/*
 * Mom's Radar · the Where's Gary? window, and the "Gary is flying" question.
 *
 *   Gary is flying!                                 (or: Gary's last flight)
 *   In the Pipistrel N40CQ over New York, near Saratoga County Airport.
 *   +--------------------------------------------------------+
 *   |  the map: coast, lakes, rivers, state lines and   [ + ] |
 *   |  their codes (NY, VT), towns, airports, the track [ - ] |
 *   |  so far, and where Gary is now                          |
 *   +--------------------------------------------------------+
 *   3,200 feet up at 70 mph. Flying for 25 minutes.
 *   It's 2:15 pm in New York. 3,280 miles from you.
 *
 * When either aircraft takes off and another window is showing, a question
 * covers the screen: "Gary is flying! Would you like to see?" with two big
 * buttons, "Yes, show me" and "Not now" (asks again in an hour while the
 * flight goes on). Never at night while the night clock shows.
 *
 * The map is always centred on Gary, far enough out to show the whole
 * flight round him. + and - zoom in and out (up to the whole Northeast);
 * it goes back to the whole flight whenever the window is opened again,
 * and after 2 minutes without a touch.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "gary.h"
#include "geo.h"
#include "map_data.h"
#include "ui.h"

static const char *TAG = "garyui";

#define MAP_W   WIN_W
#define MAP_H   286
#define MAP_Y   112
#define HOME_LAT 52.41                       /* Solihull: for "3,270 miles from you" */
#define HOME_LON -1.78
#define BASE_CODE "KALB"                     /* Albany International: the map before any flight */
#define BASE_LAT 42.7483
#define BASE_LON -73.8017
#define C_TRACK  lv_color_hex(0xffa040)
#define C_WATER  lv_color_hex(0x4fc3f7)
#define SNOOZE_S 3600
#define ZOOM_IN_MAX   3                      /* 8 times closer than the whole flight */
#define ZOOM_OUT_MAX  4                      /* 16 times further out */
#define ZOOM_BACK_MS  (2 * 60 * 1000)        /* untouched this long: back to the whole flight */
#define ZB_SIZE  64                          /* the + and - buttons, at the map's right edge */
#define ZB_X     (MAP_W - ZB_SIZE - 8)
#define ZB_GAP   32                          /* between + and -: room for a finger */
#define ZB_BOTTOM (8 + 2 * ZB_SIZE + ZB_GAP)  /* the - button's bottom, from the map's top */

static gary_t *g;                            /* in PSRAM: the latest copy */
static lv_obj_t *title_l, *line_l, *info1_l, *info2_l, *map_canvas, *zoom_in_b, *zoom_out_b;
static lv_color_t *map_buf;
static bool map_dirty = true;
static int zoom;                             /* 0 the whole flight; + closer, - further out */

/* --- Words ----------------------------------------------------------------------------- */

/* The nearest airport worth naming: a big one within 20 nm, else any within
 * 30 nm. "" over open country. */
static const airport_t *airport_near(double lat, double lon, float *nm_out)
{
    const airport_t *best = NULL, *any = NULL;
    float best_nm = 20, any_nm = 30;
    for (size_t i = 0; i < AIRPORT_COUNT; i++) {
        const airport_t *a = &AIRPORTS[i];
        if (fabs(a->lat - lat) > 0.6) continue;              /* quick: about 36 nm */
        float d, b;
        geo_flat(lat, lon, a->lat, a->lon, &d, &b);
        if (a->rank <= 1 && d < best_nm) { best = a; best_nm = d; }
        if (d < any_nm) { any = a; any_nm = d; }
    }
    if (any && (any_nm < 3 || !best)) { best = any; best_nm = any_nm; }   /* right at one, or nothing bigger */
    if (nm_out) *nm_out = best ? best_nm : 999;
    return best;
}

static void duration(char *out, size_t len, uint32_t s)
{
    unsigned h = s / 3600, m = (s % 3600 + 30) / 60;
    if (m == 60) { h++; m = 0; }
    if (h == 0) snprintf(out, len, "%u minute%s", m, m == 1 ? "" : "s");
    else if (m == 0) snprintf(out, len, "%u hour%s", h, h == 1 ? "" : "s");
    else snprintf(out, len, "%u hour%s %u minute%s", h, h == 1 ? "" : "s", m, m == 1 ? "" : "s");
}

/* The day in her words: "today", "yesterday", or "on Sunday 13 December". */
static void which_day(char *out, size_t len, time_t when)
{
    time_t now = time(NULL);
    struct tm a, b;
    localtime_r(&when, &a);
    localtime_r(&now, &b);
    time_t y = now - 86400;
    struct tm c;
    localtime_r(&y, &c);
    if (a.tm_year == b.tm_year && a.tm_yday == b.tm_yday) snprintf(out, len, "today");
    else if (a.tm_year == c.tm_year && a.tm_yday == c.tm_yday) snprintf(out, len, "yesterday");
    else snprintf(out, len, "on %s %d %s", DAYS[a.tm_wday], a.tm_mday, MONTHS[a.tm_mon]);
}

static void with_commas(char *out, size_t len, long v)
{
    if (v >= 1000) snprintf(out, len, "%ld,%03ld", v / 1000, v % 1000);
    else snprintf(out, len, "%ld", v);
}

/* --- The map --------------------------------------------------------------------------- */
typedef struct { double lat0, lon0, ppd_lat, ppd_lon; } view_t;   /* top-left corner, pixels a degree */

static bool to_px(const view_t *v, double lat, double lon, lv_point_t *p)
{
    double x = (lon - v->lon0) * v->ppd_lon, y = (v->lat0 - lat) * v->ppd_lat;
    bool near = x > -2000 && x < MAP_W + 2000 && y > -2000 && y < MAP_H + 2000;
    if (x < -4000) x = -4000; else if (x > 4000) x = 4000;
    if (y < -4000) y = -4000; else if (y > 4000) y = 4000;
    p->x = (lv_coord_t)lround(x);
    p->y = (lv_coord_t)lround(y);
    return near;
}

#define RUN_MAX 256
static lv_point_t run[RUN_MAX];

static void draw_run(int n, const lv_draw_line_dsc_t *d)
{
    if (n >= 2) lv_canvas_draw_line(map_canvas, run, n, d);
}

/* One outline, in runs of points near the view (far parts are skipped). */
static void draw_outline(const view_t *v, const map_line_t *l, const lv_draw_line_dsc_t *d)
{
    int n = 0;
    for (uint16_t k = 0; k < l->n; k++) {
        const map_pt_t *q = &MAP_PTS[l->first + k];
        lv_point_t p;
        bool near = to_px(v, q->lat / 1e4, q->lon / 1e4, &p);
        if (!near) {                                         /* end the run here (with this point) */
            if (n) { run[n++] = p; draw_run(n, d); n = 0; }
            run[0] = p;                                      /* it may start the next one */
            n = 1;
            continue;
        }
        if (n == RUN_MAX) { draw_run(n, d); run[0] = run[n - 1]; n = 1; }
        run[n++] = p;
    }
    draw_run(n, d);
}

/* Is this label's box free (inside the map, clear of the buttons and the others)? */
#define LABELS_MAX 24
static lv_area_t used[LABELS_MAX];
static int nu;

static bool label_free(const lv_area_t *b)
{
    if (b->x1 < 0 || b->y1 < 0 || b->x2 > MAP_W || b->y2 > MAP_H) return false;
    if (b->x2 > ZB_X - 4 && b->y1 < ZB_BOTTOM + 8) return false;            /* the zoom buttons */
    for (int k = 0; k < nu; k++)
        if (b->x1 <= used[k].x2 && used[k].x1 <= b->x2 && b->y1 <= used[k].y2 && used[k].y1 <= b->y2) return false;
    return true;
}

/* A dot and a name beside it (right, left, below or above), if there's room anywhere. */
static bool place_label(lv_point_t p, const char *name, const lv_font_t *font, lv_color_t col,
                        int dot_r, int gap)
{
    if (nu == LABELS_MAX) return false;
    lv_point_t sz;
    lv_txt_get_size(&sz, name, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    int h = sz.y / 2, w = sz.x + 2;
    const lv_area_t tries[4] = {                                   /* right, left, below, above */
        { p.x + gap, p.y - h, p.x + gap + w, p.y + h },
        { p.x - gap - w, p.y - h, p.x - gap, p.y + h },
        { p.x - w / 2, p.y + dot_r + 2, p.x + w / 2, p.y + dot_r + 2 + sz.y },
        { p.x - w / 2, p.y - dot_r - 2 - sz.y, p.x + w / 2, p.y - dot_r - 2 },
    };
    int k = 0;
    while (k < 4 && !label_free(&tries[k])) k++;
    if (k == 4) return false;
    const lv_area_t box = tries[k];
    lv_draw_rect_dsc_t dot;
    lv_draw_rect_dsc_init(&dot);
    dot.radius = LV_RADIUS_CIRCLE;
    dot.bg_color = col;
    lv_canvas_draw_rect(map_canvas, p.x - dot_r, p.y - dot_r, 2 * dot_r + 1, 2 * dot_r + 1, &dot);
    lv_draw_label_dsc_t t;
    lv_draw_label_dsc_init(&t);
    t.font = font;
    t.color = col;
    lv_canvas_draw_text(map_canvas, box.x1, box.y1, sz.x + 2, &t, name);
    used[nu++] = box;
    return true;
}

/* An aeroplane at the head of the track, pointing the way it was going
 * (from the last point at least 8 px back): a glider for N177RF, a
 * motor-glider (with a propeller) for the Pipistrel and anything else.
 * Filled pieces with a white edge round them; a dot if there's no
 * direction. Gary chose these two from six on 15 Dec.                   */
typedef struct { float f, r; } fr_t;                            /* forward, right: px */
typedef struct { uint8_t n; fr_t p[7]; } piece_t;
static const piece_t GLIDER[5] = {
    { 5, { { 14, 0 }, { 11, 1.6f }, { -14, 1 }, { -14, -1 }, { 11, -1.6f } } },     /* fuselage */
    { 4, { { 3, 1 }, { 1.5f, 25 }, { -0.5f, 25 }, { -1.5f, 1 } } },                /* wings */
    { 4, { { 3, -1 }, { 1.5f, -25 }, { -0.5f, -25 }, { -1.5f, -1 } } },
    { 4, { { -12, 0.5f }, { -12.5f, 6 }, { -14.5f, 6 }, { -14.5f, 0.5f } } },      /* T-tail */
    { 4, { { -12, -0.5f }, { -12.5f, -6 }, { -14.5f, -6 }, { -14.5f, -0.5f } } },
};
static const piece_t MOTOR_GLIDER[5] = {
    { 7, { { 13, 0 }, { 10, 3 }, { 2, 3 }, { -14, 0.8f }, { -14, -0.8f }, { 2, -3 }, { 10, -3 } } },
    { 4, { { 4, 1.5f }, { 1.5f, 22 }, { -0.5f, 22 }, { -2.5f, 1.5f } } },
    { 4, { { 4, -1.5f }, { 1.5f, -22 }, { -0.5f, -22 }, { -2.5f, -1.5f } } },
    { 4, { { -12, 0.5f }, { -12.5f, 6 }, { -14.5f, 6 }, { -14.5f, 0.5f } } },
    { 4, { { -12, -0.5f }, { -12.5f, -6 }, { -14.5f, -6 }, { -14.5f, -0.5f } } },
};

/* The aeroplane itself, centred on (cx, cy) on the screen, nose along
 * (fx, fy) (a unit vector, screen axes), drawn with the draw context of
 * the overlay object (see "Gary's aeroplane, gliding" below).         */
static void plane_shape(lv_draw_ctx_t *ctx, float cx, float cy, float fx, float fy, bool glider, lv_color_t col)
{
    float rx = -fy, ry = fx;                                     /* to its right */
    const piece_t *pc = glider ? GLIDER : MOTOR_GLIDER;
    lv_point_t e[8];
#define XY(o, q) ((o).x = (lv_coord_t)lroundf(cx + (q).f * fx + (q).r * rx), \
                  (o).y = (lv_coord_t)lroundf(cy + (q).f * fy + (q).r * ry))
    lv_draw_line_dsc_t d;                                        /* a white edge round every piece */
    lv_draw_line_dsc_init(&d);
    d.round_start = d.round_end = 1;
    d.color = lv_color_white();
    d.width = 3;
    for (int s = 0; s < 5; s++) {
        for (int i = 0; i < pc[s].n; i++) XY(e[i], pc[s].p[i]);
        e[pc[s].n] = e[0];
        for (int i = 0; i < pc[s].n; i++) lv_draw_line(ctx, &d, &e[i], &e[i + 1]);
    }
    lv_draw_rect_dsc_t r;                                        /* then the pieces, filled */
    lv_draw_rect_dsc_init(&r);
    r.bg_color = col;
    for (int s = 0; s < 5; s++) {
        for (int i = 0; i < pc[s].n; i++) XY(e[i], pc[s].p[i]);
        lv_draw_polygon(ctx, &r, e, pc[s].n);
    }
    if (!glider) {                                               /* a propeller across the nose */
        static const fr_t PROP[2] = { { 14.5f, -5 }, { 14.5f, 5 } };
        XY(e[0], PROP[0]);
        XY(e[1], PROP[1]);
        d.width = 2;
        lv_draw_line(ctx, &d, &e[0], &e[1]);
    }
#undef XY
}

/* --- Gary's aeroplane, gliding ---------------------------------------------------------
 * The map (canvas) is drawn only when something new arrives. The
 * aeroplane, its "Gary"/"Landed" and the last bit of track are drawn by
 * a small object of their own over it, which a timer slides along
 * between positions: from the newest position heard, at its speed and
 * track, for up to GLIDE_MAX_S (dead reckoning, like the Planes window).
 * Moving that object repaints only its own corner of the screen.      */
#define OV_W        170                   /* the overlay object */
#define OV_H        160
#define OV_CY       96                    /* the aeroplane's centre inside it */
#define GLIDE_MAX_S 20                    /* never guess further ahead than this */
static lv_obj_t *plane_o;
static struct {
    bool       on, dot, glider, glide, live;
    lv_color_t col;
    float      fx, fy;                    /* nose, on screen */
    lv_point_t head;                      /* the newest position heard, on the map */
    float      x, y;                      /* where the aeroplane is drawn now (glided) */
    double     t0;                        /* the time of that position (UTC, seconds) */
    float      kt, trk, lat;              /* speed, track (degrees), latitude: for gliding */
    double     ppd_lat, ppd_lon;          /* the map's scale */
} pl;

static double now_s(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec + tv.tv_usec / 1e6;
}

static void plane_o_draw_cb(lv_event_t *e)
{
    if (!pl.on) return;
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    lv_area_t box;
    lv_obj_get_coords(plane_o, &box);
    float cx = box.x1 + OV_W / 2.0f, cy = box.y1 + OV_CY;
    if (pl.live && (fabsf(pl.x - pl.head.x) >= 1 || fabsf(pl.y - pl.head.y) >= 1)) {   /* the track, up to it */
        lv_draw_line_dsc_t tr;
        lv_draw_line_dsc_init(&tr);
        tr.color = C_TRACK;
        tr.width = 3;
        tr.round_start = tr.round_end = 1;
        lv_point_t a = { (lv_coord_t)lroundf(cx + pl.head.x - pl.x), (lv_coord_t)lroundf(cy + pl.head.y - pl.y) };
        lv_point_t b = { (lv_coord_t)lroundf(cx), (lv_coord_t)lroundf(cy) };
        lv_draw_line(ctx, &tr, &a, &b);
    }
    if (pl.dot) {                                                /* nowhere to point: a dot */
        lv_draw_rect_dsc_t dot;
        lv_draw_rect_dsc_init(&dot);
        dot.radius = LV_RADIUS_CIRCLE;
        dot.bg_color = pl.col;
        dot.border_color = lv_color_white();
        dot.border_width = 3;
        lv_area_t d = { (lv_coord_t)(cx - 11), (lv_coord_t)(cy - 11), (lv_coord_t)(cx + 11), (lv_coord_t)(cy + 11) };
        lv_draw_rect(ctx, &dot, &d);
    } else {
        plane_shape(ctx, cx, cy, pl.fx, pl.fy, pl.glider, pl.col);
    }
    lv_draw_label_dsc_t t;                                       /* above it: a name may sit to its right */
    lv_draw_label_dsc_init(&t);
    t.font = FONT_PANE;
    t.color = lv_color_white();
    t.align = LV_TEXT_ALIGN_CENTER;
    lv_area_t ta = { (lv_coord_t)(cx - 60), (lv_coord_t)(cy - 52), (lv_coord_t)(cx + 60), (lv_coord_t)(cy - 20) };
    lv_draw_label(ctx, &t, &ta, pl.live ? "Gary" : "Landed", NULL);
}

/* Put the overlay where the aeroplane is now (glided, if it may be). */
static void plane_o_place(void)
{
    if (!plane_o) return;
    if (!pl.on) { lv_obj_add_flag(plane_o, LV_OBJ_FLAG_HIDDEN); return; }
    float x = pl.head.x, y = pl.head.y;
    if (pl.glide) {
        double dt = now_s() - pl.t0;
        if (dt < 0) dt = 0;
        if (dt > GLIDE_MAX_S) dt = GLIDE_MAX_S;
        double nm = pl.kt * dt / 3600.0, a = pl.trk * M_PI / 180;
        double dlat = nm * cos(a) / 60.0, dlon = nm * sin(a) / (60.0 * cos(pl.lat * M_PI / 180));
        x += (float)(dlon * pl.ppd_lon);
        y -= (float)(dlat * pl.ppd_lat);
    }
    pl.x = x;
    pl.y = y;
    lv_coord_t ox = (lv_coord_t)lroundf(x - OV_W / 2.0f), oy = (lv_coord_t)lroundf(y - OV_CY);
    if (lv_obj_has_flag(plane_o, LV_OBJ_FLAG_HIDDEN)) lv_obj_clear_flag(plane_o, LV_OBJ_FLAG_HIDDEN);
    if (lv_obj_get_x(plane_o) != ox || lv_obj_get_y(plane_o) != oy) lv_obj_set_pos(plane_o, ox, oy);
    else lv_obj_invalidate(plane_o);                             /* the track to it may have grown */
}

static void plane_glide_cb(lv_timer_t *t)
{
    if (pl.on && pl.glide && win_now == WIN_GARY) plane_o_place();
}

/* --- Land and water, filled ---------------------------------------------------------------
 * Every state and province outline (MAP_REGIONS) is filled with the land
 * colour, then every lake with the water colour, straight into the
 * canvas: a scanline fill (for each row of pixels, where the outline's
 * edges cross it, sorted; inside between pairs), which copes with the
 * bays and capes an LVGL polygon can't. What's left is sea.          */
#define C_SEA   0x0b1d33                  /* sea and lakes: deep blue   */
#define C_LAND  0x26352c                  /* land: dark sage            */
#define C_EDGE  0x557a8c                  /* where land meets water     */
#define RING_MAX 4096                     /* the longest outline is 2,501 points */
typedef struct { float x, dx; int16_t last, next; } edge_t;   /* one edge, while filling */
static edge_t *edges;                     /* PSRAM scratch: one outline's edges     */
static int16_t *row_first;                /*   ... the edges starting on each row   */
static int16_t *cross_x;                  /*   ... and one row's crossings          */

/* An "active edge" fill: each edge is put on the row where it starts,
 * carries its x down the rows (x += dx), and leaves after its last row.
 * The work goes with the crossings, not points x rows.               */
static void fill_ring(const view_t *v, const map_line_t *l, lv_color_t c)
{
    if (!edges || l->n < 3 || l->n > RING_MAX) return;
    for (int y = 0; y < MAP_H; y++) row_first[y] = -1;
    float px = 0, py = 0;
    {
        const map_pt_t *q = &MAP_PTS[l->first + l->n - 1];          /* start from the last: closed */
        px = (float)((q->lon / 1e4 - v->lon0) * v->ppd_lon);
        py = (float)((v->lat0 - q->lat / 1e4) * v->ppd_lat);
    }
    int ne = 0;
    for (uint16_t i = 0; i < l->n; i++) {
        const map_pt_t *q = &MAP_PTS[l->first + i];
        float x = (float)((q->lon / 1e4 - v->lon0) * v->ppd_lon), y = (float)((v->lat0 - q->lat / 1e4) * v->ppd_lat);
        float x0 = px, y0 = py, x1 = x, y1 = y;
        px = x;
        py = y;
        if (y0 == y1) continue;                                     /* flat: crosses no row centre */
        if (y0 > y1) { float t = x0; x0 = x1; x1 = t; t = y0; y0 = y1; y1 = t; }
        int first = (int)ceilf(y0 - 0.5f), last = (int)ceilf(y1 - 0.5f) - 1;   /* rows whose centre it spans */
        if (last < 0 || first > MAP_H - 1 || first > last) continue;
        if (first < 0) first = 0;
        if (last > MAP_H - 1) last = MAP_H - 1;
        edge_t *e = &edges[ne];
        e->dx = (x1 - x0) / (y1 - y0);
        e->x = x0 + (first + 0.5f - y0) * e->dx;
        e->last = (int16_t)last;
        e->next = row_first[first];
        row_first[first] = (int16_t)ne++;
    }
    int16_t active = -1;
    for (int y = 0; y < MAP_H; y++) {
        for (int16_t k = row_first[y]; k >= 0;) {                  /* new edges join */
            int16_t nx = edges[k].next;
            edges[k].next = active;
            active = k;
            k = nx;
        }
        int m = 0;
        int16_t *link = &active;
        while (*link >= 0) {                                        /* this row's crossings; drop finished edges */
            edge_t *e = &edges[*link];
            float x = e->x;
            cross_x[m++] = (int16_t)(x < -1 ? -1 : x > MAP_W + 1 ? MAP_W + 1 : lroundf(x));
            e->x += e->dx;
            if (e->last <= y) *link = e->next;
            else link = &e->next;
        }
        for (int a = 1; a < m; a++) {                               /* a handful: insertion sort */
            int16_t t = cross_x[a];
            int b = a - 1;
            while (b >= 0 && cross_x[b] > t) { cross_x[b + 1] = cross_x[b]; b--; }
            cross_x[b + 1] = t;
        }
        lv_color_t *row = map_buf + y * MAP_W;
        for (int k = 0; k + 1 < m; k += 2) {
            int xa = cross_x[k] < 0 ? 0 : cross_x[k], xb = cross_x[k + 1] > MAP_W ? MAP_W : cross_x[k + 1];
            for (int x = xa; x < xb; x++) row[x] = c;
        }
    }
}

static bool box_on_map(const int16_t box[4], double lat0, double lat_lo, double lon0, double lon_hi)
{
    return !(box[0] / 100.0 > lat0 || box[2] / 100.0 < lat_lo || box[1] / 100.0 > lon_hi || box[3] / 100.0 < lon0);
}

static bool on_map(const view_t *v, double lat, double lon, lv_point_t *p)
{
    to_px(v, lat, lon, p);
    return p->x >= 0 && p->x < MAP_W && p->y >= 0 && p->y < MAP_H;
}

static void map_draw(const gary_ac_t *a)
{
    if (!map_canvas) return;
    int64_t t0 = esp_timer_get_time();
    /* The view: always centred on Gary (where he is, or where he landed),
     * far enough out to show the whole flight round him, at least 0.5
     * degrees tall (30 nm). Zoom closes in or opens out from there.     */
    bool track = a && a->flight.n;
    double mid_lat = BASE_LAT, mid_lon = BASE_LON, dlat = 0, dlon = 0;
    /* Where he is: the newest position heard while flying (OGN can be every
     * few seconds), else the flight's last point (a point is kept every 20 s). */
    bool newer = track && a->live && a->seen && a->seen >= a->flight.start + a->flight.pts[a->flight.n - 1].dt_s;
    if (track) {
        const gt_point_t *last = &a->flight.pts[a->flight.n - 1];
        mid_lat = newer ? a->seen_lat : last->lat / 1e5;
        mid_lon = newer ? a->seen_lon : last->lon / 1e5;
        for (uint16_t k = 0; k < a->flight.n; k++) {          /* the furthest the track goes from him */
            dlat = fmax(dlat, fabs(a->flight.pts[k].lat / 1e5 - mid_lat));
            dlon = fmax(dlon, fabs(a->flight.pts[k].lon / 1e5 - mid_lon));
        }
    }
    double coslat = cos(mid_lat * M_PI / 180);
    double span_lat = fmax(dlat * 2 * 1.15, 0.5), span_lon = fmax(dlon * 2 * 1.15, 0.5 / coslat);
    double ppd = fmin(MAP_H / span_lat, MAP_W / (span_lon * coslat));   /* pixels per degree of latitude */
    ppd *= zoom >= 0 ? (1 << zoom) : 1.0 / (1 << -zoom);
    view_t v = { .ppd_lat = ppd, .ppd_lon = ppd * coslat };
    v.lat0 = mid_lat + MAP_H / 2.0 / v.ppd_lat;
    v.lon0 = mid_lon - MAP_W / 2.0 / v.ppd_lon;
    double lat_lo = v.lat0 - MAP_H / v.ppd_lat, lon_hi = v.lon0 + MAP_W / v.ppd_lon;
    double miles_tall = MAP_H / v.ppd_lat * 69.05;

    lv_canvas_fill_bg(map_canvas, lv_color_hex(C_SEA), LV_OPA_COVER);
    for (size_t r = 0; r < MAP_REGION_COUNT; r++) {             /* the land ... */
        const map_region_t *g = &MAP_REGIONS[r];
        if (!box_on_map(g->box, v.lat0, lat_lo, v.lon0, lon_hi)) continue;
        for (uint16_t k = 0; k < g->n; k++) {
            const map_line_t *l = &MAP_LINES[g->first + k];
            if (box_on_map(l->box, v.lat0, lat_lo, v.lon0, lon_hi)) fill_ring(&v, l, lv_color_hex(C_LAND));
        }
    }
    for (size_t i = 0; i < MAP_LINE_COUNT; i++) {               /* ... and its lakes */
        const map_line_t *l = &MAP_LINES[i];
        if (l->kind == MAP_LAKE && box_on_map(l->box, v.lat0, lat_lo, v.lon0, lon_hi)) fill_ring(&v, l, lv_color_hex(C_SEA));
    }

    /* Underneath everything: each state's code, big and faint, at its label point. */
    lv_draw_label_dsc_t t;
    lv_draw_label_dsc_init(&t);
    t.font = FONT_HUGE;
    t.color = lv_color_hex(0x2f4035);                          /* a shade lighter than the land */
    for (size_t r = 0; r < MAP_REGION_COUNT; r++) {
        lv_point_t p;
        if (!on_map(&v, MAP_REGIONS[r].lat / 100.0, MAP_REGIONS[r].lon / 100.0, &p)) continue;
        t.align = LV_TEXT_ALIGN_CENTER;
        lv_canvas_draw_text(map_canvas, p.x - 40, p.y - 24, 80, &t, MAP_REGIONS[r].code);
    }
    t.align = LV_TEXT_ALIGN_LEFT;

    static const struct { uint8_t kind; uint32_t col; uint8_t w; } STYLE[] = {
        { MAP_STATE, 0x4b6152, 1 }, { MAP_RIVER, 0x2e5f86, 2 }, { MAP_BORDER, 0x9aa89e, 2 },
        { MAP_LAKE, C_EDGE, 1 }, { MAP_COAST, C_EDGE, 1 } };   /* coasts: a fine edge, the fill does the rest */
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    for (size_t s = 0; s < sizeof(STYLE) / sizeof(STYLE[0]); s++) {
        if (STYLE[s].kind == MAP_RIVER && miles_tall > 400) continue;   /* far out: rivers are just clutter */
        d.color = lv_color_hex(STYLE[s].col);
        d.width = STYLE[s].w;
        for (size_t i = 0; i < MAP_LINE_COUNT; i++) {
            const map_line_t *l = &MAP_LINES[i];
            if (l->kind != STYLE[s].kind) continue;
            if (l->box[0] / 100.0 > v.lat0 || l->box[2] / 100.0 < lat_lo
                || l->box[1] / 100.0 > lon_hi || l->box[3] / 100.0 < v.lon0) continue;   /* off the map */
            draw_outline(&v, l, &d);
        }
    }

    /* Where Gary is (or landed): its place is kept clear of names. */
    nu = 0;
    lv_point_t gp = { -1000, -1000 };
    if (track) {
        to_px(&v, mid_lat, mid_lon, &gp);
        used[nu++] = (lv_area_t){ gp.x - 30, gp.y - 54, gp.x + 30, gp.y - 24 };   /* "Gary" above ... */
        used[nu++] = (lv_area_t){ gp.x - 26, gp.y - 26, gp.x + 26, gp.y + 26 };   /* ... and the aeroplane (wingspan 50) */
    }
    used[nu++] = (lv_area_t){ 0, MAP_H - 40, 170, MAP_H };          /* the scale bar */

    /* Names: where the flight began, then towns (biggest first), then big airports. */
    const airport_t *from = NULL;
    if (track) {
        float nm;
        from = airport_near(a->flight.pts[0].lat / 1e5, a->flight.pts[0].lon / 1e5, &nm);
        if (nm > 5) from = NULL;
    } else {
        from = airport_find(BASE_CODE);
    }
    char name[40];
    lv_point_t p;
    if (from && on_map(&v, from->lat, from->lon, &p)) {
        strlcpy(name, from->name, sizeof(name));
        char *cut = strstr(name, " Airport");                   /* "Saratoga County" */
        if (cut) *cut = '\0';
        bool under = abs(p.x - gp.x) < 26 && abs(p.y - gp.y) < 26;   /* Gary is at (or over) it */
        place_label(p, name, FONT_SMALL, lv_color_white(), 4, under ? 28 : 8);
    }
    uint32_t min_people = miles_tall < 60 ? 20000 : miles_tall < 150 ? 50000 : miles_tall < 400 ? 150000 : 500000;
    int towns = 0;
    for (size_t i = 0; i < MAP_CITY_COUNT && towns < 12; i++) {
        const map_city_t *c = &MAP_CITIES[i];
        if (c->people < min_people) break;                       /* biggest first: the rest are smaller */
        if (!on_map(&v, c->lat / 100.0, c->lon / 100.0, &p)) continue;
        bool big = c->people >= 500000;
        if (place_label(p, c->name, big ? FONT_PANE : FONT_SMALL, lv_color_hex(big ? 0xffe0b2 : 0xd7ccc8), big ? 4 : 3, 7))
            towns++;
    }
    for (size_t i = 0; i < AIRPORT_COUNT && miles_tall < 150; i++) {   /* airports: only when close enough */
        const airport_t *ap = &AIRPORTS[i];
        if (ap == from || ap->rank > (miles_tall < 60 ? 1 : 0)) continue;
        if (!on_map(&v, ap->lat, ap->lon, &p)) continue;
        strlcpy(name, ap->name, sizeof(name));
        char *cut = strstr(name, " Airport");
        if (cut) *cut = '\0';
        place_label(p, name, FONT_SMALL, C_SOFT, 3, 7);
    }

    if (track) {                                                 /* the track, then where it is (or ended) */
        lv_draw_line_dsc_t tr;
        lv_draw_line_dsc_init(&tr);
        tr.color = C_TRACK;
        tr.width = 3;
        tr.round_start = tr.round_end = 1;
        int n = 0;
        for (uint16_t k = 0; k < a->flight.n; k++) {
            if (n == RUN_MAX) { draw_run(n, &tr); run[0] = run[n - 1]; n = 1; }
            to_px(&v, a->flight.pts[k].lat / 1e5, a->flight.pts[k].lon / 1e5, &run[n++]);
        }
        if (n == RUN_MAX) { draw_run(n, &tr); run[0] = run[n - 1]; n = 1; }
        run[n++] = gp;                                           /* on to the newest position */
        draw_run(n, &tr);
        /* The aeroplane: drawn by the overlay (it glides). Its nose: the
         * track reported with the position, else from the line itself. */
        float dx = 0, dy = 0;
        for (int k = (int)a->flight.n - 1; k >= 0; k--) {
            lv_point_t q;
            to_px(&v, a->flight.pts[k].lat / 1e5, a->flight.pts[k].lon / 1e5, &q);
            dx = gp.x - q.x;
            dy = gp.y - q.y;
            if (dx * dx + dy * dy >= 64) break;
        }
        bool has_trk = a->live && a->seen && a->seen_trk != GARY_NO_TRK;
        if (has_trk) {
            dx = sinf(a->seen_trk * (float)M_PI / 180);
            dy = -cosf(a->seen_trk * (float)M_PI / 180);
        }
        float len = sqrtf(dx * dx + dy * dy);
        pl.on = true;
        pl.live = a->live;
        pl.dot = !has_trk && len < 8;
        pl.fx = len > 0 ? dx / len : 0;
        pl.fy = len > 0 ? dy / len : -1;
        pl.glider = a->what && strcmp(a->what, "glider") == 0;
        pl.col = a->live ? C_TRACK : lv_color_hex(0xb0bec5);
        pl.head = gp;
        pl.glide = has_trk && newer && a->seen_kt >= GT_FLYING_KT;
        pl.t0 = a->seen;
        pl.kt = a->seen_kt;
        pl.trk = a->seen_trk;
        pl.lat = (float)mid_lat;
        pl.ppd_lat = v.ppd_lat;
        pl.ppd_lon = v.ppd_lon;
    } else {
        pl.on = false;
    }
    plane_o_place();

    /* A scale bar, bottom left: a round number of miles, 40 to 160 pixels long. */
    double px_per_mile = v.ppd_lat / 69.05;
    static const int STEPS[] = { 1, 2, 5, 10, 25, 50, 100, 250, 500 };
    int miles = 500;
    for (size_t k = 0; k < sizeof(STEPS) / sizeof(STEPS[0]); k++)
        if (STEPS[k] * px_per_mile >= 40) { miles = STEPS[k]; break; }
    int len = (int)lround(miles * px_per_mile);
    lv_point_t bar[2] = { { 12, MAP_H - 14 }, { (lv_coord_t)(12 + len), MAP_H - 14 } };
    d.color = lv_color_white();
    d.width = 3;
    lv_canvas_draw_line(map_canvas, bar, 2, &d);
    char s[16];
    snprintf(s, sizeof(s), "%d mile%s", miles, miles == 1 ? "" : "s");
    t.font = FONT_SMALL;
    t.color = lv_color_white();
    lv_canvas_draw_text(map_canvas, 12, MAP_H - 36, 100, &t, s);

    lv_obj_invalidate(map_canvas);
    ESP_LOGI(TAG, "Map drawn in %d ms (zoom %d)", (int)((esp_timer_get_time() - t0) / 1000), zoom);
}

/* --- Zoom ------------------------------------------------------------------------------ */
static void zoom_buttons_show(void)
{
    if (!zoom_in_b) return;
    lv_obj_set_style_bg_opa(zoom_in_b, zoom < ZOOM_IN_MAX ? LV_OPA_80 : LV_OPA_30, 0);
    lv_obj_set_style_bg_opa(zoom_out_b, zoom > -ZOOM_OUT_MAX ? LV_OPA_80 : LV_OPA_30, 0);
}

static void zoom_set(int z)
{
    if (z > ZOOM_IN_MAX) z = ZOOM_IN_MAX;
    if (z < -ZOOM_OUT_MAX) z = -ZOOM_OUT_MAX;
    if (z == zoom) return;
    zoom = z;
    zoom_buttons_show();
    map_dirty = true;
}

static void zoom_cb(lv_event_t *e)
{
    zoom_set(zoom + (int)(intptr_t)lv_event_get_user_data(e));
    gary_timer_cb(NULL);                                         /* draw it now, not in a second */
}

/* The button's words: "Gary's in the air" while he's flying; otherwise
 * whether he flew today (her day, UK time) or not. "Where's Gary?" only
 * for the first seconds, before the clock is set. */
const char *gary_nav_text(void)
{
    if (!g || !clock_set()) return "Where's\nGary?";
    int i = gary_pick(g);
    if (i >= 0 && g->ac[i].live) return "Gary's\nin the\nair";
    if (i >= 0 && g->ac[i].flight.end) {
        time_t now = time(NULL), end = g->ac[i].flight.end;
        struct tm a, b;
        localtime_r(&now, &a);
        localtime_r(&end, &b);
        if (a.tm_year == b.tm_year && a.tm_yday == b.tm_yday) return "Gary\nflew\ntoday";
    }
    return "Gary\nisn't\nflying\ntoday";
}

void gary_shown(void)
{
    zoom_set(0);                                                 /* always opens on the whole flight */
}

/* --- The window ------------------------------------------------------------------------ */
void gary_build(lv_obj_t *win)
{
    g = heap_caps_calloc(1, sizeof(gary_t), MALLOC_CAP_SPIRAM);
    title_l = text_at(win, 0, 0, WIN_W, FONT_32, lv_color_hex(0xffb74d));
    line_l  = text_at(win, 0, 44, WIN_W, FONT_BIG, C_TEXT);
    map_buf = heap_caps_malloc(LV_CANVAS_BUF_SIZE_TRUE_COLOR(MAP_W, MAP_H), MALLOC_CAP_SPIRAM);
    edges = heap_caps_malloc(RING_MAX * sizeof(edge_t), MALLOC_CAP_SPIRAM);
    row_first = heap_caps_malloc(MAP_H * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    cross_x = heap_caps_malloc(RING_MAX * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!edges || !row_first || !cross_x) edges = NULL;          /* no fill: lines only */
    if (map_buf) {
        map_canvas = lv_canvas_create(win);
        lv_canvas_set_buffer(map_canvas, map_buf, MAP_W, MAP_H, LV_IMG_CF_TRUE_COLOR);
        lv_obj_set_pos(map_canvas, 0, MAP_Y);
        lv_obj_clear_flag(map_canvas, LV_OBJ_FLAG_SCROLLABLE);   /* the overlay may hang over its edge */
        plane_o = lv_obj_create(map_canvas);                     /* the aeroplane, over the map */
        lv_obj_remove_style_all(plane_o);
        lv_obj_set_size(plane_o, OV_W, OV_H);
        lv_obj_clear_flag(plane_o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(plane_o, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_event_cb(plane_o, plane_o_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
        lv_timer_create(plane_glide_cb, 250, NULL);              /* four times a second */
        lv_obj_clear_flag(map_canvas, LV_OBJ_FLAG_CLICKABLE);
        zoom_in_b = big_button(win, LV_SYMBOL_PLUS, FONT_32, lv_color_hex(0x37474f), ZB_SIZE, ZB_SIZE, zoom_cb, (void *)1);
        lv_obj_set_pos(zoom_in_b, ZB_X, MAP_Y + 8);
        zoom_out_b = big_button(win, LV_SYMBOL_MINUS, FONT_32, lv_color_hex(0x37474f), ZB_SIZE, ZB_SIZE, zoom_cb, (void *)-1);
        lv_obj_set_pos(zoom_out_b, ZB_X, MAP_Y + 8 + ZB_SIZE + ZB_GAP);
        zoom_buttons_show();
    }
    info1_l = text_at(win, 0, MAP_Y + MAP_H + 7, WIN_W, FONT_BIG, C_TEXT);     /* two lines under the map, */
    info2_l = text_at(win, 0, MAP_Y + MAP_H + 45, WIN_W, FONT_BIG, C_SOFT);    /* 24 px, well apart       */
}

/* A line under the map: 24 px, or 20 px if it wouldn't fit on one line at
 * 24 (long airport names), so it never wraps into the line below. */
static void info_set(lv_obj_t *l, const char *t)
{
    lv_point_t sz;
    lv_txt_get_size(&sz, t, FONT_BIG, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    const lv_font_t *f = sz.x <= WIN_W ? FONT_BIG : FONT_PANE;
    if (lv_obj_get_style_text_font(l, 0) != f) lv_obj_set_style_text_font(l, f, 0);
    set_text(l, t);
}

static void words_show(void)
{
    char a1[160], a2[160], l1[120], l2[120], when[48], dur[40], tmp[24];
    int i = gary_pick(g);
    time_t now = time(NULL);
    struct tm ny;
    new_york(now, &ny);
    fmt_time(tmp, sizeof(tmp), &ny);
    if (i < 0 && g->test) {                                  /* a test, before its aircraft has flown */
        set_text(title_l, "Where's Gary? (test)");
        gary_test_words(g, a1, sizeof(a1));
        set_text(line_l, a1);
        snprintf(l1, sizeof(l1), "It's %s in New York.", tmp);
        info_set(info1_l, l1);
        info_set(info2_l, "The test ends by itself after an hour, or from the settings page.");
        return;
    }
    if (i < 0) {
        set_text(title_l, "Where's Gary?");
        set_text(line_l, "No flights seen yet. When Gary flies the Pipistrel N40CQ or the glider N177RF, it shows here.");
        snprintf(l1, sizeof(l1), "It's %s in New York.", tmp);
        info_set(info1_l, l1);
        info_set(info2_l, "");
        return;
    }
    const gary_ac_t *a = &g->ac[i];
    const gt_flight_t *f = &a->flight;
    char craft[48];
    if (a->named) snprintf(craft, sizeof(craft), "the %s %s", a->what, a->reg);
    else snprintf(craft, sizeof(craft), "the %s", a->what);
    double lat, lon;
    int32_t alt = 0;
    gt_last(f, &lat, &lon, &alt);
    float nm, miles_away, brg;
    const airport_t *near = airport_near(lat, lon, &nm);
    const map_region_t *region = map_region_at(lat, lon);          /* "over New York" */
    geo_great_circle(HOME_LAT, HOME_LON, lat, lon, &miles_away, &brg);
    miles_away *= 1.15078f;
    char away[24];
    with_commas(away, sizeof(away), lroundf(miles_away / 10) * 10);
    if (a->live) {
        set_text(title_l, g->demo && i == 0 ? "Gary is flying! (pretend)"
                        : g->test && i == 0 ? "Gary is flying! (test)" : "Gary is flying!");
        if (region && near) snprintf(a1, sizeof(a1), "In %s over %s, %s %s.", craft, region->name, nm < 2 ? "at" : "near", near->name);
        else if (region) snprintf(a1, sizeof(a1), "In %s over %s.", craft, region->name);
        else if (near) snprintf(a1, sizeof(a1), "In %s, %s %s.", craft, nm < 2 ? "at" : "near", near->name);
        else snprintf(a1, sizeof(a1), "In %s.", craft);
        set_text(line_l, a1);
        char ft[16];
        with_commas(ft, sizeof(ft), (alt + 50) / 100 * 100);
        duration(dur, sizeof(dur), (uint32_t)(now > f->start ? now - f->start : 0));
        if (a->seen_kt >= 5) {                                   /* knots to mph, to the nearest 5 */
            int mph = (int)lroundf(a->seen_kt * 1.15078f / 5) * 5;
            snprintf(l1, sizeof(l1), "%s feet up at %d mph. Flying for %s.", ft, mph, dur);
        } else {
            snprintf(l1, sizeof(l1), "%s feet up. Flying for %s.", ft, dur);
        }
        snprintf(l2, sizeof(l2), "It's %s in New York, %s miles from you.", tmp, away);
    } else {
        set_text(title_l, g->test && i == 0 ? "Gary's last flight (test)" : "Gary's last flight");
        which_day(when, sizeof(when), f->start);
        duration(dur, sizeof(dur), f->end - f->start);
        snprintf(a2, sizeof(a2), "In %s, %s, for %s.", craft, when, dur);
        set_text(line_l, a2);
        float nm0;
        const airport_t *from = airport_near(f->pts[0].lat / 1e5, f->pts[0].lon / 1e5, &nm0);
        const map_region_t *home = map_region_at(f->pts[0].lat / 1e5, f->pts[0].lon / 1e5);
        char st[32] = "";
        if (home) snprintf(st, sizeof(st), ", %s", home->name);
        if (from && nm0 < 5 && near && nm < 3 && from == near) snprintf(l1, sizeof(l1), "From %s%s, and back again.", from->name, st);
        else if (from && nm0 < 5 && near && nm < 3) snprintf(l1, sizeof(l1), "From %s%s to %s.", from->name, st, near->name);
        else if (from && nm0 < 5) snprintf(l1, sizeof(l1), "From %s%s.", from->name, st);
        else if (region) snprintf(l1, sizeof(l1), "Landed in %s.", region->name);
        else l1[0] = '\0';
        snprintf(l2, sizeof(l2), "It's %s in New York, %s miles from you.", tmp, away);
    }
    info_set(info1_l, l1);
    info_set(info2_l, l2);
}

/* --- The question: "Gary is flying!" --------------------------------------------------- */
static lv_obj_t *popup, *popup_line;
static uint32_t asked_for;                 /* the flight (its start) she said yes to */
static time_t snooze_until;

static void popup_hide(void) { if (popup) lv_obj_add_flag(popup, LV_OBJ_FLAG_HIDDEN); }

static void popup_yes_cb(lv_event_t *e)
{
    int i = gary_pick(g);
    asked_for = i >= 0 ? g->ac[i].flight.start : 1;
    popup_hide();
    night_wake();                                            /* a test at night: show it */
    win_show(WIN_GARY);
    ESP_LOGI(TAG, "Popup: yes, show me");
}

static void popup_no_cb(lv_event_t *e)
{
    int i = gary_pick(g);
    popup_hide();
    if ((g->test || g->demo) && i == 0) {                    /* a test: once is enough, and no snooze */
        asked_for = g->ac[0].flight.start;
        ESP_LOGI(TAG, "Popup: not now (a test: not asked again)");
        return;
    }
    snooze_until = time(NULL) + SNOOZE_S;
    ESP_LOGI(TAG, "Popup: not now (asks again in an hour)");
}

void gary_popup_build(void)
{
    popup = full_screen_layer(lv_layer_top());               /* covers everything: taps behind do nothing */
    lv_obj_set_style_bg_opa(popup, LV_OPA_70, 0);
    lv_obj_add_flag(popup, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *box = lv_obj_create(popup);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, 640, 400);
    lv_obj_center(box);
    lv_obj_set_style_bg_color(box, lv_color_hex(0x1b2333), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(box, 24, 0);
    lv_obj_set_style_border_color(box, C_GARY, 0);
    lv_obj_set_style_border_width(box, 6, 0);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *t = text_at(box, 0, 28, 640, FONT_HUGE, lv_color_hex(0xffb74d));
    lv_label_set_text(t, "Gary is flying!");
    lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
    popup_line = text_at(box, 30, 96, 580, FONT_32, C_TEXT);
    lv_obj_set_style_text_align(popup_line, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t *yes = big_button(box, "Yes, show me", FONT_32, C_GARY, 280, 120, popup_yes_cb, NULL);
    lv_obj_set_pos(yes, 30, 232);
    lv_obj_t *no = big_button(box, "Not now", FONT_32, lv_color_hex(0x455a64), 280, 120, popup_no_cb, NULL);
    lv_obj_set_pos(no, 330, 232);
    lv_obj_t *hint = text_at(box, 330, 358, 280, FONT_SMALL, C_SOFT);
    lv_label_set_text(hint, "Asks again in an hour");
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
}

/* Why the question isn't shown, in the log once each time it changes. */
static void popup_why(const char *why)
{
    static const char *said;
    if (why != said && why) ESP_LOGI(TAG, "Popup: not now (%s)", why);
    said = why;
}

/* During a test or the pretend flight (the settings page) the question
 * comes once for that flight whatever: day or night, snoozed or not, even on the
 * Where's Gary? window, so that Gary can see it working.               */
static void popup_check(void)
{
    int i = gary_pick(g);
    bool live = i >= 0 && g->ac[i].live;
    bool test = live && (g->test || g->demo) && i == 0;     /* a test or the pretend flight */
    bool shown = popup && !lv_obj_has_flag(popup, LV_OBJ_FLAG_HIDDEN);
    if (!live) { if (shown) popup_hide(); popup_why(NULL); return; }
    if (night_now && !test) {                                /* night: asks again when she wakes it */
        if (shown) popup_hide();
        popup_why("night clock");
        return;
    }
    uint32_t flight = g->ac[i].flight.start;
    if (win_now == WIN_GARY && !test) {                      /* she's looking already */
        asked_for = flight;
        if (shown) popup_hide();
        popup_why("Where's Gary? is open");
        return;
    }
    if (shown || asked_for == flight) return;
    if (time(NULL) < snooze_until && !test) { popup_why("snoozed"); return; }
    popup_why(NULL);
    char buf[96];
    if (g->ac[i].named) snprintf(buf, sizeof(buf), "Up in the %s %s.\nWould you like to see where?", g->ac[i].what, g->ac[i].reg);
    else snprintf(buf, sizeof(buf), "Up in the %s.\nWould you like to see where?", g->ac[i].what);
    lv_label_set_text(popup_line, buf);
    lv_obj_clear_flag(popup, LV_OBJ_FLAG_HIDDEN);
    ESP_LOGI(TAG, "Popup: Gary is flying (%s)%s", g->ac[i].reg, test ? ", a test" : "");
}

void gary_timer_cb(lv_timer_t *t)
{
    static uint32_t seen;
    static int ticks;
    if (!g) return;
    bool fresh = gary_version() != seen;
    if (fresh) {
        seen = gary_version();
        gary_get(g);
        map_dirty = true;
    }
    if (fresh || ++ticks >= 30) {                            /* the words: when new, and every 30 s (clock, minutes) */
        ticks = 0;
        words_show();
    }
    if (zoom != 0 && lv_disp_get_inactive_time(NULL) > ZOOM_BACK_MS) zoom_set(0);   /* left zoomed: tidy up */
    if (map_dirty && win_now == WIN_GARY) {                  /* drawn only when it can be seen */
        int i = gary_pick(g);
        map_draw(i >= 0 ? &g->ac[i] : NULL);
        map_dirty = false;
    }
    popup_check();
    nav_refresh();                                           /* the button: flying or not */
}
