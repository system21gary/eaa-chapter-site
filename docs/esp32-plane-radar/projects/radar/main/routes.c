/*
 * ESP32 Plane Radar · routes.c. Tickets 14 and 20 (GJA-1021, GJA-1027).
 */
#include "routes.h"
#include "health.h"                     /* ticket 20: the watchdog for network tasks */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "routes";

#define HEXDB_API     "https://hexdb.io/api/v2/routes/"
#define USER_AGENT    "esp32-plane-radar/1.0"
#define CACHE_SIZE    128                    /* callsigns remembered             */
#define GAP_MS        1000                   /* at most one request a second     */
#define PAUSE_MS      30000                  /* after an error, wait 30 s        */
#define REPLY_MAX     4096                   /* a route reply is under 1 KB      */

typedef struct {
    char callsign[9];
    bool urgent;
} want_t;

typedef struct {
    route_t  route;                          /* route.callsign "" = empty slot   */
    uint32_t used;                           /* for "least recently used"        */
} slot_t;

static QueueHandle_t wants;
static SemaphoreHandle_t lock;               /* the cache is shared by two tasks */
static slot_t *cache;                        /* CACHE_SIZE of them, in PSRAM     */
static uint32_t use_clock, version;
static EventGroupHandle_t net_events;
static EventBits_t online;

typedef struct {
    char  *data;
    size_t len;
    bool   too_big;
} reply_t;

static esp_err_t on_http_event(esp_http_client_event_t *e)
{
    if (e->event_id != HTTP_EVENT_ON_DATA) return ESP_OK;
    reply_t *r = e->user_data;
    if (r->len + e->data_len + 1 > REPLY_MAX) {
        r->too_big = true;
        return ESP_OK;
    }
    memcpy(r->data + r->len, e->data, e->data_len);
    r->len += e->data_len;
    r->data[r->len] = '\0';
    return ESP_OK;
}

/* Find a callsign in the cache (call with the lock held). */
static slot_t *find(const char *callsign)
{
    for (int i = 0; i < CACHE_SIZE; i++) {
        if (cache[i].route.callsign[0] && strcmp(cache[i].route.callsign, callsign) == 0) return &cache[i];
    }
    return NULL;
}

/* Remember an answer, replacing the least recently used one when full. */
static void store(const route_t *r)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    slot_t *s = find(r->callsign);
    for (int i = 0; s == NULL && i < CACHE_SIZE; i++) {
        if (cache[i].route.callsign[0] == '\0') s = &cache[i];
    }
    if (s == NULL) {
        s = &cache[0];
        for (int i = 1; i < CACHE_SIZE; i++) {
            if (cache[i].used < s->used) s = &cache[i];
        }
    }
    s->route = *r;
    s->used = ++use_clock;
    version++;
    xSemaphoreGive(lock);
}

