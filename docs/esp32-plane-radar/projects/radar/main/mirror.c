/*
 * ESP32 Plane Radar · mirror.c. Ticket 21 (GJA-1028).
 */
#include "mirror.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "webconfig.h"

static const char *TAG = "mirror";

#define MIRROR_MAX (16 * 1024)        /* 30 aircraft and the Movements board: under 10 KB */
static char *latest;                   /* in PSRAM */
static size_t latest_len;
static SemaphoreHandle_t lock;         /* the screen task writes, the web server reads */

void mirror_init(void)
{
    lock = xSemaphoreCreateMutex();
    latest = heap_caps_malloc(MIRROR_MAX, MALLOC_CAP_SPIRAM);
    if (latest) { strcpy(latest, "{}"); latest_len = 2; }
}

void mirror_publish(const char *json, size_t len)
{
    if (!lock || !latest || len == 0 || len >= MIRROR_MAX) return;
    xSemaphoreTake(lock, portMAX_DELAY);
    memcpy(latest, json, len + 1);
    latest_len = len;
    xSemaphoreGive(lock);
}

/* GET /data.json: a copy of the latest, taken quickly so the screen task
 * never waits for a slow browser; then sent at the browser's pace.      */
static esp_err_t data_get(httpd_req_t *req)
{
    if (!webconfig_allow(req)) return ESP_OK;                   /* home network only (403 sent) */
    char *copy = heap_caps_malloc(MIRROR_MAX, MALLOC_CAP_SPIRAM);
    if (!copy || !lock) { free(copy); return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory"); }
    xSemaphoreTake(lock, portMAX_DELAY);
    size_t len = latest_len;
    memcpy(copy, latest, len);
    xSemaphoreGive(lock);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");      /* always the newest */
    esp_err_t err = httpd_resp_send(req, copy, len);
    free(copy);
    return err;
}

void mirror_start(void)
{
    static bool started;
    httpd_handle_t server = webconfig_server();
    if (started || !server) return;
    const httpd_uri_t u = { .uri = "/data.json", .method = HTTP_GET, .handler = data_get };
    if (httpd_register_uri_handler(server, &u) == ESP_OK) {
        started = true;
        ESP_LOGI(TAG, "Radar data at /data.json");
    }
}
