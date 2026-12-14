/*
 * ESP32 Plane Radar · adsb.h: fetch live traffic from adsb.fi in the background.
 * Tickets 12, 15 and 17 (GJA-1019, GJA-1022, GJA-1024).
 *
 * A worker task fetches https://opendata.adsb.fi/api/v3/lat/../lon/../dist/{nm}
 * every 5 s while Wi-Fi is up, parses it (adsb_parse.c), works out distances,
 * keeps the nearest TRAFFIC_MAX, and posts a finished batch to a queue. The
 * screen task takes batches from the queue: the network never touches LVGL.
 *
 * Ticket 15: the same task also runs the movements state machine
 * (movements.c) on EVERY aircraft within 50 nm of the watched airfield, not
 * just the 30 shown, and sends the Arriving list and the last 8 events with
 * each batch. It always fetches at least 50 nm for that.
 *
 * Ticket 24: and the runway in use at the radar's centre (runway_use.c),
 * from the aircraft lined up with its runways, sent with each batch too.
 *
 * Data: adsb.fi (https://adsb.fi), personal non-commercial use, at most one
 * request per second. We ask every 5 s and back off on errors.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "airports.h"
#include "movements.h"
#include "runway_use.h"              /* ticket 24 */
#include "traffic.h"

typedef struct {
    aircraft_t ac[TRAFFIC_MAX];  /* nearest first (flying before ground)     */
    size_t   n;                  /* how many in ac[]                          */
    size_t   received;           /* aircraft in total (ADS-B + OGN)           */
    size_t   from_ogn;           /* of which from OGN (ticket 17)             */
    size_t   blocked;            /* privacy-blocked among them                */
    uint32_t fetch_ms;           /* request + download time                   */
    size_t   bytes;              /* size of the JSON                          */
    /* Ticket 15: the Movements board, as of this batch. */
    bool     movements_ready;    /* false until the network clock is set      */
    mv_arriving_t arriving[MV_ARRIVING_MAX];
    size_t   n_arriving;
    mv_departing_t departing[MV_DEPARTING_MAX];   /* ticket 18 */
    size_t   n_departing;
    mv_event_t events[MV_LOG_MAX];   /* newest first */
    size_t   n_events;
    /* Ticket 24: the runway in use at use.code (the centre when it was fetched). */
    bool     use_ready;          /* false until the network clock is set      */
    ru_result_t use;
} adsb_batch_t;

/* Where to look: the radar's centre and display range (called by the task). */
typedef void (*adsb_where_fn)(double *lat, double *lon, unsigned *range_nm);

/* Start the worker. It waits for 'online_bit' in 'net' (set when Wi-Fi has an
 * IP address) and sends adsb_batch_t pointers to 'out'. The receiver must
 * free() each batch.                                                         */
void adsb_start(EventGroupHandle_t net, EventBits_t online_bit, QueueHandle_t out, adsb_where_fn where);

/* The centre or range changed: fetch now instead of waiting up to 5 s. */
void adsb_refresh_now(void);

/* Ticket 17: where traffic comes from. OGN = only the Open Glider Network
 * (no adsb.fi requests); BOTH = merged, adsb.fi winning duplicates.      */
#define ADSB_SOURCE_ADSB 0
#define ADSB_SOURCE_OGN  1
#define ADSB_SOURCE_BOTH 2
void adsb_set_source(uint8_t mode);

/* Ticket 15: watch this airfield for arrivals and departures (normally the
 * radar's centre). Changing it starts the Movements board afresh (the
 * log is kept). Ticket 18: the fetch widens to cover it if it isn't the
 * centre (up to adsb.fi's 250 nm); OGN follows the centre (ogn_watch).  */
void adsb_watch(const airport_t *field);

/* Ticket 24: work out the runway in use here (the radar's centre).
 * Changing it starts afresh: what was seen at the last one is forgotten. */
void adsb_runways_at(const airport_t *airport);
