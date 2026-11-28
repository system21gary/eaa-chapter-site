/*
 * ESP32 Plane Radar · adsb.h: fetch live traffic from adsb.fi in the background.
 * Ticket 12 (GJA-1019).
 *
 * A worker task fetches https://opendata.adsb.fi/api/v3/lat/../lon/../dist/{nm}
 * every 5 s while Wi-Fi is up, parses it (adsb_parse.c), works out distances,
 * keeps the nearest TRAFFIC_MAX, and posts a finished batch to a queue. The
 * screen task takes batches from the queue: the network never touches LVGL.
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
#include "traffic.h"

typedef struct {
    aircraft_t ac[TRAFFIC_MAX];  /* nearest first (flying before ground)     */
    size_t   n;                  /* how many in ac[]                          */
    size_t   received;           /* aircraft with a position in the response  */
    size_t   blocked;            /* privacy-blocked among them                */
    uint32_t fetch_ms;           /* request + download time                   */
    size_t   bytes;              /* size of the JSON                          */
} adsb_batch_t;

/* Where to look: the radar's centre and display range (called by the task). */
typedef void (*adsb_where_fn)(double *lat, double *lon, unsigned *range_nm);

/* Start the worker. It waits for 'online_bit' in 'net' (set when Wi-Fi has an
 * IP address) and sends adsb_batch_t pointers to 'out'. The receiver must
 * free() each batch.                                                         */
void adsb_start(EventGroupHandle_t net, EventBits_t online_bit, QueueHandle_t out, adsb_where_fn where);

/* The centre or range changed: fetch now instead of waiting up to 5 s. */
void adsb_refresh_now(void);
