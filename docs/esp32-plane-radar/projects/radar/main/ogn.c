/*
 * ESP32 Plane Radar · ogn.c. Tickets 17, 19 and 20 (GJA-1024, GJA-1026, GJA-1027).
 */
#include "ogn.h"
#include "health.h"                     /* ticket 20: the watchdog for network tasks */

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <netdb.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "ddb.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ogn_parse.h"

static const char *TAG = "ogn";

#define SERVER      "aprs.glidernet.org"
#define PORT        "14580"
#define FILTER_KM   100                  /* about 54 nm around the field         */
#define TABLE_MAX   64                   /* aircraft followed at once            */
#define FORGET_US   (60 * 1000000LL)     /* spec: drop after 60 s unseen         */
#define SILENT_US   (60 * 1000000LL)     /* nothing for a minute: reconnect      */
#define KEEPALIVE_US (240 * 1000000LL)   /* our "#" line every 4 minutes         */

typedef struct {
    ogn_beacon_t b;                      /* the latest beacon                    */
    int64_t      heard_us;               /* when it arrived (0 = free slot)      */
} entry_t;

static entry_t *table;                   /* TABLE_MAX, in PSRAM                   */
static SemaphoreHandle_t lock;
static EventGroupHandle_t net_events;
static EventBits_t online;
static const airport_t *volatile watched;
static volatile bool enabled = true;
static volatile bool unnamed_shown = true;              /* ticket 19: the settings page */
static ogn_status_t status;

static void remember(const ogn_beacon_t *b, int64_t now)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    entry_t *slot = NULL, *oldest = &table[0];
    for (int i = 0; i < TABLE_MAX && !slot; i++) {
        if (table[i].heard_us && strcmp(table[i].b.address, b->address) == 0) slot = &table[i];
    }
    for (int i = 0; i < TABLE_MAX && !slot; i++) {
        if (!table[i].heard_us || now - table[i].heard_us > FORGET_US) slot = &table[i];
        else if (table[i].heard_us < oldest->heard_us) oldest = &table[i];
    }
    if (!slot) slot = oldest;
    slot->b = *b;
    slot->heard_us = now;
    xSemaphoreGive(lock);
}

/* One line from the server. */
static void handle_line(const char *line)
{
    ogn_beacon_t b;
    ogn_kind_t k = ogn_parse_line(line, &b);
    int64_t now = esp_timer_get_time();
    status.lines++;
    const airport_t *w = watched;
    const char *rx = (k == OGN_AIRCRAFT) ? b.receiver : (k == OGN_RECEIVER || k == OGN_RECEIVER_STATUS) ? b.name : "";
    if (w && rx[0] && strcmp(rx, w->code) == 0) status.watched_rx_us = now;   /* "EGBB", "5B2" ... */
    if (k != OGN_AIRCRAFT || !b.has_id) return;
    status.aircraft_beacons++;
    if (b.notrack || b.stealth) return;                    /* never even keep these */
    remember(&b, now);
}

static void ogn_task(void *arg)
{
    enum { BUF_SIZE = 1024 };                              /* one line is ~150 characters */
    char *buf = heap_caps_malloc(BUF_SIZE, MALLOC_CAP_SPIRAM);   /* not scarce internal RAM */
    uint32_t backoff_s = 5;
    if (!buf) { ESP_LOGE(TAG, "No PSRAM"); vTaskDelete(NULL); }
    health_id_t hb = health_watch("ogn", 150);             /* ticket 20 */
    for (;;) {
        health_idle(hb);                                   /* waiting for Wi-Fi: fine */
        xEventGroupWaitBits(net_events, online, pdFALSE, pdTRUE, portMAX_DELAY);
        health_beat(hb);
        const airport_t *w = watched;
        if (!enabled || !w) { vTaskDelay(pdMS_TO_TICKS(1000)); continue; }

        struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *ai = NULL;
        int s = -1;
        if (getaddrinfo(SERVER, PORT, &hints, &ai) == 0 && ai) {   /* ask the DNS every time (OGN wiki) */
            s = socket(ai->ai_family, ai->ai_socktype, 0);
            if (s >= 0 && connect(s, ai->ai_addr, ai->ai_addrlen) != 0) { close(s); s = -1; }
        }
        if (ai) freeaddrinfo(ai);
        health_beat(hb);                                   /* DNS and connect are done, either way */
        if (s < 0) {
            ESP_LOGW(TAG, "Can't connect to %s: next try in %" PRIu32 " s", SERVER, backoff_s);
            vTaskDelay(pdMS_TO_TICKS(backoff_s * 1000));
            backoff_s = backoff_s * 2 > 60 ? 60 : backoff_s * 2;
            continue;
        }
        struct timeval tv = { .tv_sec = 5 };
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        char login[160];
        int n = snprintf(login, sizeof(login), "user RADAR%04u pass -1 vers esp32-plane-radar 1.0 filter r/%.3f/%.3f/%d\r\n",
                         (unsigned)(esp_random() % 10000), w->lat, w->lon, FILTER_KM);
        send(s, login, n, 0);
        ESP_LOGI(TAG, "Connected: %d km around %s", FILTER_KM, w->code);
        status.connected = true;
        int64_t last_rx = esp_timer_get_time(), last_ka = last_rx;
        size_t len = 0;
        while (enabled && watched == w) {
            int r = recv(s, buf + len, BUF_SIZE - 1 - len, 0);   /* at most 5 s */
            int64_t now = esp_timer_get_time();
            health_beat(hb);
            if (r > 0) {
                last_rx = now;
                backoff_s = 5;
                len += r;
                buf[len] = '\0';
                char *start = buf, *nl;
                while ((nl = strchr(start, '\n')) != NULL) {   /* whole lines only */
                    *nl = '\0';
                    if (nl > start && nl[-1] == '\r') nl[-1] = '\0';
                    handle_line(start);
                    start = nl + 1;
                }
                len = strlen(start);                           /* keep the unfinished part */
                memmove(buf, start, len + 1);
                if (len >= BUF_SIZE - 1) len = 0;              /* a "line" this long is junk */
            } else if (r == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
                ESP_LOGW(TAG, "Connection closed");
                break;
            }
            if (now - last_rx > SILENT_US) {
                ESP_LOGW(TAG, "Nothing for a minute: reconnecting");
                break;
            }
            if (now - last_ka > KEEPALIVE_US) {
                send(s, "# esp32-plane-radar keepalive\r\n", 31, 0);
                last_ka = now;
            }
        }
        close(s);
        status.connected = false;
        vTaskDelay(pdMS_TO_TICKS(backoff_s * 1000));
        backoff_s = backoff_s * 2 > 60 ? 60 : backoff_s * 2;
    }
}

