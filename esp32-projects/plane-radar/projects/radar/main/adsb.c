/*
 * ESP32 Plane Radar · adsb.c. Tickets 12, 15, 17, 18 and 20 (GJA-1019, GJA-1022, GJA-1024, GJA-1025, GJA-1027);
 * ticket 24 (the runway in use).
 */
#include "adsb.h"
#include "health.h"                     /* ticket 20: the watchdog for network tasks */

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "adsb_parse.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "geo.h"
#include "ogn.h"
#include "routes.h"

static const char *TAG = "adsb";

#define ADSB_API       "https://opendata.adsb.fi/api/v3"
#define USER_AGENT     "esp32-plane-radar/1.0"
#define POLL_MS        5000              /* spec: every 5 seconds              */
#define BACKOFF_MAX_MS 60000             /* errors: 10, 20, 40, then 60 s       */
#define BODY_MAX       (512 * 1024)      /* 100 nm round Birmingham is ~100 KB  */
#define PARSE_MAX      400               /* aircraft parsed before keeping 30   */

static TaskHandle_t task;
static EventGroupHandle_t net_events;
static EventBits_t online;
static QueueHandle_t out_queue;
static adsb_where_fn where;
static const airport_t *volatile watched;   /* set by the screen task (adsb_watch) */
static const airport_t *volatile runways_at;   /* ticket 24: the centre (adsb_runways_at) */
static volatile uint8_t source_mode = ADSB_SOURCE_ADSB;   /* ticket 17: ADS-B, OGN or both */

#define MOVEMENTS_NM 50                      /* spec: arrivals from 50 nm out */
#define CLOCK_OK     1700000000              /* time() after 2023: the network clock is set */

/* Ticket 15: run the movements state machine on everything within 50 nm of
 * the watched field, and copy the board into the batch. 'in' and 'ends'
 * are PSRAM scratch space, PARSE_MAX long.                                */
static void movements_step(const aircraft_t *all, size_t n, mv_input_t *in, char (*ends)[2][5], adsb_batch_t *b)
{
    static const airport_t *field;
    static bool told;
    const airport_t *w = watched;
    if (w == NULL) return;
    if (w != field) {                        /* a new airfield: start afresh */
        mv_field_t f = { .lat = w->lat, .lon = w->lon, .elev_ft = w->elev_ft };
        strlcpy(f.icao, w->code, sizeof(f.icao));        /* the code we show ("4B0" has no ICAO) */
        mv_reset(&f);
        field = w;
        ESP_LOGI(TAG, "Movements: watching %s (elevation %d ft)", w->code, w->elev_ft);
    }
    time_t now = time(NULL);
    if (now < CLOCK_OK) {                    /* events need the real time */
        if (!told) ESP_LOGI(TAG, "Movements wait for the network clock");
        told = true;
        return;
    }
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        const aircraft_t *a = &all[i];
        float to_field, brg;                        /* ticket 18: the field may not be the centre */
        geo_flat(w->lat, w->lon, a->lat, a->lon, &to_field, &brg);
        if (to_field > MOVEMENTS_NM) continue;
        if (a->source == AC_SOURCE_OGN) continue;  /* ticket 17: the board is about ADS-B traffic */
        route_t r;
        bool known = false;
        if (!a->blocked) {
            routes_want(a->callsign, false);       /* cached ones cost nothing */
            known = routes_get(a->callsign, &r) && route_fits(&r, a->lat, a->lon);
        }
        if (known) {
            strlcpy(ends[k][0], r.from.icao, 5);
            strlcpy(ends[k][1], r.to.icao, 5);
        }
        in[k] = (mv_input_t){ a->hex, a->callsign, a->reg, a->type, a->lat, a->lon, a->alt_ft, a->on_ground,
                              a->gs_kt, a->track_deg, a->vrate_fpm, a->blocked, a->pos_age_s,
                              known ? ends[k][0] : NULL, known ? ends[k][1] : NULL };
        k++;
    }
    mv_event_t old_first;                    /* the newest event before this poll */
    bool had = mv_events(&old_first, 1) == 1;
    mv_update(in, k, now);
    b->movements_ready = true;
    b->n_arriving = mv_arriving(b->arriving, MV_ARRIVING_MAX);
    b->n_departing = mv_departing(b->departing, MV_DEPARTING_MAX);   /* ticket 18 */
    b->n_events = mv_events(b->events, MV_LOG_MAX);
    for (size_t i = 0; i < b->n_events; i++) {     /* new events are at the front */
        const mv_event_t *e = &b->events[i];
        if (had && e->when == old_first.when && e->arrival == old_first.arrival
            && strcmp(e->callsign, old_first.callsign) == 0) break;
        ESP_LOGI(TAG, "Movement: %s%s %s %s %s%s%s", e->arrival ? "ARR" : "DEP", e->inferred ? "~" : "",
                 e->callsign, e->tail, e->type, e->other_end[0] ? (e->arrival ? " from " : " to ") : "", e->other_end);
    }
}

