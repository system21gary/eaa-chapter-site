/*
 * ESP32 Plane Radar · runway_use.c. Ticket 24 (runway in use).
 */
#include "runway_use.h"

#include <math.h>
#include <string.h>

/* The numbers, in one place (runway_use.h says what they mean). */
#define NEAR_NM       6.0f       /* arrivals: up to 6 nm before the threshold   */
#define PAST_FT       1000.0f    /* ... or just past it (the touchdown zone)    */
#define CLIMB_NM      4.0f       /* departures: up to 4 nm beyond the far end   */
#define LINE_FT       1000.0f    /* the funnel: 1,000 ft either side at the runway, */
#define WIDEN         0.07f      /* ... plus 7% of the distance out (4 degrees) */
#define GUESS_FT      3000.0f    /* ... plus this when its position is a guess  */
#define TRACK_DEG     20.0f      /* flying the runway's way                     */
#define GLIDE_FT_NM   350.0f     /* 3 degrees is about 318 ft per nm ...        */
#define GLIDE_PAD_FT  400.0f     /* ... plus a margin                           */
#define ARR_MAX_FT    3000       /* arrivals below this above the field         */
#define DEP_MAX_FT    4000       /* departures below this                       */
#define CLIMB_FPM     300        /* climbing: more than this, or 100 ft higher than last time */
#define MIN_GS_KT     40         /* slower: a helicopter, or taxiing            */
#define POLLS         2          /* qualifying positions before it counts       */
#define STREAK_S      60         /* ... no more than a minute apart             */
#define AGAIN_S       300        /* one aircraft counts once in 5 minutes       */
#define KEEP_S        3600       /* movements older than an hour don't vote     */
#define AGREE_DEG     30.0f      /* two movements agree: same way, within 30    */
#define FORGET_S      300        /* aircraft unseen for 5 minutes are forgotten */
#define TRACKS        32         /* aircraft followed at once (only those low and near) */
#define FT_PER_NM     6076.0f
#define DEG2RAD       (M_PI / 180.0)

typedef struct {
    char    hex[7];
    time_t  fix;                 /* its last position's time            */
    int32_t agl_ft;              /* ... and height then                 */
    int8_t  rwy;                 /* the movement it looks like: runway, */
    uint8_t end;                 /*   way,                              */
    bool    arrival;             /*   arriving or departing             */
    uint8_t streak;              /*   positions so far                  */
    time_t  streak_at;           /*   the last of them                  */
    time_t  counted;             /* when it last counted (0: never)     */
} track_t;

static ru_field_t field;
static track_t tracks[TRACKS];
static ru_seen_t seen[RU_SEEN_MAX];  /* newest first */
static size_t seen_n;
static float shown = -1;             /* the way the last answer went: a tie keeps it */

static void copy(char *dst, size_t size, const char *src)
{
    size_t i = 0;
    for (; src && src[i] && i + 1 < size; i++) dst[i] = src[i];
    dst[i] = '\0';
}

/* Smallest angle between two directions, 0..180. */
static float angle_between(float a, float b)
{
    float d = fmodf(fabsf(a - b), 360.0f);
    return d > 180.0f ? 360.0f - d : d;
}

/* Which way a movement on runway r, end 'end', goes: degrees true. */
static float way(size_t r, int end)
{
    return fmodf(field.rwy[r].hdg + (end ? 180.0f : 0.0f), 360.0f);
}

void ru_reset(const ru_field_t *f)
{
    field = *f;
    memset(tracks, 0, sizeof(tracks));
    seen_n = 0;
    shown = -1;
}

