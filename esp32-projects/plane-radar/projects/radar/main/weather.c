/*
 * ESP32 Plane Radar · weather.c. Ticket 23 (weather); ticket 25 (an AWOS).
 */
#include "weather.h"
#include "awos.h"                       /* ticket 25: the airport's own weather station */
#include "health.h"                     /* ticket 20: the watchdog for network tasks */

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "weather";

#define API          "https://aviationweather.gov/api/data/metar?format=json"
#define USER_AGENT   "esp32-plane-radar/1.0"
#define EVERY_S      600                     /* a new METAR comes every 30-60 min */
#define RETRY_S      60                      /* after a failure: 1, 2, 4, 8, 10 min */
#define REPLY_MAX    (32 * 1024)             /* ids=: under 2 KB; a 100 nm box: under 20 KB */

typedef struct {
    char   *data;
    size_t  len;
    bool    too_big;
} reply_t;

static SemaphoreHandle_t lock;               /* 'latest' and 'want' are shared by two tasks */
static weather_t *latest;                    /* in PSRAM: what the screen shows */
static uint32_t version;
static weather_stats_t stats;
static TaskHandle_t task;
static EventGroupHandle_t net_events;
static EventBits_t online;

/* The airport asked for: a copy, as HOME can move while we fetch. */
typedef struct { char code[8], icao[5]; double lat, lon; uint32_t gen; } want_t;
static want_t want;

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

/* One request, kept-alive client, at least a second after the last one.
 * Returns the HTTP status: 200 a report, 204 none, 0 the network failed. */
static esp_http_client_handle_t client;
static int64_t next_ok_us;

static int fetch(const char *url, reply_t *reply)
{
    int64_t wait_us = next_ok_us - esp_timer_get_time();
    if (wait_us > 0) vTaskDelay(pdMS_TO_TICKS(wait_us / 1000 + 1));   /* be polite */
    if (client == NULL) {
        esp_http_client_config_t cfg = {
            .url = url,
            .event_handler = on_http_event,
            .user_data = reply,
            .crt_bundle_attach = esp_crt_bundle_attach,   /* check the server's certificate */
            .timeout_ms = 10000,
            .user_agent = USER_AGENT,                     /* the site asks for our own */
            .keep_alive_enable = true,
        };
        client = esp_http_client_init(&cfg);
    } else {
        esp_http_client_set_url(client, url);
    }
    reply->len = 0;
    reply->too_big = false;
    reply->data[0] = '\0';
    esp_err_t err = client ? esp_http_client_perform(client) : ESP_ERR_NO_MEM;
    int status = (err == ESP_OK && client) ? esp_http_client_get_status_code(client) : 0;
    next_ok_us = esp_timer_get_time() + 1000000LL;
    stats.asked++;
    if (err != ESP_OK && client) {
        esp_http_client_cleanup(client);           /* start afresh next time */
        client = NULL;
    }
    if (reply->too_big) status = -1;
    if (status != 200 && status != 204) {
        stats.failed++;
        stats.last_status = status;
        bool ours = strncmp(url, API, strlen(API)) == 0;          /* ticket 25: not every address is the API's */
        ESP_LOGW(TAG, "%s: HTTP %d", ours ? url + strlen(API) : url, status);   /* 502/504: "try again soon" */
    }
    return status;
}

/* Has the radar moved on since we started? Then this answer is for nobody. */
static bool still_wanted(uint32_t gen)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    bool same = want.gen == gen;
    xSemaphoreGive(lock);
    return same;
}

static void publish(const weather_t *w, uint32_t gen)
{
    if (!still_wanted(gen)) return;
    xSemaphoreTake(lock, portMAX_DELAY);
    *latest = *w;
    version++;
    xSemaphoreGive(lock);
}

/* Ticket 25: what to show. The AWOS while it's fresh, with the TAF from
 * aviationweather.gov's answer (its own airport's, or the stand-in's). */
static void with_awos(weather_t *out, const weather_t *metar, const wx_report_t *awos, const char *code, int64_t got_us)
{
    memset(out, 0, sizeof(*out));
    strlcpy(out->code, code, sizeof(out->code));
    out->have = true;
    out->awos = true;
    out->fetched_us = got_us;
    out->r = *awos;
    if (metar->have && strcmp(metar->code, code) == 0 && metar->r.taf[0]) {
        strlcpy(out->r.taf, metar->r.taf, sizeof(out->r.taf));
        strlcpy(out->taf_from, metar->r.station, sizeof(out->taf_from));
        out->taf_nm = metar->dist_nm;
    }
}

