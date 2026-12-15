/*
 * Mom's Radar · adsb.c: from Plane Radar 1.0 (tickets 12, 17, 18, 20, 24).
 * The gift keeps the radar's fetch and the runway in use; it drops
 * Movements, routes and OGN gliders, and adds Gary's two aircraft: asked
 * for by their ICAO address every 30 s, a second after a radar fetch, so
 * adsb.fi still gets at most one request a second from us.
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
#include "gary.h"

static const char *TAG = "adsb";

#define ADSB_API       "https://opendata.adsb.fi/api/v3"
#define USER_AGENT     "esp32-moms-radar/1.0"
#define ADSB_V2        "https://opendata.adsb.fi/api/v2"
#define GARY_EVERY_US  (30 * 1000000LL)       /* Gary's two aircraft: every 30 s ... */
#define GARY_FAST_US   (10 * 1000000LL)       /* ... every 10 s while one is flying (or a test) */
#define POLL_MS        5000              /* spec: every 5 seconds              */
#define BACKOFF_MAX_MS 60000             /* errors: 10, 20, 40, then 60 s       */
#define BODY_MAX       (512 * 1024)      /* 100 nm round Birmingham is ~100 KB  */
#define PARSE_MAX      400               /* aircraft parsed before keeping 30   */

static TaskHandle_t task;
static EventGroupHandle_t net_events;
static EventBits_t online;
static QueueHandle_t out_queue;
static adsb_where_fn where;
static const airport_t *volatile runways_at;   /* ticket 24: the centre (adsb_runways_at) */

#define CLOCK_OK     1700000000              /* time() after 2023: the network clock is set */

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

/* One GET into 'body' on the kept-alive client. true if it answered 200. */
static bool get(esp_http_client_handle_t *client, body_t *body, const char *url, int *status, uint32_t *ms)
{
    if (*client == NULL) {
        esp_http_client_config_t cfg = {
            .url = url,
            .event_handler = on_http_event,
            .user_data = body,
            .crt_bundle_attach = esp_crt_bundle_attach,   /* check adsb.fi's certificate */
            .timeout_ms = 10000,
            .user_agent = USER_AGENT,
            .keep_alive_enable = true,                     /* reuse the TLS connection */
        };
        *client = esp_http_client_init(&cfg);
    } else {
        esp_http_client_set_url(*client, url);
    }
    body->len = 0;
    body->too_big = false;
    int64_t t0 = esp_timer_get_time();
    esp_err_t err = *client ? esp_http_client_perform(*client) : ESP_ERR_NO_MEM;
    *status = *client ? esp_http_client_get_status_code(*client) : 0;
    *ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    if (err == ESP_OK && *status == 200 && !body->too_big && body->len > 0) return true;
    ESP_LOGW(TAG, "Fetch failed: %s, HTTP %d%s, %" PRIu32 " ms", esp_err_to_name(err), *status,
             body->too_big ? ", reply too big" : "", *ms);
    if (*client) esp_http_client_cleanup(*client);         /* start afresh next time */
    *client = NULL;
    return false;
}

/* Gary's two aircraft, by their ICAO addresses (gary.h), anywhere; and a
 * test aircraft from the settings page, if there is one. */
static void gary_poll(esp_http_client_handle_t *client, body_t *body, aircraft_t *all)
{
    int status;
    uint32_t ms;
    vTaskDelay(pdMS_TO_TICKS(1100));                       /* adsb.fi: one request a second */
    char url[96], hexes[32];
    gary_hexes(hexes, sizeof(hexes));
    snprintf(url, sizeof(url), ADSB_V2 "/hex/%s", hexes);
    if (!get(client, body, url, &status, &ms)) return;
    adsb_stats_t st = { 0 };
    int n = adsb_parse(body->data, body->len, all, PARSE_MAX, &st);
    if (n < 0) { ESP_LOGW(TAG, "Gary: the reply was not valid JSON"); return; }
    if (n > 0) ESP_LOGI(TAG, "Gary: %d of his aircraft heard on adsb.fi", n);
    gary_take_adsb(all, (size_t)n);
}

static void adsb_task(void *arg)
{
    body_t body = { 0 };
    aircraft_t *all = heap_caps_calloc(PARSE_MAX, sizeof(aircraft_t), MALLOC_CAP_SPIRAM);
    ru_input_t *ru_in = heap_caps_calloc(PARSE_MAX, sizeof(ru_input_t), MALLOC_CAP_SPIRAM);   /* ticket 24 */
    esp_http_client_handle_t client = NULL;
    uint32_t wait_ms = POLL_MS;
    if (all == NULL || ru_in == NULL) {
        ESP_LOGE(TAG, "No PSRAM for the parse buffer");
        vTaskDelete(NULL);
    }
    ESP_LOGI(TAG, "Task started, waiting for Wi-Fi");
    bool first_fetch = true;
    int64_t next_gary_us = 0;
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
        char url[128];
        snprintf(url, sizeof(url), ADSB_API "/lat/%.6f/lon/%.6f/dist/%u", lat, lon, dist_nm);
        if (first_fetch) {
            first_fetch = false;
            ESP_LOGI(TAG, "Wi-Fi is up, first fetch: %s", url);
        }
        int status;
        uint32_t ms = 0;
        adsb_stats_t st = { 0 };
        int n = 0;
        bool ok = get(&client, &body, url, &status, &ms);
        if (ok) {
            n = adsb_parse(body.data, body.len, all, PARSE_MAX, &st);
            if (n < 0) {
                ok = false;
                n = 0;
                ESP_LOGW(TAG, "Reply was not valid JSON (%u bytes)", (unsigned)body.len);
            } else {
                ESP_LOGD(TAG, "%d aircraft within %u nm (%u blocked), %u bytes in %" PRIu32 " ms",
                         n, dist_nm, (unsigned)st.blocked, (unsigned)body.len, ms);
            }
        }
        if (ok) {
            size_t total = (size_t)n;
            traffic_compute_geometry(all, total, lat, lon);
            traffic_sort(all, total);
            adsb_batch_t *b = heap_caps_calloc(1, sizeof(*b), MALLOC_CAP_SPIRAM);
            if (b) {
                runways_step(all, total, ru_in, b);           /* ticket 24: everyone, before the cut */
                b->n = total < TRAFFIC_MAX ? total : TRAFFIC_MAX;
                memcpy(b->ac, all, b->n * sizeof(aircraft_t));
                b->received = total;
                b->blocked = st.blocked;
                b->fetch_ms = ms;
                b->bytes = body.len;
                if (xQueueSend(out_queue, &b, 0) != pdTRUE) free(b);   /* screen busy: skip this one */
            }
        }
        if (ok && esp_timer_get_time() >= next_gary_us) {   /* Gary: every 30 s (10 s flying), after a good fetch */
            gary_poll(&client, &body, all);
            next_gary_us = esp_timer_get_time() + (gary_poll_fast() ? GARY_FAST_US : GARY_EVERY_US);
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

void adsb_runways_at(const airport_t *airport)
{
    runways_at = airport;                    /* the task starts afresh next poll */
}

void adsb_refresh_now(void)
{
    if (task) xTaskNotifyGive(task);
}
