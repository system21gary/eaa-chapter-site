/*
 * Mom's Radar · gary_track.c: see gary_track.h.
 */
#include "gary_track.h"

#include <math.h>
#include <string.h>

static bool flying(const gt_fix_t *x) { return !x->on_ground && x->gs_kt >= GT_FLYING_KT; }

/* Full: keep every other point (always the first and the newest). The
 * track stays the same shape, with half the detail, and room for as much
 * again. A long flight ends up one point every few minutes: plenty for a map. */
static void halve(gt_flight_t *f)
{
    uint16_t k = 0;
    for (uint16_t i = 0; i < f->n; i += 2) f->pts[k++] = f->pts[i];
    if ((f->n - 1) % 2) f->pts[k++] = f->pts[f->n - 1];   /* the newest, if it was skipped */
    f->n = k;
}

static void add_point(gt_flight_t *f, const gt_fix_t *x, bool force)
{
    uint32_t dt = x->t >= f->start ? x->t - f->start : 0;
    if (dt > 65535) dt = 65535;
    if (f->n && !force && dt < (uint32_t)f->pts[f->n - 1].dt_s + GT_STEP_S) return;
    if (f->n >= GT_POINTS) halve(f);
    gt_point_t *p = &f->pts[f->n++];
    p->lat = (int32_t)lround(x->lat * 1e5);
    p->lon = (int32_t)lround(x->lon * 1e5);
    p->alt_ft = (int16_t)(x->alt_ft > 32000 ? 32000 : x->alt_ft < -1000 ? -1000 : x->alt_ft);
    p->dt_s = (uint16_t)dt;
}

int gt_feed(gt_flight_t *f, const gt_fix_t *x)
{
    bool fly = flying(x);
    bool have = f->start != 0;
    if (have && x->t + 5 < f->end) return GT_NOTHING;                 /* older than what we have: ignore */
    bool continuing = have && !f->over && x->t - f->end <= GT_LOST_S;
    if (!continuing) {
        if (!fly) return GT_NOTHING;                             /* on the ground, no flight: nothing to draw */
        memset(f, 0, sizeof(*f));                                /* a new flight replaces the last one */
        f->start = f->end = f->last_airborne = x->t;
        f->source = x->source;
        f->max_alt_ft = x->alt_ft;
        add_point(f, x, true);
        return GT_NEW;
    }
    f->end = x->t;
    f->source = x->source;
    if (fly) f->last_airborne = x->t;
    if (x->alt_ft > f->max_alt_ft) f->max_alt_ft = x->alt_ft;
    add_point(f, x, !fly);                                       /* the landing itself: always kept */
    if (!fly && x->t - f->last_airborne >= GT_LANDED_S) f->over = 1;
    return GT_MORE;
}

bool gt_live(gt_flight_t *f, uint32_t now)
{
    if (f->start == 0 || f->over) return false;
    if (now > f->end + GT_LOST_S) { f->over = 1; return false; }
    return now <= f->last_airborne + GT_LIVE_S;
}

bool gt_last(const gt_flight_t *f, double *lat, double *lon, int32_t *alt_ft)
{
    if (f->n == 0) return false;
    const gt_point_t *p = &f->pts[f->n - 1];
    *lat = p->lat / 1e5;
    *lon = p->lon / 1e5;
    *alt_ft = p->alt_ft;
    return true;
}
