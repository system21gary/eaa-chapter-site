/*
 * ESP32 Plane Radar · airports.h: the airports the radar can centre on.
 * Ticket 10 (GJA-1017) started with 9 hand-typed airports. Ticket 18
 * (GJA-1025): about 18,000, generated from OurAirports by
 * tools/make_airports.py into airports_data.c (kept in flash).
 * Ticket 23 (weather): runway names and true directions too.
 * Ticket 24 (runway in use): and where each runway is, to scale.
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

/* Ticket 23 (weather): each runway's names and direction, one for every
 * RUNWAYS[] entry, in the same order. Its diagram's (x1, y1) is the 'le'
 * end: "15" at Birmingham, "33" being the 'he' end, the other way.     */
typedef struct {
    char     le[4], he[4];  /* the names painted on each end: "15", "33", "09L"  */
    uint16_t hdg;           /* direction from the le end to the he end, degrees
                               TRUE (0..359): the way you fly landing on "15"     */
    uint8_t  approx;        /* 1: only from the runway number (magnetic), so
                               within about 20 degrees; 0: from its real ends     */
    /* Ticket 24 (runway in use): where it really is, to scale. */
    uint8_t  guessed;       /* 1: its ends aren't known: east/north are a guess   */
    int16_t  east_ft, north_ft;   /* its middle, feet east and north of the airport */
    uint16_t length_ft;     /* from end to end                                     */
} runway_info_t;

/* The generated table (airports_data.c), sorted by code. */
extern const airport_t AIRPORTS[];
extern const size_t AIRPORT_COUNT;
extern const runway_t RUNWAYS[];
extern const runway_info_t RUNWAY_INFO[];      /* ticket 23 */

/* Find by shown code, ICAO or IATA, ignoring upper/lower case. NULL if
 * unknown. An exact code or ICAO match wins over an IATA match.         */
const airport_t *airport_find(const char *code);

/* The quick-pick buttons, in order. */
const airport_t *airport_preset(size_t i);
size_t airport_preset_count(void);
