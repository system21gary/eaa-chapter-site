/*
 * ESP32 Plane Radar · airports.c. Ticket 10 (GJA-1017).
 * Positions and elevations from OurAirports (airports.csv, 28 Nov 2026),
 * except EGBB's elevation: 339 ft from the UK AIP (EGBB AD 2.2, AIRAC
 * 26 Nov 2026). Ticket 15 uses it for "height above the field".
 * YBLA (Benalla, Victoria, Australia) added for glider traffic: the Gliding
 * Club of Victoria flies there, and its OGN receiver is named "YBLA".
 */
#include "airports.h"

#include <strings.h>

static const airport_t AIRPORTS[] = {
    /* code    icao    iata   name                                      lat         lon         elev */
    { "EGBB", "EGBB", "BHX", "Birmingham Airport",                     52.453899,  -1.748030,  339 },
    { "EGNX", "EGNX", "EMA", "East Midlands Airport",                  52.831100,  -1.328060,  306 },
    { "EGBO", "EGBO", "",    "Wolverhampton Halfpenny Green",          52.517502,  -2.259440,  283 },
    { "EGBW", "EGBW", "",    "Wellesbourne Mountford",                 52.189353,  -1.614089,  159 },
    { "EGBJ", "EGBJ", "GLO", "Gloucestershire Airport",                51.894199,  -2.167220,  101 },
    { "EGBM", "EGBM", "",    "Tatenhill Airfield",                     52.814310,  -1.767942,  439 },
    { "KALB", "KALB", "ALB", "Albany International",                   42.748299, -73.801697,  285 },
    { "4B0",  "4B0",  "",    "South Albany Airport",                   42.560699, -73.833900,  196 },
    { "5B2",  "K5B2", "",    "Saratoga County Airport",                43.051300, -73.861198,  434 },
    { "YBLA", "YBLA", "BLN", "Benalla Airport",                       -36.551899, 146.007004,  569 },
};
#define AIRPORT_COUNT (sizeof(AIRPORTS) / sizeof(AIRPORTS[0]))

/* The quick-pick buttons: Birmingham first, then the Albany set, then a
 * busy gliding site (Benalla: when it's night here, it's day there).    */
static const char *PRESETS[] = { "EGBB", "EGNX", "EGBO", "EGBW", "EGBJ", "KALB", "4B0", "5B2", "YBLA" };
#define PRESET_COUNT (sizeof(PRESETS) / sizeof(PRESETS[0]))

const airport_t *airport_find(const char *code)
{
    if (code == NULL || code[0] == '\0') return NULL;
    for (size_t i = 0; i < AIRPORT_COUNT; i++) {
        const airport_t *a = &AIRPORTS[i];
        if (strcasecmp(code, a->code) == 0 || strcasecmp(code, a->icao) == 0 ||
            (a->iata[0] && strcasecmp(code, a->iata) == 0)) {
            return a;
        }
    }
    return NULL;
}

const airport_t *airport_preset(size_t i)
{
    return i < PRESET_COUNT ? airport_find(PRESETS[i]) : NULL;
}

size_t airport_preset_count(void)
{
    return PRESET_COUNT;
}
