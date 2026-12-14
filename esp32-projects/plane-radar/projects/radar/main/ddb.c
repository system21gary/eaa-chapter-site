/*
 * ESP32 Plane Radar · ddb.c. Tickets 17 and 20 (GJA-1024, GJA-1027).
 * The same pattern as routes.c (ticket 14): a queue of wanted ids, a cache,
 * and a task with its stack in PSRAM. One request asks for up to 10 ids:
 *   https://ddb.glidernet.org/download/?j=1&device_id=DD1234,7C3072,...
 */
#include "ddb.h"
#include "health.h"                     /* ticket 20: the watchdog for network tasks */

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "ddb";

#define DDB_URL     "https://ddb.glidernet.org/download/?j=1&device_id="
#define CACHE_SIZE  256                 /* addresses remembered            */
#define BATCH       10                  /* ids per request                 */
#define GAP_MS      2000                /* at most one request every 2 s   */
#define PAUSE_MS    30000               /* after an error                  */
#define REPLY_MAX   8192

typedef struct { char address[7]; ddb_entry_t e; uint32_t used; } slot_t;

static QueueHandle_t wants;
static SemaphoreHandle_t lock;
static slot_t *cache;
static uint32_t use_clock;
static EventGroupHandle_t net_events;
static EventBits_t online;

typedef struct { char *data; size_t len; bool too_big; } reply_t;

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

static slot_t *find(const char *address)       /* call with the lock held */
{
    for (int i = 0; i < CACHE_SIZE; i++) {
        if (cache[i].address[0] && strcmp(cache[i].address, address) == 0) return &cache[i];
    }
    return NULL;
}

static void store(const char *address, const ddb_entry_t *e)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    slot_t *s = find(address);
    for (int i = 0; !s && i < CACHE_SIZE; i++) if (!cache[i].address[0]) s = &cache[i];
    if (!s) {                                   /* full: forget the least recently used */
        s = &cache[0];
        for (int i = 1; i < CACHE_SIZE; i++) if (cache[i].used < s->used) s = &cache[i];
    }
    strlcpy(s->address, address, sizeof(s->address));
    s->e = *e;
    s->used = ++use_clock;
    xSemaphoreGive(lock);
}

static void copy_json(const cJSON *o, const char *key, char *out, size_t len)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    strlcpy(out, cJSON_IsString(v) && v->valuestring ? v->valuestring : "", len);
}

