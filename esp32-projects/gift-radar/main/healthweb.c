/*
 * Mom's Radar · healthweb.c: see healthweb.h.
 */
#include "healthweb.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "webconfig.h"

static const char *TAG = "health";

#define HEALTH_MAX (6 * 1024)          /* 48 hourly samples: about 4 KB */
static char *health;                   /* in PSRAM */
static size_t health_len;
static SemaphoreHandle_t lock;         /* the screen task writes, the web server reads */

void healthweb_init(void)
{
    lock = xSemaphoreCreateMutex();
    health = heap_caps_malloc(HEALTH_MAX, MALLOC_CAP_SPIRAM);
    if (health) { strcpy(health, "{}"); health_len = 2; }
}

void healthweb_publish(const char *json, size_t len)
{
    if (!lock || !health || len == 0 || len >= HEALTH_MAX) return;
    xSemaphoreTake(lock, portMAX_DELAY);
    memcpy(health, json, len + 1);
    health_len = len;
    xSemaphoreGive(lock);
}

/* A copy, taken quickly so the screen task never waits for a slow browser. */
static esp_err_t json_get(httpd_req_t *req)
{
    if (!webconfig_allow(req)) return ESP_OK;                   /* home network only (403 sent) */
    char *copy = heap_caps_malloc(HEALTH_MAX, MALLOC_CAP_SPIRAM);
    if (!copy || !lock || !health) { free(copy); return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory"); }
    xSemaphoreTake(lock, portMAX_DELAY);
    size_t len = health_len;
    memcpy(copy, health, len);
    xSemaphoreGive(lock);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, copy, len);
    free(copy);
    return err;
}

/* health.html is built into the firmware (CMakeLists: EMBED_TXTFILES). */
extern const char health_html_start[] asm("_binary_health_html_start");
extern const char health_html_end[] asm("_binary_health_html_end");

static esp_err_t page_get(httpd_req_t *req)
{
    if (!webconfig_allow(req)) return ESP_OK;
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, health_html_start, health_html_end - health_html_start - 1);
}

void healthweb_start(void)
{
    static bool started;
    httpd_handle_t server = webconfig_server();
    if (started || !server) return;
    const httpd_uri_t hj = { .uri = "/health.json", .method = HTTP_GET, .handler = json_get };
    const httpd_uri_t hp = { .uri = "/health", .method = HTTP_GET, .handler = page_get };
    if (httpd_register_uri_handler(server, &hj) == ESP_OK && httpd_register_uri_handler(server, &hp) == ESP_OK) {
        started = true;
        ESP_LOGI(TAG, "The board's health at /health");
    }
}
