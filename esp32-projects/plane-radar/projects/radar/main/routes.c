/*
 * ESP32 Plane Radar · routes.c. Tickets 14, 20 and 21 (GJA-1021, GJA-1027, GJA-1028).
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
#define ADSBDB_ROUTE  "https://api.adsbdb.com/v0/callsign/"     /* ticket 21: the second opinion */
#define ADSBDB_LINE   "https://api.adsbdb.com/v0/airline/"      /* ticket 21: the airline        */
#define AIRLINE_MAX   48                     /* airlines remembered (3-letter codes) */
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
static airline_t *airlines;                  /* ticket 21: AIRLINE_MAX, in PSRAM; icao "" = empty */
static int airline_next;                     /* the oldest, replaced next when full */
static routes_stats_t stats;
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

/* Ticket 21: one polite request. Waits its turn (1 s apart), and returns
 * the HTTP status (0 = the network failed). A client per host, kept open. */
typedef struct { esp_http_client_handle_t client; } host_t;
static int64_t next_ok_us;                   /* not before this time */

static int fetch(host_t *h, const char *url, reply_t *reply)
{
    int64_t wait_us = next_ok_us - esp_timer_get_time();
    if (wait_us > 0) vTaskDelay(pdMS_TO_TICKS(wait_us / 1000 + 1));   /* be polite */
    if (h->client == NULL) {
        esp_http_client_config_t cfg = {
            .url = url,
            .event_handler = on_http_event,
            .user_data = reply,
            .crt_bundle_attach = esp_crt_bundle_attach,   /* check the server's certificate */
            .timeout_ms = 10000,
            .user_agent = USER_AGENT,
            .keep_alive_enable = true,
        };
        h->client = esp_http_client_init(&cfg);
    } else {
        esp_http_client_set_url(h->client, url);
    }
    reply->len = 0;
    reply->too_big = false;
    esp_err_t err = h->client ? esp_http_client_perform(h->client) : ESP_ERR_NO_MEM;
    int status = (err == ESP_OK && h->client) ? esp_http_client_get_status_code(h->client) : 0;
    next_ok_us = esp_timer_get_time() + GAP_MS * 1000LL;
    stats.asked++;
    if (err != ESP_OK && h->client) {
        esp_http_client_cleanup(h->client);        /* start afresh next time */
        h->client = NULL;
    }
    if (reply->too_big) status = -1;
    return status;
}

/* Something went wrong: count it, say so, and pause before asking again. */
static void failed(const char *host, const char *what, int status)
{
    stats.failed++;
    stats.last_status = status;
    strlcpy(stats.last_host, host, sizeof(stats.last_host));
    ESP_LOGW(TAG, "%s: %s failed (HTTP %d), pausing %d s", what, host, status, PAUSE_MS / 1000);
    next_ok_us = esp_timer_get_time() + PAUSE_MS * 1000LL;
}

static airline_t *airline_find(const char *icao3)       /* call with the lock held */
{
    for (int i = 0; i < AIRLINE_MAX; i++) if (airlines[i].icao[0] && strcmp(airlines[i].icao, icao3) == 0) return &airlines[i];
    return NULL;
}

static void airline_store(const airline_t *a)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    airline_t *s = airline_find(a->icao);
    if (!s) { s = &airlines[airline_next]; airline_next = (airline_next + 1) % AIRLINE_MAX; }
    *s = *a;
    version++;
    xSemaphoreGive(lock);
}

