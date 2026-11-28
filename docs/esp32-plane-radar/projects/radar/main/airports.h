/*
 * ESP32 Plane Radar · airports.h: the airports the radar can centre on.
 * Ticket 10 (GJA-1017): a small hand-made table. Ticket 18 replaces it with
 * one generated from the whole OurAirports database.
 */
#pragma once
#include <stddef.h>

typedef struct {
    const char *code;     /* what we show: "EGBB", "4B0", "5B2"            */
    const char *icao;     /* ICAO / GPS code: "EGBB", "K5B2"               */
    const char *iata;     /* "BHX", or "" if none                          */
    const char *name;     /* "Birmingham Airport"                          */
    double lat, lon;      /* degrees                                       */
    int elev_ft;          /* elevation, feet (EGBB: UK AIP; others OurAirports) */
} airport_t;

/* Find by shown code, ICAO or IATA, ignoring upper/lower case. NULL if unknown. */
const airport_t *airport_find(const char *code);

/* The quick-pick buttons, in order. */
const airport_t *airport_preset(size_t i);
size_t airport_preset_count(void);
