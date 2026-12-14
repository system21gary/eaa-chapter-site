/*
 * ESP32 Plane Radar · mirror.c. Ticket 21 (GJA-1028); /health: version 1.0.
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

#define MIRROR_MAX (24 * 1024)        /* stage 3: 30 aircraft with routes and airlines: up to ~18 KB */
static char *latest;                   /* in PSRAM */
static size_t latest_len;
static SemaphoreHandle_t lock;         /* the screen task writes, the web server reads */

#define HEALTH_MAX (6 * 1024)          /* 1.0: /health.json, 48 hourly samples: about 4 KB */
static char *health;                   /* in PSRAM, under the same lock */
static size_t health_len;

void mirror_init(void)
{
    lock = xSemaphoreCreateMutex();
    latest = heap_caps_malloc(MIRROR_MAX, MALLOC_CAP_SPIRAM);
    if (latest) { strcpy(latest, "{}"); latest_len = 2; }
    health = heap_caps_malloc(HEALTH_MAX, MALLOC_CAP_SPIRAM);
    if (health) { strcpy(health, "{}"); health_len = 2; }
}

static void keep(char *dst, size_t *dst_len, size_t max, const char *json, size_t len)
{
    if (!lock || !dst || len == 0 || len >= max) return;
    xSemaphoreTake(lock, portMAX_DELAY);
    memcpy(dst, json, len + 1);
    *dst_len = len;
    xSemaphoreGive(lock);
}

void mirror_publish(const char *json, size_t len)        { keep(latest, &latest_len, MIRROR_MAX, json, len); }
void mirror_publish_health(const char *json, size_t len) { keep(health, &health_len, HEALTH_MAX, json, len); }

/* GET /data.json: a copy of the latest, taken quickly so the screen task
 * never waits for a slow browser; then sent at the browser's pace.      */
static esp_err_t send_copy(httpd_req_t *req, const char *src, const size_t *src_len, size_t max)
{
    if (!webconfig_allow(req)) return ESP_OK;                   /* home network only (403 sent) */
    char *copy = heap_caps_malloc(max, MALLOC_CAP_SPIRAM);
    if (!copy || !lock || !src) { free(copy); return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory"); }
    xSemaphoreTake(lock, portMAX_DELAY);
    size_t len = *src_len;
    memcpy(copy, src, len);
    xSemaphoreGive(lock);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");      /* always the newest */
    esp_err_t err = httpd_resp_send(req, copy, len);
    free(copy);
    return err;
}

static esp_err_t data_get(httpd_req_t *req)   { return send_copy(req, latest, &latest_len, MIRROR_MAX); }
static esp_err_t health_get(httpd_req_t *req) { return send_copy(req, health, &health_len, HEALTH_MAX); }

/* Stage 2: GET /mirror, the page that draws it. mirror.html is a plain file
 * in main/, built into the firmware by CMakeLists (EMBED_TXTFILES): the
 * linker gives us where it starts and ends in flash. TXTFILES adds a '\0'
 * at the end, which we don't send.                                       */
extern const char mirror_html_start[] asm("_binary_mirror_html_start");
extern const char mirror_html_end[] asm("_binary_mirror_html_end");

extern const char health_html_start[] asm("_binary_health_html_start");   /* 1.0 */
extern const char health_html_end[] asm("_binary_health_html_end");

static esp_err_t send_page(httpd_req_t *req, const char *start, const char *end)
{
    if (!webconfig_allow(req)) return ESP_OK;
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, start, end - start - 1);
}

static esp_err_t page_get(httpd_req_t *req)        { return send_page(req, mirror_html_start, mirror_html_end); }
static esp_err_t health_page_get(httpd_req_t *req) { return send_page(req, health_html_start, health_html_end); }

void mirror_start(void)
{
    static bool started;
    httpd_handle_t server = webconfig_server();
    if (started || !server) return;
    const httpd_uri_t u = { .uri = "/data.json", .method = HTTP_GET, .handler = data_get };
    const httpd_uri_t p = { .uri = "/mirror", .method = HTTP_GET, .handler = page_get };   /* stage 2 */
    const httpd_uri_t hj = { .uri = "/health.json", .method = HTTP_GET, .handler = health_get };   /* 1.0 */
    const httpd_uri_t hp = { .uri = "/health", .method = HTTP_GET, .handler = health_page_get };
    if (httpd_register_uri_handler(server, &u) == ESP_OK && httpd_register_uri_handler(server, &p) == ESP_OK) {
        started = true;
        ESP_LOGI(TAG, "Radar mirror at /mirror (data at /data.json)");
    }
    if (httpd_register_uri_handler(server, &hj) == ESP_OK && httpd_register_uri_handler(server, &hp) == ESP_OK)
        ESP_LOGI(TAG, "The board's health at /health");
}