static void routes_task(void *arg)
{
    reply_t reply = { .data = heap_caps_malloc(REPLY_MAX, MALLOC_CAP_SPIRAM) };
    host_t hexdb = { 0 }, adsbdb = { 0 };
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
        char code[4] = { w.callsign[0], w.callsign[1], w.callsign[2], 0 };   /* "EZY" */
        xSemaphoreTake(lock, portMAX_DELAY);
        bool route_known = find(w.callsign) != NULL;
        bool airline_known = airline_find(code) != NULL;
        xSemaphoreGive(lock);
        if (route_known && airline_known) continue;          /* asked before: never twice */

        health_idle(hb);                                    /* ... and for Wi-Fi */
        xEventGroupWaitBits(net_events, online, pdFALSE, pdTRUE, portMAX_DELAY);
        health_beat(hb);

        char url[80];
        if (!route_known) {
            route_t r = { 0 };
            snprintf(url, sizeof(url), HEXDB_API "%s", w.callsign);
            int status = fetch(&hexdb, url, &reply);
            health_beat(hb);
            if (status == 200 && route_parse(reply.data, reply.len, &r)) {
                strlcpy(r.callsign, w.callsign, sizeof(r.callsign));   /* as we asked for it */
                store(&r);
                stats.found++;
                ESP_LOGI(TAG, "%s: %s (%s) to %s (%s)%s", w.callsign, r.from.icao, r.from.name,
                         r.to.icao, r.to.name, w.urgent ? ", tapped" : "");
            } else if (status == 404) {
                /* Ticket 21: hexdb.io doesn't know it: ask adsbdb.com, which also names the airline. */
                airline_t al;
                snprintf(url, sizeof(url), ADSBDB_ROUTE "%s", w.callsign);
                int s2 = fetch(&adsbdb, url, &reply);
                health_beat(hb);
                if (s2 == 200 && route_parse_adsbdb(reply.data, reply.len, &r, &al)) {
                    strlcpy(r.callsign, w.callsign, sizeof(r.callsign));
                    store(&r);
                    stats.found++;
                    stats.found_adsbdb++;
                    if (al.found) { strlcpy(al.icao, code, sizeof(al.icao)); airline_store(&al); airline_known = true; }
                    ESP_LOGI(TAG, "%s: %s to %s (from adsbdb.com)", w.callsign, r.from.icao, r.to.icao);
                } else if (s2 == 404) {
                    memset(&r, 0, sizeof(r));
                    strlcpy(r.callsign, w.callsign, sizeof(r.callsign));
                    r.found = false;                  /* a real answer from both: remember it */
                    store(&r);
                    stats.unknown++;
                    ESP_LOGI(TAG, "%s: no route known", w.callsign);
                } else {
                    failed("adsbdb.com", w.callsign, s2);   /* not stored: asked again next batch */
                    continue;
                }
            } else {
                failed("hexdb.io", w.callsign, status);   /* network trouble, 429, 5xx, odd reply */
                continue;
            }
        }
        if (!airline_known) {                     /* ticket 21: once per airline */
            airline_t al = { 0 };
            snprintf(url, sizeof(url), ADSBDB_LINE "%s", code);
            int status = fetch(&adsbdb, url, &reply);
            health_beat(hb);
            if (status == 200 || status == 404) {
                if (status != 200 || !airline_parse_adsbdb(reply.data, reply.len, &al)) memset(&al, 0, sizeof(al));
                strlcpy(al.icao, code, sizeof(al.icao));   /* not found is remembered too */
                airline_store(&al);
                ESP_LOGI(TAG, "%s: %s", code, al.found ? al.name : "airline unknown");
            } else {
                failed("adsbdb.com", code, status);
            }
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
    airlines = heap_caps_calloc(AIRLINE_MAX, sizeof(airline_t), MALLOC_CAP_SPIRAM);   /* ticket 21 */
    if (wants == NULL || lock == NULL || cache == NULL || airlines == NULL) {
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

/* Ticket 21 */
bool routes_airline(const char *callsign, airline_t *out)
{
    if (airlines == NULL || strlen(callsign) < 3) return false;
    char code[4] = { callsign[0], callsign[1], callsign[2], 0 };
    xSemaphoreTake(lock, portMAX_DELAY);
    airline_t *a = airline_find(code);
    if (a) *out = *a;
    xSemaphoreGive(lock);
    return a != NULL && a->found;
}

void routes_stats(routes_stats_t *out)
{
    *out = stats;                              /* a few numbers: a torn read only shows one off */
}
