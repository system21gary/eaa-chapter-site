/*
 * ESP32 Plane Radar · airports.h: the airports the radar can centre on.
 * Ticket 10 (GJA-1017) started with 9 hand-typed airports. Ticket 18
 * (GJA-1025): about 18,000, generated from OurAirports by
 * tools/make_airports.py into airports_data.c (kept in flash).
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* One runway in an airport's diagram: its two ends in pixels from the
 * airport, x east, y south (screen), north up. Not to scale (stage 4).  */
typedef struct { int8_t x1, y1, x2, y2; } runway_t;

typedef struct {
    const char *code;     /* what we show: "EGBB", "4B0", "5B2"              */
    const char *icao;     /* ICAO code: "EGBB", "K5B2"; "" if none            */
    const char *iata;     /* "BHX", or "" if none                            */
    const char *name;     /* "Birmingham Airport" (plain ASCII)              */
    float   lat, lon;     /* degrees: float is good to about a metre here     */
    int16_t elev_ft;      /* elevation, feet (EGBB: UK AIP; others OurAirports) */
    uint8_t rank;         /* 0 large, 1 medium, 2 small: breaks ties          */
    uint8_t rwy_count;    /* runways in its diagram (0 = none known)          */
    uint16_t rwy_first;   /* ... starting at RUNWAYS[rwy_first]                */
} airport_t;

/* The generated table (airports_data.c), sorted by code. */
extern const airport_t AIRPORTS[];
extern const size_t AIRPORT_COUNT;
extern const runway_t RUNWAYS[];

/* Find by shown code, ICAO or IATA, ignoring upper/lower case. NULL if
 * unknown. An exact code or ICAO match wins over an IATA match.         */
const airport_t *airport_find(const char *code);

/* The quick-pick buttons, in order. */
const airport_t *airport_preset(size_t i);
size_t airport_preset_count(void);
