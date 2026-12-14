/*
 * ESP32 Plane Radar · movements.c. Tickets 15, 18 and 21 (GJA-1022, GJA-1025, GJA-1028).
 */
#include "movements.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The spec's numbers (part 5.5), in one place. */
#define ARRIVING_NM    50.0f     /* show arrivals from 50 nm ...          */
#define ARRIVING_MIN   30.0f     /* ... or about 30 minutes out           */
#define LIKELY_NM      15.0f
#define LIKELY_AGL_FT  6000
#define LIKELY_DEG     30.0f     /* heading within 30 degrees of the field */
#define LIKELY_POLLS   2
#define LIKELY_GONE_NM 20.0f     /* ... until it is clearly elsewhere     */
#define DEPART_GONE_NM 25.0f     /* ticket 18: Departing until 25 nm out  */
#define GROUND_NM      3.0f      /* on the ground within 3 nm = at the field */
#define LOST_NM        2.0f      /* lost within 2 nm ...                  */
#define LOST_AGL_FT    500       /* ... below 500 ft ...                  */
#define LOST_S         30        /* ... and not seen for 30 s (6 polls)   */
#define DEP_FIRST_AGL  2000      /* first seen below 2,000 ft ...         */
#define DEP_FIRST_NM   5.0f      /* ... within 5 nm, route from here      */
#define CLIMB_FPM      300       /* climbing / descending: more than this */
#define FORGET_S       600       /* forget aircraft unseen for 10 minutes */
#define SHOW_S         60        /* the Arriving list: seen in the last minute */

typedef struct {
    char       hex[7], callsign[9], tail[10], type[34], from[5], to[5];
    mv_state_t state;
    bool       at_field;         /* has been on the ground at the field   */
    bool       was_airborne;     /* has been seen flying                  */
    bool       descending;       /* at the last poll                      */
    uint8_t    likely_polls;
    float      dist_nm;
    int        agl_ft;
    int32_t    alt_ft;           /* for the Departing list               */
    time_t     departed;         /* when it departed (newest first)      */
    uint16_t   gs_kt;
    time_t     seen;
    time_t     polled;           /* ticket 21: the poll that last updated it */
} track_t;

static mv_field_t field;
static track_t *tracks;           /* MV_TRACK_MAX of them: calloc'd, so PSRAM on the board */
static mv_event_t log_[MV_LOG_MAX];
static size_t log_n;

#define DEG2RAD (M_PI / 180.0)

static void copy(char *dst, size_t size, const char *src)
{
    size_t i = 0;
    for (; src && src[i] && i + 1 < size; i++) dst[i] = src[i];
    dst[i] = '\0';
}

/* geo_flat, repeated here so this file stands alone (and is testable alone). */
static void flat(double lat, double lon, float *dist_nm, float *bearing_deg)
{
    double east = (lon - field.lon) * 60.0 * cos(field.lat * DEG2RAD);
    double north = (lat - field.lat) * 60.0;
    double b = atan2(east, north) / DEG2RAD;
    *dist_nm = (float)hypot(east, north);
    *bearing_deg = (float)(b < 0 ? b + 360 : b);
}

/* Smallest angle between two headings, 0..180. */
static float angle_between(float a, float b)
{
    float d = fmodf(fabsf(a - b), 360.0f);
    return d > 180.0f ? 360.0f - d : d;
}

/* Ticket 21: never the same event twice. The same flight, the same kind of
 * event, at the same field, within 10 minutes, with nothing in between, is
 * the same event (a landing in between is a real circuit: that counts).  */
#define SAME_EVENT_S 600
static bool already_logged(const track_t *t, bool arrival, time_t when)
{
    for (size_t i = 0; i < log_n; i++) {
        const mv_event_t *e = &log_[i];
        if (strcmp(e->callsign, t->callsign) != 0 || strcmp(e->field, field.icao) != 0) continue;
        return e->arrival == arrival && (when > e->when ? when - e->when : e->when - when) < SAME_EVENT_S;
    }                                       /* the newest event for this flight decides */
    return false;
}

