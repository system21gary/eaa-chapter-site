/*
 * ESP32 Plane Radar · airports.c. Tickets 10 and 18 (GJA-1017, GJA-1025).
 * The table itself is airports_data.c, generated from OurAirports (public
 * domain) by tools/make_airports.py. EGBB's elevation, 339 ft, comes from
 * the UK AIP (an override in the script).
 */
#include "airports.h"

#include <string.h>
#include <strings.h>

/* The quick-pick buttons: Birmingham first, then the Albany set, then a
 * busy gliding site (Benalla: when it's night here, it's day there).    */
static const char *PRESETS[] = { "EGBB", "EGNX", "EGBO", "EGBW", "EGBJ", "KALB", "4B0", "5B2", "YBLA" };
#define PRESET_COUNT (sizeof(PRESETS) / sizeof(PRESETS[0]))

/* The codes are sorted, so the shown code is found by halving the table
 * (about 15 steps for 18,000). ICAO and IATA codes need a full look.    */
const airport_t *airport_find(const char *code)
{
    if (code == NULL || code[0] == '\0' || strlen(code) > 4) return NULL;
    size_t lo = 0, hi = AIRPORT_COUNT;
    while (lo < hi) {                                     /* binary search on the shown code */
        size_t mid = (lo + hi) / 2;
        int c = strcasecmp(code, AIRPORTS[mid].code);
        if (c == 0) return &AIRPORTS[mid];
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    const airport_t *best = NULL;                         /* then ICAO (K5B2), then IATA (BHX) */
    int best_score = 99;
    for (size_t i = 0; i < AIRPORT_COUNT; i++) {
        const airport_t *a = &AIRPORTS[i];
        int s = (a->icao[0] && strcasecmp(code, a->icao) == 0) ? 1
              : (a->iata[0] && strcasecmp(code, a->iata) == 0) ? 2 : 99;
        if (s < best_score || (s == best_score && s < 99 && a->rank < best->rank)) {
            best = a;
            best_score = s;
        }
    }
    return best;
}

const airport_t *airport_preset(size_t i)
{
    return i < PRESET_COUNT ? airport_find(PRESETS[i]) : NULL;
}

size_t airport_preset_count(void)
{
    return PRESET_COUNT;
}