/* Ticket 24: the runway in use at the centre. Every aircraft goes in, OGN
 * ones too (gliders at 5B2 use the runways); runway_use.c keeps only those
 * low and near. 'in' is PSRAM scratch space, PARSE_MAX long.             */
static void runways_step(const aircraft_t *all, size_t n, ru_input_t *in, adsb_batch_t *b)
{
    static const airport_t *field;
    const airport_t *w = runways_at;
    if (w == NULL) return;
    if (w != field) {                        /* a new airport: start afresh */
        ru_field_t f = { .lat = w->lat, .lon = w->lon, .elev_ft = w->elev_ft,
                         .rwy = &RUNWAY_INFO[w->rwy_first], .n = w->rwy_count };
        strlcpy(f.code, w->code, sizeof(f.code));
        ru_reset(&f);
        field = w;
    }
    time_t now = time(NULL);
    if (now < CLOCK_OK) return;              /* movements need the real time */
    for (size_t i = 0; i < n; i++) {
        const aircraft_t *a = &all[i];
        in[i] = (ru_input_t){ a->hex, a->callsign, a->lat, a->lon, a->alt_ft, a->on_ground,
                              a->gs_kt, a->track_deg, a->vrate_fpm, a->pos_age_s };
    }
    ru_result_t *r = &b->use;
    ru_get(r, now);
    time_t had = r->n_seen ? r->seen[0].when : 0;   /* for the log: anything new? */
    ru_update(in, n, now);
    ru_get(r, now);
    b->use_ready = true;
    if (r->n_seen && r->seen[0].when != had)
        ESP_LOGI(TAG, "Runway: %s %s on %s; in use: %s (%u of %u)", r->seen[0].callsign,
                 r->seen[0].arrival ? "landing" : "taking off", r->seen[0].name,
                 r->rwy >= 0 ? r->names : "?", r->votes, r->of);
}

/* The downloaded text grows in PSRAM as the pieces arrive. */
typedef struct {
    char  *data;
    size_t len, cap;
    bool   too_big;
} body_t;

static void *psram_malloc(size_t size) { return heap_caps_malloc(size, MALLOC_CAP_SPIRAM); }

/* esp_http_client calls this for each piece of the reply. It has already
 * removed "chunked" encoding, so the pieces simply join up.              */
static bool first_connect = true;               /* say "connected" once, not every 5 s */

static esp_err_t on_http_event(esp_http_client_event_t *e)
{
    if (e->event_id == HTTP_EVENT_ON_CONNECTED && first_connect) {
        first_connect = false;
        ESP_LOGI(TAG, "Connected to adsb.fi: HTTPS certificate checked");
    }
    if (e->event_id != HTTP_EVENT_ON_DATA) return ESP_OK;
    body_t *b = e->user_data;
    size_t need = b->len + (size_t)e->data_len + 1;
    if (need > b->cap) {
        size_t cap = b->cap ? b->cap : 16 * 1024;
        while (cap < need) cap *= 2;
        char *p = (cap <= BODY_MAX) ? heap_caps_realloc(b->data, cap, MALLOC_CAP_SPIRAM) : NULL;
        if (p == NULL) {
            b->too_big = true;
            return ESP_OK;
        }
        b->data = p;
        b->cap = cap;
    }
    memcpy(b->data + b->len, e->data, (size_t)e->data_len);
    b->len += (size_t)e->data_len;
    b->data[b->len] = '\0';
    return ESP_OK;
}