static track_t *find(const char *hex, time_t now)
{
    track_t *free_slot = NULL, *oldest = NULL;
    for (int i = 0; i < TRACKS; i++) {
        track_t *t = &tracks[i];
        if (t->hex[0] && strcmp(t->hex, hex) == 0) return t;
        if (t->hex[0] && now - t->fix > FORGET_S) memset(t, 0, sizeof(*t));
        if (!t->hex[0]) { if (!free_slot) free_slot = t; continue; }
        if (!oldest || t->fix < oldest->fix) oldest = t;
    }
    track_t *t = free_slot ? free_slot : oldest;           /* full: the longest unseen goes */
    memset(t, 0, sizeof(*t));
    copy(t->hex, sizeof(t->hex), hex);
    t->rwy = -1;
    return t;
}

/* Is this position a movement? On which runway, which way, arriving or
 * departing? Every end of every runway is tried; the nearest centreline
 * wins (parallel runways). Returns false if it's none of them.          */
static bool classify(float east, float north, const ru_input_t *a, int32_t agl, bool climbing,
                     int *rwy, int *end, bool *arrival)
{
    float best = 1e9f;
    for (size_t r = 0; r < field.n; r++) {
        const runway_info_t *ri = &field.rwy[r];
        if (ri->length_ft == 0) continue;
        float half = ri->length_ft / 2.0f, extra = ri->guessed ? GUESS_FT : 0.0f;
        for (int e = 0; e < 2; e++) {
            float d = way(r, e);
            if (angle_between(a->track_deg, d) > TRACK_DEG) continue;
            float x = east - ri->east_ft, y = north - ri->north_ft;
            float s = sinf(d * (float)DEG2RAD), c = cosf(d * (float)DEG2RAD);
            float along = x * s + y * c;                  /* ft past the runway's middle, its way */
            float cross = fabsf(x * c - y * s);           /* ft off the centreline     */
            float before = -half - along;                 /* ft before the threshold   */
            float beyond = along - half;                  /* ft beyond the far end     */
            if (!climbing && before > -PAST_FT && before <= NEAR_NM * FT_PER_NM && agl <= ARR_MAX_FT
                && agl <= GLIDE_PAD_FT + GLIDE_FT_NM * fmaxf(before, 0.0f) / FT_PER_NM
                && cross <= LINE_FT + WIDEN * fmaxf(before, 0.0f) + extra && cross < best) {
                best = cross; *rwy = (int)r; *end = e; *arrival = true;
            }
            if (climbing && along >= -half && beyond <= CLIMB_NM * FT_PER_NM && agl <= DEP_MAX_FT
                && cross <= LINE_FT + WIDEN * fmaxf(beyond, 0.0f) + extra && cross < best) {
                best = cross; *rwy = (int)r; *end = e; *arrival = false;
            }
        }
    }
    return best < 1e9f;
}

static void remember(const track_t *t, const char *callsign)
{
    memmove(&seen[1], &seen[0], (RU_SEEN_MAX - 1) * sizeof(ru_seen_t));   /* newest first */
    ru_seen_t *s = &seen[0];
    memset(s, 0, sizeof(*s));
    s->when = t->streak_at;
    s->arrival = t->arrival;
    s->rwy = (uint8_t)t->rwy;
    s->end = t->end;
    const runway_info_t *ri = &field.rwy[t->rwy];
    copy(s->name, sizeof(s->name), t->end ? ri->he : ri->le);
    copy(s->callsign, sizeof(s->callsign), callsign && callsign[0] ? callsign : "?");
    if (seen_n < RU_SEEN_MAX) seen_n++;
}