static void weather_task(void *arg)
{
    reply_t reply = { .data = heap_caps_malloc(REPLY_MAX, MALLOC_CAP_SPIRAM) };
    weather_t *w = heap_caps_calloc(1, sizeof(weather_t), MALLOC_CAP_SPIRAM);       /* the one being made */
    weather_t *metar = heap_caps_calloc(1, sizeof(weather_t), MALLOC_CAP_SPIRAM);   /* ticket 25: aviationweather.gov's last */
    wx_report_t *awos = heap_caps_calloc(1, sizeof(wx_report_t), MALLOC_CAP_SPIRAM); /* ticket 25: the AWOS's last good one */
    if (reply.data == NULL || w == NULL || metar == NULL || awos == NULL) {
        ESP_LOGE(TAG, "No PSRAM: no weather");
        vTaskDelete(NULL);
    }
    char station[5] = "";                    /* where the last report came from ... */
    uint32_t station_gen = 0;                /* ... for this 'want' (gen 0 = none)  */
    uint32_t failures = 0, awos_failures = 0, gen = 0;
    int64_t metar_due_us = 0, awos_due_us = 0, awos_got_us = 0;
    bool shown_awos = false;
    uint32_t wait_s = 0;
    char url[160];

    health_id_t hb = health_watch("weather", 120);
    for (;;) {
        health_idle(hb);                                   /* sleeping is fine ... */
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_s * 1000));   /* ... until it's time, or the radar moves */
        xEventGroupWaitBits(net_events, online, pdFALSE, pdTRUE, portMAX_DELAY);
        health_beat(hb);

        want_t a;
        xSemaphoreTake(lock, portMAX_DELAY);
        a = want;
        xSemaphoreGive(lock);
        if (a.code[0] == '\0') { wait_s = EVERY_S; continue; }
        if (station_gen != a.gen) station[0] = '\0';     /* a new airport (or HOME moved): find its station */
        if (gen != a.gen) {                                /* ticket 25: and ask both now */
            gen = a.gen;
            metar_due_us = awos_due_us = 0;
            memset(metar, 0, sizeof(*metar));
            awos_got_us = 0;
            failures = awos_failures = 0;
            shown_awos = false;
        }
        const char *feed = awos_url(a.code);               /* ticket 25: NULL for most airports */
        bool changed = false;

        /* 1. aviationweather.gov, every 10 minutes: the METAR and TAF. */
        if (esp_timer_get_time() >= metar_due_us) {
            memset(w, 0, sizeof(*w));
            strlcpy(w->code, a.code, sizeof(w->code));
            int status = 0;
            bool got = false;
            /* 1a. Its own station (or the stand-in we found last time). */
            const char *ask = station[0] ? station : a.icao;
            if (ask[0]) {
                snprintf(url, sizeof(url), API "&taf=true&ids=%s", ask);
                status = fetch(url, &reply);
                health_beat(hb);
                got = status == 200 && wx_parse_nearest(reply.data, reply.len, a.lat, a.lon, WEATHER_NEAR_NM, &w->r, &w->dist_nm);
                if (status == 204 || (status == 200 && !got)) station[0] = '\0';   /* it has nothing: look around */
            }
            /* 1b. No report there: the nearest with one, in a box about 100 nm across. */
            if (!got && (status == 204 || status == 200 || !ask[0])) {
                double dlat = WEATHER_NEAR_NM / 60.0, dlon = dlat / fmax(cos(a.lat * M_PI / 180), 0.1);
                snprintf(url, sizeof(url), API "&bbox=%.3f,%.3f,%.3f,%.3f",
                         fmax(a.lat - dlat, -90), fmax(a.lon - dlon, -180), fmin(a.lat + dlat, 90), fmin(a.lon + dlon, 180));
                status = fetch(url, &reply);
                health_beat(hb);
                if (status == 200 && wx_parse_nearest(reply.data, reply.len, a.lat, a.lon, WEATHER_NEAR_NM, &w->r, &w->dist_nm)) {
                    char near[5];
                    strlcpy(near, w->r.station, sizeof(near));
                    snprintf(url, sizeof(url), API "&taf=true&ids=%s", near);   /* again, with its TAF */
                    status = fetch(url, &reply);
                    health_beat(hb);
                    if (status == 200) wx_parse_nearest(reply.data, reply.len, a.lat, a.lon, WEATHER_NEAR_NM, &w->r, &w->dist_nm);
                    got = true;                            /* the box's report stands, TAF or not */
                    status = 200;
                } else if (status == 204 || status == 200) {
                    w->none_near = true;                   /* a real answer: nothing near */
                    got = true;
                    status = 200;
                }
            }
            if (got && status == 200) {
                w->have = !w->none_near;
                if (w->have) {
                    strlcpy(station, w->r.station, sizeof(station));   /* ask it directly next time */
                    station_gen = a.gen;
                    if (strcmp(w->r.station, a.icao) == 0) w->dist_nm = 0;   /* its own */
                }
                w->fetched_us = esp_timer_get_time();
                *metar = *w;                               /* kept: the AWOS may want its TAF */
                changed = true;
                failures = 0;
                metar_due_us = esp_timer_get_time() + EVERY_S * 1000000LL;
                if (w->have) ESP_LOGI(TAG, "%s: %s%s", a.code, w->r.raw, w->r.taf[0] ? " (and a TAF)" : "");
                else ESP_LOGI(TAG, "%s: no METAR within %d nm", a.code, WEATHER_NEAR_NM);
            } else {
                failures++;                                /* keep the last report; try again soon */
                uint32_t s = RETRY_S << (failures < 4 ? failures - 1 : 3);
                metar_due_us = esp_timer_get_time() + (int64_t)(s > EVERY_S ? EVERY_S : s) * 1000000LL;
            }
        }

        /* 2. Ticket 25: the airport's own AWOS, every minute. */
        if (feed && esp_timer_get_time() >= awos_due_us) {
            int status = fetch(feed, &reply);
            health_beat(hb);
            if (status == 200 && awos_parse(reply.data, reply.len, time(NULL), awos)) {
                awos->lat = (float)a.lat;                  /* it doesn't say where it is: we know */
                awos->lon = (float)a.lon;
                awos_got_us = esp_timer_get_time();
                awos_failures = 0;
                changed = true;
                awos_due_us = awos_got_us + AWOS_EVERY_S * 1000000LL;
                ESP_LOGI(TAG, "%s AWOS: %s", a.code, awos->raw);
            } else {                                       /* trouble, or an "M" minute: keep the last */
                awos_failures++;
                uint32_t s = AWOS_EVERY_S << (awos_failures < 3 ? awos_failures - 1 : 2);   /* 1, 2, 4 min */
                awos_due_us = esp_timer_get_time() + (int64_t)s * 1000000LL;
                if (status == 200) ESP_LOGW(TAG, "%s AWOS: no wind in it, keeping the last", a.code);
            }
        }

        /* 3. What to show: the AWOS while its latest is under 20 minutes old. */
        time_t now = time(NULL);
        bool fresh = feed && awos_got_us && awos->obs && now >= awos->obs && now - awos->obs <= AWOS_FRESH_S;
        if (changed || fresh != shown_awos) {
            if (fresh) with_awos(w, metar, awos, a.code, awos_got_us);
            else *w = *metar;
            if (fresh || metar->code[0]) publish(w, a.gen);   /* nothing at all yet: wait */
            shown_awos = fresh;
        }

        int64_t due = metar_due_us;
        if (feed && awos_due_us < due) due = awos_due_us;
        int64_t ms = (due - esp_timer_get_time()) / 1000;
        wait_s = ms <= 0 ? 0 : (uint32_t)((ms + 999) / 1000);
        if (!still_wanted(a.gen)) wait_s = 0;              /* moved meanwhile: go again now */
    }
}