static void adsb_task(void *arg)
{
    body_t body = { 0 };
    aircraft_t *all = heap_caps_calloc(PARSE_MAX, sizeof(aircraft_t), MALLOC_CAP_SPIRAM);
    mv_input_t *mv_in = heap_caps_calloc(PARSE_MAX, sizeof(mv_input_t), MALLOC_CAP_SPIRAM);
    char (*mv_ends)[2][5] = heap_caps_calloc(PARSE_MAX, sizeof(*mv_ends), MALLOC_CAP_SPIRAM);
    ru_input_t *ru_in = heap_caps_calloc(PARSE_MAX, sizeof(ru_input_t), MALLOC_CAP_SPIRAM);   /* ticket 24 */
    esp_http_client_handle_t client = NULL;
    uint32_t wait_ms = POLL_MS;
    if (all == NULL || mv_in == NULL || mv_ends == NULL || ru_in == NULL) {
        ESP_LOGE(TAG, "No PSRAM for the parse buffer");
        vTaskDelete(NULL);
    }
    ESP_LOGI(TAG, "Task started, waiting for Wi-Fi");
    bool first_fetch = true;
    health_id_t hb = health_watch("adsb", 150);            /* ticket 20: longest wait is 60 s + a slow fetch */

    for (;;) {
        /* Sleep until Wi-Fi has an IP address (instant if it already has). */
        health_idle(hb);                                   /* waiting for Wi-Fi is not being stuck */
        xEventGroupWaitBits(net_events, online, pdFALSE, pdTRUE, portMAX_DELAY);
        health_beat(hb);

        double lat, lon;
        unsigned range_nm;
        where(&lat, &lon, &range_nm);
        unsigned dist_nm = (range_nm * 5 + 3) / 4;        /* 1.25 x range, rounded up. NAUTICAL MILES */
        if (dist_nm < MOVEMENTS_NM) dist_nm = MOVEMENTS_NM; /* ticket 15: arrivals from 50 nm */
        const airport_t *wf = watched;                     /* ticket 18: a held field away from the centre */
        if (wf) {                                          /* fetch far enough to cover it too */
            float d, brg;
            geo_flat(lat, lon, wf->lat, wf->lon, &d, &brg);
            unsigned need = (unsigned)d + MOVEMENTS_NM + 1;
            if (need > dist_nm) dist_nm = need > 250 ? 250 : need;   /* adsb.fi's limit: 250 nm */
        }
        uint8_t mode = source_mode;

        bool ok = false;
        int n = 0;                                         /* ADS-B aircraft in all[] */
        adsb_stats_t st = { 0 };
        uint32_t ms = 0;
        if (mode == ADSB_SOURCE_OGN) {
            ok = true;                                     /* OGN only: no adsb.fi request at all */
        } else {
            char url[128];
            snprintf(url, sizeof(url), ADSB_API "/lat/%.6f/lon/%.6f/dist/%u", lat, lon, dist_nm);
            if (first_fetch) {
                first_fetch = false;
                ESP_LOGI(TAG, "Wi-Fi is up, first fetch: %s", url);
            }
            if (client == NULL) {
                esp_http_client_config_t cfg = {
                    .url = url,
                    .event_handler = on_http_event,
                    .user_data = &body,
                    .crt_bundle_attach = esp_crt_bundle_attach,   /* check adsb.fi's certificate */
                    .timeout_ms = 10000,
                    .user_agent = USER_AGENT,
                    .keep_alive_enable = true,                     /* reuse the TLS connection */
                };
                client = esp_http_client_init(&cfg);
            } else {
                esp_http_client_set_url(client, url);
            }
            body.len = 0;
            body.too_big = false;
            int64_t t0 = esp_timer_get_time();
            esp_err_t err = client ? esp_http_client_perform(client) : ESP_ERR_NO_MEM;
            int status = client ? esp_http_client_get_status_code(client) : 0;
            ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
            if (err == ESP_OK && status == 200 && !body.too_big && body.len > 0) {
                n = adsb_parse(body.data, body.len, all, PARSE_MAX, &st);
                if (n >= 0) {
                    ok = true;
                    ESP_LOGI(TAG, "%d aircraft within %u nm (%u blocked), %u bytes in %" PRIu32 " ms",
                             n, dist_nm, (unsigned)st.blocked, (unsigned)body.len, ms);
                } else {
                    n = 0;
                    ESP_LOGW(TAG, "Reply was not valid JSON (%u bytes)", (unsigned)body.len);
                }
            } else {
                ESP_LOGW(TAG, "Fetch failed: %s, HTTP %d%s, %" PRIu32 " ms", esp_err_to_name(err), status,
                         body.too_big ? ", reply too big" : "", ms);
                ESP_LOGI(TAG, "Memory: internal %u KB free (largest block %u KB), PSRAM %u KB free",
                         (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                         (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
                         (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
                esp_http_client_cleanup(client);           /* start afresh next time */
                client = NULL;
            }
        }

        if (ok) {
            /* Ticket 17: add the OGN aircraft (privacy already applied in ogn.c).
             * In "Both", an OGN aircraft with the same ICAO address as an adsb.fi
             * one is the same aircraft (OGN relays ADS-B too): adsb.fi's wins.   */
            size_t total = (size_t)n, from_ogn = 0;
            if (mode != ADSB_SOURCE_ADSB) {
                size_t m = ogn_snapshot(all + n, PARSE_MAX - (size_t)n);
                for (size_t i = 0; i < m; i++) {
                    bool dup = false;
                    for (int j = 0; j < n && !dup; j++) dup = strcmp(all[j].hex, all[n + i].hex) == 0;
                    if (!dup) all[total++] = all[n + i];
                }
                from_ogn = total - (size_t)n;
            }
            traffic_compute_geometry(all, total, lat, lon);
            traffic_sort(all, total);
            adsb_batch_t *b = heap_caps_calloc(1, sizeof(*b), MALLOC_CAP_SPIRAM);
            if (b) {
                if (mode != ADSB_SOURCE_OGN) movements_step(all, total, mv_in, mv_ends, b);   /* ADS-B only, before the cut */
                runways_step(all, total, ru_in, b);           /* ticket 24: everyone, before the cut */
                b->n = total < TRAFFIC_MAX ? total : TRAFFIC_MAX;
                memcpy(b->ac, all, b->n * sizeof(aircraft_t));
                b->received = total;
                b->from_ogn = from_ogn;
                b->blocked = st.blocked;
                b->fetch_ms = ms;
                b->bytes = body.len;
                if (xQueueSend(out_queue, &b, 0) != pdTRUE) free(b);   /* screen busy: skip this one */
            }
            if (mode != ADSB_SOURCE_ADSB) ESP_LOGD(TAG, "OGN: %u aircraft added", (unsigned)from_ogn);
        }

        wait_ms = ok ? POLL_MS : (wait_ms * 2 > BACKOFF_MAX_MS ? BACKOFF_MAX_MS : wait_ms * 2);
        if (!ok) ESP_LOGI(TAG, "Next try in %" PRIu32 " s", wait_ms / 1000);
        health_beat(hb);                                   /* done one: alive */
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_ms));   /* wait, or wake early on refresh */
    }
}

void adsb_start(EventGroupHandle_t net, EventBits_t online_bit, QueueHandle_t out, adsb_where_fn where_cb)
{
    net_events = net;
    online = online_bit;
    out_queue = out;
    where = where_cb;
    /* cJSON makes many small allocations: put them in PSRAM, not precious RAM. */
    cJSON_Hooks hooks = { .malloc_fn = psram_malloc, .free_fn = heap_caps_free };
    cJSON_InitHooks(&hooks);
    if (xTaskCreate(adsb_task, "adsb", 10 * 1024, NULL, 4, &task) != pdPASS) {
        task = NULL;                                       /* its 10 KB stack must be internal RAM */
        ESP_LOGE(TAG, "Could not start the adsb task: internal RAM %u KB free, largest block %u KB",
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                 (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
    }
}

void adsb_watch(const airport_t *field)
{
    watched = field;                         /* one pointer: the task picks it up next poll */
    adsb_refresh_now();                      /* (ticket 18: OGN follows the radar's centre instead) */
}

void adsb_runways_at(const airport_t *airport)
{
    runways_at = airport;                    /* the task starts afresh next poll */
}

void adsb_set_source(uint8_t mode)
{
    source_mode = mode;
    ogn_enable(mode != ADSB_SOURCE_ADSB);    /* ADS-B only: hang up on OGN */
    adsb_refresh_now();
}

void adsb_refresh_now(void)
{
    if (task) xTaskNotifyGive(task);
}