static void log_event(const track_t *t, bool arrival, bool inferred, time_t when)
{
    if (already_logged(t, arrival, when)) return;
    memmove(&log_[1], &log_[0], (MV_LOG_MAX - 1) * sizeof(mv_event_t));   /* newest first */
    mv_event_t *e = &log_[0];
    memset(e, 0, sizeof(*e));
    e->when = when;
    e->arrival = arrival;
    e->inferred = inferred;
    copy(e->callsign, sizeof(e->callsign), t->callsign);
    copy(e->tail, sizeof(e->tail), t->tail);
    copy(e->type, sizeof(e->type), t->type);
    copy(e->other_end, sizeof(e->other_end), arrival ? t->from : t->to);
    copy(e->field, sizeof(e->field), field.icao);
    if (log_n < MV_LOG_MAX) log_n++;
}

void mv_reset(const mv_field_t *f)
{
    field = *f;
    if (tracks == NULL) tracks = calloc(MV_TRACK_MAX, sizeof(track_t));
    if (tracks) memset(tracks, 0, MV_TRACK_MAX * sizeof(track_t));   /* the log is kept (ticket 18) */
}

/* Ticket 21: when the table is full, the longest unseen goes, but never one
 * updated in this same poll ('poll'): throwing those out made aircraft
 * "new" again every poll in busy airspace (KLGA), and a departure was
 * logged again each time. If every slot was used this poll, the newcomer
 * may take the place of the farthest aircraft that is doing nothing (no
 * arrival or departure going on), if that one is farther away than it is
 * ('dist'): the closer an aircraft is to the field, the more it matters. */
static track_t *find(const char *hex, bool create, time_t now, time_t poll, float dist)
{
    track_t *free_slot = NULL, *oldest = NULL, *farthest = NULL;
    for (int i = 0; i < MV_TRACK_MAX; i++) {
        track_t *t = &tracks[i];
        if (t->hex[0] && strcmp(t->hex, hex) == 0) return t;
        if (!t->hex[0]) { if (!free_slot) free_slot = t; continue; }
        if (t->polled != poll) { if (!oldest || t->seen < oldest->seen) oldest = t; }
        else if (t->state == MV_NONE && t->dist_nm > dist && (!farthest || t->dist_nm > farthest->dist_nm)) farthest = t;
    }
    if (!create) return NULL;
    track_t *t = free_slot ? free_slot : oldest ? oldest : farthest;   /* full: the longest unseen goes */
    if (t == NULL) return NULL;                        /* all busy and closer: wait for next time */
    memset(t, 0, sizeof(*t));
    copy(t->hex, sizeof(t->hex), hex);
    t->seen = now;
    return t;
}