void weather_start(EventGroupHandle_t net, EventBits_t online_bit)
{
    net_events = net;
    online = online_bit;
    lock = xSemaphoreCreateMutex();
    latest = heap_caps_calloc(1, sizeof(weather_t), MALLOC_CAP_SPIRAM);
    if (lock == NULL || latest == NULL) {
        ESP_LOGE(TAG, "Not enough memory: no weather");
        return;
    }
    /* Stack in PSRAM, like the routes task: it only does network work. */
    if (xTaskCreatePinnedToCoreWithCaps(weather_task, "weather", 6 * 1024, NULL, 3, &task,
                                        tskNO_AFFINITY, MALLOC_CAP_SPIRAM) != pdPASS) {
        ESP_LOGE(TAG, "Could not start the weather task");
        task = NULL;
    }
}

void weather_watch(const airport_t *a)
{
    if (lock == NULL || a == NULL) return;
    xSemaphoreTake(lock, portMAX_DELAY);
    bool moved = strcmp(want.code, a->code) != 0 || want.lat != a->lat || want.lon != a->lon;
    strlcpy(want.code, a->code, sizeof(want.code));
    strlcpy(want.icao, a->icao, sizeof(want.icao));
    want.lat = a->lat;
    want.lon = a->lon;
    if (moved) want.gen++;
    if (moved && strcmp(latest->code, a->code) != 0) {     /* the old airport's weather is no use */
        memset(latest, 0, sizeof(*latest));
        version++;
    }
    xSemaphoreGive(lock);
    if (moved && task) xTaskNotifyGive(task);
}

void weather_get(weather_t *out)
{
    if (lock == NULL) { memset(out, 0, sizeof(*out)); return; }
    xSemaphoreTake(lock, portMAX_DELAY);
    *out = *latest;
    xSemaphoreGive(lock);
}

uint32_t weather_version(void)
{
    return version;
}

void weather_stats(weather_stats_t *out)
{
    *out = stats;                              /* a few numbers: a torn read only shows one off */
}
