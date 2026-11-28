/*
 * ESP32 Plane Radar · adsb.c. Ticket 12 (GJA-1019).
 */
#include "adsb.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "adsb_parse.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"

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
    esp_http_client_handle_t client = NULL;
    uint32_t wait_ms = POLL_MS;
    if (all == NULL) {
        ESP_LOGE(TAG, "No PSRAM for the parse buffer");
        vTaskDelete(NULL);
    }
    ESP_LOGI(TAG, "Task started, waiting for Wi-Fi");
    bool first_fetch = true;

    for (;;) {
        /* Sleep until Wi-Fi has an IP address (instant if it already has). */
        xEventGroupWaitBits(net_events, online, pdFALSE, pdTRUE, portMAX_DELAY);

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
        uint32_t ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);

        bool ok = false;
        if (err == ESP_OK && status == 200 && !body.too_big && body.len > 0) {
            adsb_stats_t st;
            int n = adsb_parse(body.data, body.len, all, PARSE_MAX, &st);
            if (n >= 0) {
                traffic_compute_geometry(all, (size_t)n, lat, lon);
                traffic_sort(all, (size_t)n);
                adsb_batch_t *b = heap_caps_malloc(sizeof(*b), MALLOC_CAP_SPIRAM);
                if (b) {
                    b->n = (size_t)n < TRAFFIC_MAX ? (size_t)n : TRAFFIC_MAX;
                    memcpy(b->ac, all, b->n * sizeof(aircraft_t));
                    b->received = (size_t)n;
                    b->blocked = st.blocked;
                    b->fetch_ms = ms;
                    b->bytes = body.len;
                    if (xQueueSend(out_queue, &b, 0) != pdTRUE) free(b);   /* screen busy: skip this one */
                }
                ESP_LOGI(TAG, "%d aircraft within %u nm (%u blocked), %u bytes in %" PRIu32 " ms",
                         n, dist_nm, (unsigned)st.blocked, (unsigned)body.len, ms);
                ok = true;
            } else {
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

        wait_ms = ok ? POLL_MS : (wait_ms * 2 > BACKOFF_MAX_MS ? BACKOFF_MAX_MS : wait_ms * 2);
        if (!ok) ESP_LOGI(TAG, "Next try in %" PRIu32 " s", wait_ms / 1000);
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

void adsb_refresh_now(void)
{
    if (task) xTaskNotifyGive(task);
}