void ogn_start(EventGroupHandle_t net, EventBits_t online_bit)
{
    net_events = net;
    online = online_bit;
    lock = xSemaphoreCreateMutex();
    table = heap_caps_calloc(TABLE_MAX, sizeof(entry_t), MALLOC_CAP_SPIRAM);
    if (!lock || !table) { ESP_LOGE(TAG, "Not enough memory: no OGN"); return; }
    ddb_start(net, online_bit);
    /* No TLS here, so a small stack; in PSRAM like the routes task's. */
    if (xTaskCreatePinnedToCoreWithCaps(ogn_task, "ogn", 6 * 1024, NULL, 3, NULL, tskNO_AFFINITY, MALLOC_CAP_SPIRAM) != pdPASS)
        ESP_LOGE(TAG, "Could not start the ogn task");
}

void ogn_watch(const airport_t *field)
{
    watched = field;                                       /* the task reconnects with the new filter */
    if (field) strlcpy(status.watched_rx, field->code, sizeof(status.watched_rx));
    status.watched_rx_us = 0;
}

void ogn_enable(bool on) { enabled = on; }

void ogn_show_unnamed(bool show) { unnamed_shown = show; }

size_t ogn_snapshot(aircraft_t *out, size_t max)
{
    size_t n = 0;
    uint32_t hidden = 0, heard = 0;
    if (!table) return 0;
    int64_t now = esp_timer_get_time();
    time_t utc = time(NULL);
    struct tm tm;
    gmtime_r(&utc, &tm);
    long sod = tm.tm_hour * 3600L + tm.tm_min * 60 + tm.tm_sec;   /* seconds of the UTC day */

    xSemaphoreTake(lock, portMAX_DELAY);
    for (int i = 0; i < TABLE_MAX && n < max; i++) {
        entry_t *e = &table[i];
        if (!e->heard_us || now - e->heard_us > FORGET_US) { e->heard_us = 0; continue; }
        heard++;
        const ogn_beacon_t *b = &e->b;
        bool adsb_relay = strcmp(b->tocall, "OGADSB") == 0;   /* public, like adsb.fi */
        ddb_entry_t d = { .state = OGN_ID_NOT_LISTED };
        if (!adsb_relay) d = ddb_lookup(b->address);            /* asks in the background if new */
        char label[sizeof(out[0].callsign)];
        bool named;
        if (!ogn_present(b, &d, label, sizeof(label), &named)) { hidden++; continue; }   /* the privacy rules */
        if (!named && !unnamed_shown) { hidden++; continue; }   /* your choice: hide unnamed ones */
        aircraft_t *a = &out[n++];
        memset(a, 0, sizeof(*a));
        for (int j = 0; j < 6; j++) a->hex[j] = (char)tolower((unsigned char)b->address[j]);   /* like adsb.fi */
        strlcpy(a->callsign, label, sizeof(a->callsign));
        if (named && !adsb_relay) {
            strlcpy(a->reg, d.registration, sizeof(a->reg));
            strlcpy(a->desc, d.model, sizeof(a->desc));
        }
        strlcpy(a->type, ogn_type_name(b->type), sizeof(a->type));
        a->lat = b->lat;
        a->lon = b->lon;
        a->alt_ft = b->alt_ft;
        a->gs_kt = b->speed_kt;
        a->track_deg = b->track_deg;
        a->vrate_fpm = b->climb_fpm;
        long fix = (long)(b->hhmmss / 10000) * 3600 + (b->hhmmss / 100 % 100) * 60 + b->hhmmss % 100;
        long age = ((sod - fix) % 86400 + 86400) % 86400;              /* across midnight too */
        a->pos_age_s = (utc > 1700000000 && age < 60) ? (float)age : (float)((now - e->heard_us) / 1000000);
        a->source = AC_SOURCE_OGN;
        a->category = b->type;
    }
    status.heard = heard;
    status.shown = (uint32_t)n;
    status.hidden = hidden;
    xSemaphoreGive(lock);
    return n;
}

void ogn_status(ogn_status_t *out) { *out = status; }