static void routes_task(void *arg)
{
    reply_t reply = { .data = heap_caps_malloc(REPLY_MAX, MALLOC_CAP_SPIRAM) };
    esp_http_client_handle_t client = NULL;
    int64_t next_ok_us = 0;                   /* not before this time */
    if (reply.data == NULL) {
        ESP_LOGE(TAG, "No PSRAM for replies: no routes");
        vTaskDelete(NULL);
    }
    ESP_LOGI(TAG, "Task started");

    health_id_t hb = health_watch("routes", 120);         /* ticket 20: a slow lookup, or a 30 s pause */
    for (;;) {
        want_t w;
        health_idle(hb);                                    /* ticket 20: waiting for work is fine */
        xQueueReceive(wants, &w, portMAX_DELAY);
        health_beat(hb);
        xSemaphoreTake(lock, portMAX_DELAY);
        bool known = find(w.callsign) != NULL;
        xSemaphoreGive(lock);
        if (known) continue;                  /* asked before: never twice */

        health_idle(hb);                                    /* ... and for Wi-Fi */
        xEventGroupWaitBits(net_events, online, pdFALSE, pdTRUE, portMAX_DELAY);
        health_beat(hb);
        int64_t wait_us = next_ok_us - esp_timer_get_time();
        if (wait_us > 0) vTaskDelay(pdMS_TO_TICKS(wait_us / 1000 + 1));   /* be polite */

        char url[64];
        snprintf(url, sizeof(url), HEXDB_API "%s", w.callsign);
        if (client == NULL) {
            esp_http_client_config_t cfg = {
                .url = url,
                .event_handler = on_http_event,
                .user_data = &reply,
                .crt_bundle_attach = esp_crt_bundle_attach,   /* check hexdb.io's certificate */
                .timeout_ms = 10000,
                .user_agent = USER_AGENT,
                .keep_alive_enable = true,
            };
            client = esp_http_client_init(&cfg);
        } else {
            esp_http_client_set_url(client, url);
        }
        reply.len = 0;
        reply.too_big = false;
        int64_t t0 = esp_timer_get_time();
        esp_err_t err = client ? esp_http_client_perform(client) : ESP_ERR_NO_MEM;
        int status = client ? esp_http_client_get_status_code(client) : 0;
        uint32_t ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
        next_ok_us = esp_timer_get_time() + GAP_MS * 1000LL;

        route_t r = { 0 };
        strlcpy(r.callsign, w.callsign, sizeof(r.callsign));
        if (err == ESP_OK && status == 200 && !reply.too_big && route_parse(reply.data, reply.len, &r)) {
            strlcpy(r.callsign, w.callsign, sizeof(r.callsign));   /* as we asked for it */
            store(&r);
            ESP_LOGI(TAG, "%s: %s (%s) to %s (%s)%s, %" PRIu32 " ms", w.callsign, r.from.icao, r.from.name,
                     r.to.icao, r.to.name, w.urgent ? ", tapped" : "", ms);
        } else if (err == ESP_OK && status == 404) {
            r.found = false;                  /* a real answer: remember it too */
            store(&r);
            ESP_LOGI(TAG, "%s: no route known, %" PRIu32 " ms", w.callsign, ms);
        } else {                              /* network trouble, 429, 5xx, odd reply */
            ESP_LOGW(TAG, "%s: lookup failed (%s, HTTP %d%s), pausing %d s", w.callsign,
                     esp_err_to_name(err), status, reply.too_big ? ", reply too big" : "", PAUSE_MS / 1000);
            next_ok_us = esp_timer_get_time() + PAUSE_MS * 1000LL;
            if (err != ESP_OK && client) {
                esp_http_client_cleanup(client);   /* start afresh next time */
                client = NULL;
            }
            /* Not stored: it will be asked for again with the next batch. */
        }
    }
}

void routes_start(EventGroupHandle_t net, EventBits_t online_bit)
{
    net_events = net;
    online = online_bit;
    wants = xQueueCreate(64, sizeof(want_t));
    lock = xSemaphoreCreateMutex();
    cache = heap_caps_calloc(CACHE_SIZE, sizeof(slot_t), MALLOC_CAP_SPIRAM);
    if (wants == NULL || lock == NULL || cache == NULL) {
        ESP_LOGE(TAG, "Not enough memory: no routes");
        return;
    }
    /* The task's stack lives in PSRAM (8 MB), not scarce internal RAM: fine
     * for a task that only does network work, like the LVGL task's stack.  */
    if (xTaskCreatePinnedToCoreWithCaps(routes_task, "routes", 8 * 1024, NULL, 3, NULL,
                                        tskNO_AFFINITY, MALLOC_CAP_SPIRAM) != pdPASS) {
        ESP_LOGE(TAG, "Could not start the routes task");
    }
}

void routes_want(const char *callsign, bool urgent)
{
    if (wants == NULL || !route_callsign_ok(callsign)) return;
    want_t w = { .urgent = urgent };
    strlcpy(w.callsign, callsign, sizeof(w.callsign));
    if (urgent) xQueueSendToFront(wants, &w, 0);   /* tapped: next in line */
    else        xQueueSendToBack(wants, &w, 0);    /* full? skip: asked again in 5 s */
}

bool routes_get(const char *callsign, route_t *out)
{
    if (cache == NULL) return false;
    xSemaphoreTake(lock, portMAX_DELAY);
    slot_t *s = find(callsign);
    if (s) {
        *out = s->route;
        s->used = ++use_clock;
    }
    xSemaphoreGive(lock);
    return s != NULL;
}

uint32_t routes_version(void)
{
    return version;
}