void mv_update(const mv_input_t *ac, size_t n, time_t now)
{
    if (tracks == NULL) return;                                   /* no memory: no movements */
    /* Ticket 21: first mark everyone in this poll, so no aircraft in it can be
     * thrown out to make room for another one in it, wherever it is in the list. */
    for (size_t i = 0; i < n; i++) {
        track_t *t = ac[i].hex ? find(ac[i].hex, false, now, now, 0) : NULL;
        if (t) t->polled = now;
    }
    for (size_t i = 0; i < n; i++) {
        const mv_input_t *a = &ac[i];
        if (!a->hex || !a->hex[0]) continue;
        time_t fix = now - (time_t)lroundf(a->pos_age_s);       /* when this position was new */
        float dist, brg;
        flat(a->lat, a->lon, &dist, &brg);
        bool route_here_to   = a->route_to && strcmp(a->route_to, field.icao) == 0;
        bool route_here_from = a->route_from && strcmp(a->route_from, field.icao) == 0;
        bool is_new = find(a->hex, false, now, now, dist) == NULL;
        /* Ticket 21: only start following aircraft that could arrive or depart
         * here: within 20 nm, or with a route to or from this field. An
         * overflight 40 nm away at FL350 never could; in busy airspace those
         * filled the table. (One already followed is always updated.)       */
        if (is_new && dist > LIKELY_GONE_NM && !route_here_to && !route_here_from) continue;
        track_t *t = find(a->hex, true, fix, now, dist);
        if (t == NULL) continue;                                  /* table full this poll: next time */
        t->polled = now;                                          /* in this poll: not to be thrown out */
        if (!is_new && fix <= t->seen) continue;                  /* the same old position again */
        int agl = a->on_ground ? 0 : a->alt_ft - field.elev_ft;
        bool descending = !a->on_ground && (a->vrate_fpm < -CLIMB_FPM || (!is_new && t->agl_ft - agl >= 100));
        bool climbing   = !a->on_ground && (a->vrate_fpm > CLIMB_FPM || (!is_new && agl - t->agl_ft >= 100));
        bool closing    = !is_new && dist < t->dist_nm;
        float to_field  = fmodf(brg + 180.0f, 360.0f);           /* the way to the field */

        copy(t->callsign, sizeof(t->callsign), a->callsign);
        copy(t->tail, sizeof(t->tail), a->blocked ? "Blocked" : a->reg);
        copy(t->type, sizeof(t->type), a->type);
        copy(t->from, sizeof(t->from), a->route_from);
        copy(t->to, sizeof(t->to), a->route_to);

        /* Departures ---------------------------------------------------- */
        if (is_new && !a->on_ground && agl < DEP_FIRST_AGL && dist <= DEP_FIRST_NM && route_here_from) {
            t->state = MV_DEPARTED;                               /* first seen just after take-off */
            t->departed = now;
            log_event(t, false, false, now);
        } else if (t->at_field && !a->on_ground && climbing && dist <= GROUND_NM && t->state != MV_DEPARTED) {
            t->state = MV_DEPARTED;                               /* on the ground here, now climbing away */
            t->at_field = false;
            t->departed = now;
            log_event(t, false, false, now);
        }

        /* Arrivals ------------------------------------------------------ */
        if (a->on_ground && dist <= GROUND_NM) {
            if ((t->state == MV_ARRIVING || t->state == MV_LIKELY) || (t->was_airborne && t->state != MV_LANDED && t->state != MV_DEPARTED)) {
                t->state = MV_LANDED;                             /* seen on the runway or taxiing */
                log_event(t, true, false, now);
            } else if (t->state == MV_DEPARTED) {
                t->state = MV_NONE;                               /* back on the ground: a new cycle */
            }
            t->at_field = true;
        } else if (!a->on_ground && t->state != MV_LANDED && t->state != MV_DEPARTED) {
            bool likely_now = dist <= LIKELY_NM && descending && agl < LIKELY_AGL_FT
                           && angle_between(a->track_deg, to_field) <= LIKELY_DEG;
            if (t->state != MV_LIKELY) t->likely_polls = likely_now ? t->likely_polls + 1 : 0;
            if (t->state == MV_LIKELY && dist > LIKELY_GONE_NM) {
                t->state = MV_NONE;                               /* went away: e.g. a go-around elsewhere */
                t->likely_polls = 0;
            } else if (t->state != MV_LIKELY && t->likely_polls >= LIKELY_POLLS) {
                t->state = MV_LIKELY;                             /* never dropped after this */
            } else if (t->state != MV_LIKELY) {
                float eta_min = a->gs_kt ? dist / a->gs_kt * 60.0f : 1e9f;
                bool arriving = route_here_to && (closing || t->state == MV_ARRIVING)
                             && (dist <= ARRIVING_NM || eta_min <= ARRIVING_MIN);
                t->state = arriving ? MV_ARRIVING : MV_NONE;
            }
        } else if (!a->on_ground && ((t->state == MV_LANDED && dist > LIKELY_GONE_NM)
                                     || (t->state == MV_DEPARTED && dist > DEPART_GONE_NM))) {
            t->state = MV_NONE;                                   /* long gone: ready for next time */
        }

        if (!a->on_ground) t->was_airborne = true;
        t->descending = descending;
        t->dist_nm = dist;
        t->agl_ft = agl;
        t->gs_kt = a->gs_kt;
        t->alt_ft = a->alt_ft;
        t->seen = fix;
    }

    /* Aircraft not in this poll: lost on short final = landed (inferred). */
    for (int i = 0; i < MV_TRACK_MAX; i++) {
        track_t *t = &tracks[i];
        if (!t->hex[0]) continue;
        if ((t->state == MV_ARRIVING || t->state == MV_LIKELY) && now - t->seen >= LOST_S
            && t->dist_nm <= LOST_NM && t->agl_ft < LOST_AGL_FT && t->descending) {
            t->state = MV_LANDED;
            log_event(t, true, true, t->seen);                    /* "~": when we last saw it */
        }
        if (now - t->seen > FORGET_S) memset(t, 0, sizeof(*t));
    }
}