static void ddb_task(void *arg)
{
    reply_t reply = { .data = heap_caps_malloc(REPLY_MAX, MALLOC_CAP_SPIRAM) };
    esp_http_client_handle_t client = NULL;
    if (!reply.data) { ESP_LOGE(TAG, "No PSRAM"); vTaskDelete(NULL); }
    health_id_t hb = health_watch("ddb", 120);         /* ticket 20: a slow lookup, or a 30 s pause */
    for (;;) {
        char ids[BATCH][7];
        int n = 0;
        health_idle(hb);                                    /* ticket 20: waiting for work is fine */
        xQueueReceive(wants, ids[0], portMAX_DELAY);        /* wait for the first */
        health_beat(hb);
        n = 1;
        vTaskDelay(pdMS_TO_TICKS(GAP_MS));                   /* polite, and collects a batch */
        while (n < BATCH && xQueueReceive(wants, ids[n], 0) == pdTRUE) {
            bool dup = false;
            for (int i = 0; i < n; i++) dup |= strcmp(ids[i], ids[n]) == 0;
            if (!dup) n++;
        }
        xSemaphoreTake(lock, portMAX_DELAY);                 /* drop ones answered meanwhile */
        int k = 0;
        for (int i = 0; i < n; i++) if (!find(ids[i])) memcpy(ids[k++], ids[i], 7);
        xSemaphoreGive(lock);
        if (k == 0) continue;

        health_idle(hb);                                    /* ... and for Wi-Fi */
        xEventGroupWaitBits(net_events, online, pdFALSE, pdTRUE, portMAX_DELAY);
        health_beat(hb);
        char url[sizeof(DDB_URL) + BATCH * 7];
        int len = snprintf(url, sizeof(url), "%s", DDB_URL);
        for (int i = 0; i < k; i++) len += snprintf(url + len, sizeof(url) - len, "%s%s", i ? "," : "", ids[i]);
        if (!client) {
            esp_http_client_config_t cfg = { .url = url, .event_handler = on_http_event, .user_data = &reply,
                                             .crt_bundle_attach = esp_crt_bundle_attach, .timeout_ms = 10000,
                                             .user_agent = "esp32-plane-radar/1.0", .keep_alive_enable = true };
            client = esp_http_client_init(&cfg);
        } else {
            esp_http_client_set_url(client, url);
        }
        reply.len = 0;
        reply.too_big = false;
        esp_err_t err = client ? esp_http_client_perform(client) : ESP_ERR_NO_MEM;
        int status = client ? esp_http_client_get_status_code(client) : 0;
        cJSON *root = (err == ESP_OK && status == 200 && !reply.too_big) ? cJSON_ParseWithLength(reply.data, reply.len) : NULL;
        const cJSON *devices = root ? cJSON_GetObjectItemCaseSensitive(root, "devices") : NULL;
        if (!cJSON_IsArray(devices)) {
            ESP_LOGW(TAG, "Lookup failed (%s, HTTP %d): pausing %d s", esp_err_to_name(err), status, PAUSE_MS / 1000);
            cJSON_Delete(root);
            if (client) { esp_http_client_cleanup(client); client = NULL; }
            vTaskDelay(pdMS_TO_TICKS(PAUSE_MS));             /* not stored: asked again next time it's heard */
            continue;
        }
        int listed = 0;
        for (int i = 0; i < k; i++) {
            ddb_entry_t e = { .state = OGN_ID_NOT_LISTED };     /* not in the reply: not registered */
            const cJSON *d;
            cJSON_ArrayForEach(d, devices) {
                char id[7];
                copy_json(d, "device_id", id, sizeof(id));
                if (strcmp(id, ids[i]) != 0) continue;
                char yn[2];
                e.state = OGN_ID_LISTED;
                copy_json(d, "tracked", yn, sizeof(yn));    e.tracked = yn[0] == 'Y';
                copy_json(d, "identified", yn, sizeof(yn)); e.identified = yn[0] == 'Y';
                copy_json(d, "cn", e.cn, sizeof(e.cn));
                copy_json(d, "registration", e.registration, sizeof(e.registration));
                copy_json(d, "aircraft_model", e.model, sizeof(e.model));
                listed++;
                break;
            }
            store(ids[i], &e);
        }
        cJSON_Delete(root);
        ESP_LOGI(TAG, "Asked about %d, %d registered", k, listed);
    }
}

void ddb_start(EventGroupHandle_t net, EventBits_t online_bit)
{
    net_events = net;
    online = online_bit;
    wants = xQueueCreate(64, 7);
    lock = xSemaphoreCreateMutex();
    cache = heap_caps_calloc(CACHE_SIZE, sizeof(slot_t), MALLOC_CAP_SPIRAM);
    if (!wants || !lock || !cache) { ESP_LOGE(TAG, "Not enough memory: OGN aircraft stay hidden"); return; }
    if (xTaskCreatePinnedToCoreWithCaps(ddb_task, "ddb", 8 * 1024, NULL, 3, NULL, tskNO_AFFINITY, MALLOC_CAP_SPIRAM) != pdPASS)
        ESP_LOGE(TAG, "Could not start the ddb task");
}

ddb_entry_t ddb_lookup(const char *address)
{
    ddb_entry_t e = { .state = OGN_ID_UNKNOWN };
    if (!cache) return e;
    xSemaphoreTake(lock, portMAX_DELAY);
    slot_t *s = find(address);
    if (s) { e = s->e; s->used = ++use_clock; }
    xSemaphoreGive(lock);
    if (!s) {
        char id[7];
        strlcpy(id, address, sizeof(id));
        xQueueSendToBack(wants, id, 0);          /* full? it's asked again next beacon */
    }
    return e;
}
