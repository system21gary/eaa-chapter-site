/*
 * Mom's Radar · forecast.c: the task that asks Open-Meteo (see forecast.h).
 */
#include "forecast.h"
#include "health.h"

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

static const char *TAG = "forecast";

/* Solihull town centre (not anyone's street), the Met Office's UK model,
 * Celsius, mph, and days by the UK clock.                                 */
#define URL "https://api.open-meteo.com/v1/forecast?latitude=52.41&longitude=-1.78" \
            "&current=temperature_2m,apparent_temperature,weather_code,wind_speed_10m,wind_gusts_10m,is_day" \
            "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max,wind_speed_10m_max" \
            "&timezone=Europe%2FLondon&forecast_days=4&wind_speed_unit=mph&models=ukmo_seamless"
#define USER_AGENT  "esp32-moms-radar/1.0"
#define EVERY_S     1800                 /* every 30 minutes: about 50 calls a day */
#define RETRY_S     60                   /* after a failure: 1, 2, 4, 8, 15 min    */
#define RETRY_MAX_S 900
#define REPLY_MAX   (8 * 1024)           /* the answer is about 1.3 KB */

typedef struct { char *data; size_t len; bool too_big; } reply_t;

static SemaphoreHandle_t lock;
static forecast_t *latest;               /* in PSRAM */
static uint32_t version;
static forecast_stats_t stats;
static EventGroupHandle_t net_events;
static EventBits_t online;

static esp_err_t on_http_event(esp_http_client_event_t *e)
{
    if (e->event_id != HTTP_EVENT_ON_DATA) return ESP_OK;
    reply_t *r = e->user_data;
    if (r->len + e->data_len + 1 > REPLY_MAX) { r->too_big = true; return ESP_OK; }
    memcpy(r->data + r->len, e->data, e->data_len);
    r->len += e->data_len;
    r->data[r->len] = '\0';
    return ESP_OK;
}

/* One request. Returns the HTTP status (0: the network failed). */
static int fetch(reply_t *reply)
{
    esp_http_client_config_t cfg = {
        .url = URL,
        .event_handler = on_http_event,
        .user_data = reply,
        .crt_bundle_attach = esp_crt_bundle_attach,      /* check open-meteo.com's certificate */
        .timeout_ms = 15000,
        .user_agent = USER_AGENT,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);   /* every 30 min: no need to keep it open */
    reply->len = 0;
    reply->too_big = false;
    reply->data[0] = '\0';
    esp_err_t err = c ? esp_http_client_perform(c) : ESP_ERR_NO_MEM;
    int status = (err == ESP_OK && c) ? esp_http_client_get_status_code(c) : 0;
    if (c) esp_http_client_cleanup(c);
    if (reply->too_big) status = -1;
    stats.asked++;
    if (status != 200) {
        stats.failed++;
        stats.last_status = status;
        ESP_LOGW(TAG, "Open-Meteo: HTTP %d (%s)", status, esp_err_to_name(err));
    }
    return status;
}

static void forecast_task(void *arg)
{
    reply_t reply = { .data = heap_caps_malloc(REPLY_MAX, MALLOC_CAP_SPIRAM) };
    forecast_t *f = heap_caps_calloc(1, sizeof(forecast_t), MALLOC_CAP_SPIRAM);
    if (!reply.data || !f) { ESP_LOGE(TAG, "No PSRAM"); vTaskDelete(NULL); }
    health_id_t hb = health_watch("forecast", 120);
    uint32_t retry_s = RETRY_S;
    for (;;) {
        health_idle(hb);                                    /* waiting for Wi-Fi is fine */
        xEventGroupWaitBits(net_events, online, pdFALSE, pdTRUE, portMAX_DELAY);
        health_beat(hb);
        uint32_t wait_s;
        if (fetch(&reply) == 200 && forecast_parse(reply.data, reply.len, f)) {
            time_t now = time(NULL);
            f->fetched = now > 1700000000 ? now : 0;
            f->fetched_us = esp_timer_get_time();
            xSemaphoreTake(lock, portMAX_DELAY);
            *latest = *f;
            version++;
            xSemaphoreGive(lock);
            ESP_LOGI(TAG, "Solihull: %d C, %s, %d days", f->temp, fc_words(f->code, f->is_day), f->n_days);
            retry_s = RETRY_S;
            wait_s = EVERY_S;
        } else {
            wait_s = retry_s;
            retry_s = retry_s * 2 > RETRY_MAX_S ? RETRY_MAX_S : retry_s * 2;
            ESP_LOGW(TAG, "No forecast this time: next try in %u s", (unsigned)wait_s);
        }
        health_idle(hb);                                    /* sleeping on purpose */
        vTaskDelay(pdMS_TO_TICKS(wait_s * 1000));
    }
}

void forecast_start(EventGroupHandle_t net, EventBits_t online_bit)
{
    net_events = net;
    online = online_bit;
    lock = xSemaphoreCreateMutex();
    latest = heap_caps_calloc(1, sizeof(forecast_t), MALLOC_CAP_SPIRAM);
    if (!lock || !latest) { ESP_LOGE(TAG, "Not enough memory: no forecast"); return; }
    /* TLS needs a bigger stack; in PSRAM, like the weather task's. */
    if (xTaskCreatePinnedToCoreWithCaps(forecast_task, "forecast", 8 * 1024, NULL, 3, NULL, tskNO_AFFINITY, MALLOC_CAP_SPIRAM) != pdPASS)
        ESP_LOGE(TAG, "Could not start the forecast task");
}

void forecast_get(forecast_t *out)
{
    if (!lock) { memset(out, 0, sizeof(*out)); return; }
    xSemaphoreTake(lock, portMAX_DELAY);
    *out = *latest;
    xSemaphoreGive(lock);
}

uint32_t forecast_version(void) { return version; }

void forecast_stats(forecast_stats_t *out) { *out = stats; }
