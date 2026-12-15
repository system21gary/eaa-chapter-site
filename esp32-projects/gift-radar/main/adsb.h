/*
 * Mom's Radar · adsb.h: live traffic from adsb.fi in the background.
 * From Plane Radar 1.0 (tickets 12, 17, 24), made smaller for the gift.
 *
 * A worker task fetches https://opendata.adsb.fi/api/v3/lat/../lon/../dist/{nm}
 * every 5 s while Wi-Fi is up, parses it (adsb_parse.c), works out distances,
 * keeps the nearest TRAFFIC_MAX, and posts a finished batch to a queue. The
 * screen task takes batches from the queue: the network never touches LVGL.
 *
 * Ticket 24: and the runway in use at the radar's centre (runway_use.c),
 * from the aircraft lined up with its runways, sent with each batch too.
 *
 * Gift: every 30 s it also asks for Gary's two aircraft (gary.h).
 *
 * Data: adsb.fi (https://adsb.fi), personal non-commercial use, at most one
 * request per second, credited on screen with its address.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "airports.h"
#include "runway_use.h"              /* ticket 24 */
#include "traffic.h"

typedef struct {
    aircraft_t ac[TRAFFIC_MAX];  /* nearest first (flying before ground)     */
    size_t   n;                  /* how many in ac[]                          */
    size_t   received;           /* aircraft in total                         */
    size_t   blocked;            /* privacy-blocked among them                */
    uint32_t fetch_ms;           /* request + download time                   */
    size_t   bytes;              /* size of the JSON                          */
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

/* Fetch now instead of waiting up to 5 s. */
void adsb_refresh_now(void);

/* Ticket 24: work out the runway in use here (the radar's centre). */
void adsb_runways_at(const airport_t *airport);