void ru_update(const ru_input_t *ac, size_t n, time_t now)
{
    if (field.n == 0) return;                                 /* no runways known here */
    double k = cos(field.lat * DEG2RAD);
    for (size_t i = 0; i < n; i++) {
        const ru_input_t *a = &ac[i];
        if (!a->hex || !a->hex[0] || a->on_ground || a->gs_kt < MIN_GS_KT) continue;
        if (a->alt_ft < -2000 || a->alt_ft > 60000 || !isfinite(a->lat) || !isfinite(a->lon)) continue;   /* nonsense */
        int32_t agl = a->alt_ft - field.elev_ft;
        if (agl > DEP_MAX_FT) continue;
        float east = (float)((a->lon - field.lon) * 60.0 * k * FT_PER_NM);   /* feet from the airport */
        float north = (float)((a->lat - field.lat) * 60.0 * FT_PER_NM);
        if (hypotf(east, north) > (NEAR_NM + 4.0f) * FT_PER_NM) continue;   /* too far to be one */
        time_t fix = now - (time_t)lroundf(a->pos_age_s);
        track_t *t = find(a->hex, now);
        if (t->fix && fix <= t->fix) continue;                /* the same old position again */
        bool climbing = a->vrate_fpm > CLIMB_FPM || (t->fix && agl - t->agl_ft >= 100);
        t->fix = fix;
        t->agl_ft = agl;
        int rwy, end;
        bool arrival;
        if (!classify(east, north, a, agl, climbing, &rwy, &end, &arrival)) continue;
        if (t->streak && rwy == t->rwy && end == t->end && arrival == t->arrival && fix - t->streak_at <= STREAK_S) {
            if (t->streak < 255) t->streak++;
        } else {
            t->rwy = (int8_t)rwy; t->end = (uint8_t)end; t->arrival = arrival; t->streak = 1;
        }
        t->streak_at = fix;
        if (t->streak >= POLLS && (t->counted == 0 || fix - t->counted >= AGAIN_S)) {
            t->counted = fix;
            remember(t, a->callsign);
        }
    }
}

void ru_get(ru_result_t *out, time_t now)
{
    memset(out, 0, sizeof(*out));
    copy(out->code, sizeof(out->code), field.code);
    out->rwy = -1;
    memcpy(out->seen, seen, seen_n * sizeof(ru_seen_t));
    out->n_seen = seen_n;
    if (seen_n) out->newest = seen[0].when;

    size_t voters = 0;                                        /* the newest few, in the last hour */
    while (voters < seen_n && voters < RU_VOTES && now - seen[voters].when <= KEEP_S) voters++;
    if (voters == 0) { shown = -1; return; }
    size_t win = 0;
    int most = 0;
    bool kept = false;                                        /* the winner goes the way we said last time */
    for (size_t i = 0; i < voters; i++) {                     /* newest first */
        int agree = 0;
        for (size_t j = 0; j < voters; j++)
            if (angle_between(way(seen[i].rwy, seen[i].end), way(seen[j].rwy, seen[j].end)) <= AGREE_DEG) agree++;
        bool same = shown >= 0 && angle_between(way(seen[i].rwy, seen[i].end), shown) <= AGREE_DEG;
        if (agree > most || (agree == most && same && !kept)) { most = agree; win = i; kept = same; }
    }                                                         /* a tie: what we said before, else the newest */
    float w = way(seen[win].rwy, seen[win].end);
    shown = w;
    out->rwy = seen[win].rwy;
    out->end = seen[win].end;
    out->hdg = (uint16_t)lroundf(w) % 360;
    out->votes = (uint8_t)most;
    out->of = (uint8_t)voters;
    const char *pick[RU_VOTES];                               /* "27L 27R": each name once, */
    size_t np = 0;                                            /* in order, so it doesn't jump about */
    for (size_t j = 0; j < voters; j++) {
        if (angle_between(w, way(seen[j].rwy, seen[j].end)) > AGREE_DEG) continue;
        size_t k = 0;
        while (k < np && strcmp(pick[k], seen[j].name) < 0) k++;
        if (k < np && strcmp(pick[k], seen[j].name) == 0) continue;
        memmove(&pick[k + 1], &pick[k], (np - k) * sizeof(pick[0]));
        pick[k] = seen[j].name;
        np++;
    }
    for (size_t k = 0; k < np; k++) {
        size_t len = strlen(out->names);
        if (len + strlen(pick[k]) + 2 > sizeof(out->names)) break;
        if (len) strcat(out->names, " ");
        strcat(out->names, pick[k]);
    }
}