size_t mv_events(mv_event_t *out, size_t max)
{
    size_t n = log_n < max ? log_n : max;
    memcpy(out, log_, n * sizeof(mv_event_t));
    return n;
}

size_t mv_arriving(mv_arriving_t *out, size_t max)
{
    size_t n = 0;
    if (tracks == NULL || max == 0) return 0;
    time_t newest = 0;
    for (int i = 0; i < MV_TRACK_MAX; i++) if (tracks[i].seen > newest) newest = tracks[i].seen;
    for (int i = 0; i < MV_TRACK_MAX; i++) {
        const track_t *t = &tracks[i];
        if (!t->hex[0] || (t->state != MV_ARRIVING && t->state != MV_LIKELY) || newest - t->seen > SHOW_S) continue;
        mv_arriving_t r = { 0 };
        copy(r.hex, sizeof(r.hex), t->hex);
        copy(r.callsign, sizeof(r.callsign), t->callsign);
        copy(r.from, sizeof(r.from), t->from);
        r.likely = t->state == MV_LIKELY;
        r.dist_nm = t->dist_nm;
        r.eta_min = t->gs_kt ? (int)lroundf(t->dist_nm / t->gs_kt * 60.0f) : -1;
        size_t j = n < max ? n : max - 1;                         /* insertion sort by distance */
        if (n >= max && r.dist_nm >= out[max - 1].dist_nm) continue;
        while (j > 0 && out[j - 1].dist_nm > r.dist_nm) {
            if (j < max) out[j] = out[j - 1];
            j--;
        }
        out[j] = r;
        if (n < max) n++;
    }
    return n;
}

size_t mv_departing(mv_departing_t *out, size_t max)
{
    size_t n = 0;
    if (tracks == NULL || max == 0) return 0;
    time_t newest = 0;
    for (int i = 0; i < MV_TRACK_MAX; i++) if (tracks[i].seen > newest) newest = tracks[i].seen;
    const track_t *pick[MV_TRACK_MAX];
    for (int i = 0; i < MV_TRACK_MAX; i++) {
        const track_t *t = &tracks[i];
        if (!t->hex[0] || t->state != MV_DEPARTED || newest - t->seen > SHOW_S || t->dist_nm > DEPART_GONE_NM) continue;
        size_t j = n++;                                           /* insertion sort: newest departure first */
        while (j > 0 && pick[j - 1]->departed < t->departed) { pick[j] = pick[j - 1]; j--; }
        pick[j] = t;
    }
    if (n > max) n = max;                                         /* older ones knocked off */
    for (size_t i = 0; i < n; i++) {
        mv_departing_t *r = &out[i];
        memset(r, 0, sizeof(*r));
        copy(r->hex, sizeof(r->hex), pick[i]->hex);
        copy(r->callsign, sizeof(r->callsign), pick[i]->callsign);
        copy(r->to, sizeof(r->to), pick[i]->to);
        r->dist_nm = pick[i]->dist_nm;
        r->alt_ft = pick[i]->alt_ft;
    }
    return n;
}

mv_state_t mv_state_of(const char *hex)
{
    if (tracks == NULL) return MV_NONE;
    for (int i = 0; i < MV_TRACK_MAX; i++) {
        if (tracks[i].hex[0] && strcmp(tracks[i].hex, hex) == 0) return tracks[i].state;
    }
    return MV_NONE;
}
