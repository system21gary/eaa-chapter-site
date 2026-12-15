/*
 * Mom's Radar · gary.c: see gary.h. The OGN part follows 1.0's ogn.c
 * (ticket 17): one TCP connection, read-only login, a "#" keep-alive every
 * 4 minutes, a fresh connection after a silent minute (the server itself
 * sends a comment line every 20 s or so, even when we hear no aircraft).
 */
#include "gary.h"
#include "health.h"
#include "ogn_parse.h"

#include <ctype.h>
#include <math.h>
#include <errno.h>
#include <netdb.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "gary";

#define NVS_NS       "gift"
#define CLOCK_OK     1700000000u          /* the network clock is set */
#define SERVER       "aprs.glidernet.org"
#define PORT         "14580"
#define SILENT_US    (60 * 1000000LL)
#define KEEPALIVE_US (240 * 1000000LL)
#define OGN_REG      "N177RF"             /* its trackers are whatever the DDB lists for it */
#define DDB_URL      "https://ddb.glidernet.org/download/?j=1&registration=" OGN_REG
#define DDB_EVERY_S  (24 * 3600)
#define DDB_RETRY_S  (30 * 60)
#define SAVE_EVERY_S 600                  /* while flying: to flash every 10 minutes */

/* N177RF's OGN trackers: asked for by registration once a day, so a tracker
 * added or swapped later is followed without a new build. On 15 Dec 2026 the
 * DDB listed four OGN trackers: 830C7C, 9DC560, B67161, C622A0.          */
#define OGN_MAX 8
typedef struct {
    char    id[7];                        /* "830C7C" */
    uint8_t tracked, identified;          /* the owner's choices in the DDB */
} ogn_dev_t;
static ogn_dev_t ogn_devs[OGN_MAX];       /* only the gary task uses these */
static uint8_t ogn_n;
#define OGN_AC 1                          /* they are all N177RF: ac[1] */

static const struct { const char *reg, *hex, *what; } AIRCRAFT[GARY_N] = {
    { "N40CQ",  "a4aa89", "Pipistrel" },
    { "N177RF", "a134ab", "glider" },
};

static SemaphoreHandle_t lock;
static gary_t *state;                     /* in PSRAM, under 'lock' */
static uint32_t version;
static bool dirty[GARY_N];
static uint32_t saved_at[GARY_N];
static bool was_live[GARY_N];
static gary_stats_t stats = { .ddb_ok = -1 };
static uint32_t demo_until;              /* a pretend flight until then (UTC); 0 none */
static uint32_t test_until;              /* another aircraft as Gary until then (UTC); 0 none */
static char test_hex[7];                 /* its ICAO address, lower case */
static char test_name[12];               /* its callsign or registration, once heard */
#define TEST_S 3600
static bool ddb_known;                    /* an answer, now or saved from before */
static EventGroupHandle_t net_events;
static EventBits_t online;

/* --- Flash: each aircraft's last flight --------------------------------------- */
static void flight_save(int i)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    char key[4] = { 'f', 'l', (char)('0' + i), 0 };
    gt_flight_t *f = &state->ac[i].flight;
    size_t len = sizeof(*f) - sizeof(f->pts) + f->n * sizeof(gt_point_t);   /* only the points in use */
    esp_err_t err = nvs_set_blob(h, key, f, len);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "%s's flight saved: %u points (%s)", AIRCRAFT[i].reg, f->n, esp_err_to_name(err));
}

static void flight_load(nvs_handle_t h, int i)
{
    char key[4] = { 'f', 'l', (char)('0' + i), 0 };
    gt_flight_t *f = &state->ac[i].flight;
    size_t len = sizeof(*f);
    memset(f, 0, sizeof(*f));
    if (nvs_get_blob(h, key, f, &len) != ESP_OK || f->n > GT_POINTS
        || len != sizeof(*f) - sizeof(f->pts) + f->n * sizeof(gt_point_t)) {
        memset(f, 0, sizeof(*f));                          /* none, or not ours: start clean */
        return;
    }
    f->over = 1;                                           /* we were off: whatever it was, it's over */
    ESP_LOGI(TAG, "%s: last flight from flash, %u points", AIRCRAFT[i].reg, f->n);
}

static void flights_load(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    for (int i = 0; i < GARY_N; i++) flight_load(h, i);
    size_t len = sizeof(ogn_devs);
    if (nvs_get_blob(h, "ogn", ogn_devs, &len) == ESP_OK && len % sizeof(ogn_dev_t) == 0) {
        ogn_n = (uint8_t)(len / sizeof(ogn_dev_t));                /* the DDB's last answer */
        ddb_known = true;
    }
    nvs_close(h);
}

/* --- One position, from either source ----------------------------------------- */
static void take(int i, const gt_fix_t *x, bool named, uint16_t trk)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    if (demo_until && i == 0) { xSemaphoreGive(lock); return; }   /* the pretend flight has it for now */
    gary_ac_t *a = &state->ac[i];
    int got = gt_feed(&a->flight, x);
    if (got == GT_NEW) {
        ESP_LOGI(TAG, "%s is flying (%s)", AIRCRAFT[i].reg, x->source ? "OGN" : "adsb.fi");
        saved_at[i] = x->t;                                /* saved straight away (housekeeping) */
    }
    if (got != GT_NOTHING) dirty[i] = true;
    if (x->t >= a->seen) {
        a->seen = x->t;
        a->seen_lat = x->lat;
        a->seen_lon = x->lon;
        a->seen_ground = x->on_ground || x->gs_kt < GT_FLYING_KT;
        a->seen_kt = x->gs_kt;
        a->seen_trk = trk;
        a->named = named;
    }
    a->live = gt_live(&a->flight, x->t);
    version++;
    xSemaphoreGive(lock);
}

void gary_take_adsb(const aircraft_t *list, size_t n)
{
    stats.adsb_asked++;
    uint32_t now = (uint32_t)time(NULL);
    if (!state || now < CLOCK_OK) return;
    for (size_t k = 0; k < n; k++) {
        for (int i = 0; i < GARY_N; i++) {
            bool test = i == 0 && test_until && strcasecmp(list[k].hex, test_hex) == 0;
            if (!test && strcasecmp(list[k].hex, AIRCRAFT[i].hex) != 0) continue;
            if (!test && i == 0 && test_until) continue;   /* the real N40CQ waits while testing */
            if (test) {
                const char *nm = list[k].reg[0] ? list[k].reg : list[k].callsign;
                if (nm[0]) strlcpy(test_name, nm, sizeof(test_name));   /* "N206BZ" */
                ESP_LOGI(TAG, "Test: %s heard, %d ft, %u kt%s", test_name, (int)list[k].alt_ft,
                         (unsigned)list[k].gs_kt, list[k].on_ground ? ", on the ground" : "");
            }
            float age = list[k].pos_age_s > 0 && list[k].pos_age_s < 600 ? list[k].pos_age_s : 0;
            gt_fix_t x = { .t = now - (uint32_t)age, .lat = list[k].lat, .lon = list[k].lon,
                           .alt_ft = list[k].alt_ft, .gs_kt = list[k].gs_kt,
                           .on_ground = list[k].on_ground, .source = 0 };
            stats.adsb_fixes++;
            take(i, &x, true, list[k].gs_kt >= 5 ? list[k].track_deg : GARY_NO_TRK);   /* ADS-B is public: named */
        }
    }
}

/* A pretend flight or a test is over (call with the lock): N40CQ back as it was. */
static void slot0_back(void)
{
    demo_until = test_until = 0;
    test_hex[0] = '\0';
    state->demo = state->test = false;
    gary_ac_t *a = &state->ac[0];
    a->reg = AIRCRAFT[0].reg;
    a->what = AIRCRAFT[0].what;
    a->named = true;
    a->seen = 0;
    a->seen_kt = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) { flight_load(h, 0); nvs_close(h); }
    else memset(&a->flight, 0, sizeof(a->flight));
    a->live = false;
    was_live[0] = false;
    dirty[0] = false;
    version++;
}

/* Once every 5 s or so (from the OGN task): live or not, and to flash when due. */
static void housekeeping(void)
{
    uint32_t now = (uint32_t)time(NULL);
    if (now < CLOCK_OK) return;
    xSemaphoreTake(lock, portMAX_DELAY);
    if ((demo_until && now > demo_until) || (test_until && now > test_until)) slot0_back();   /* over */
    for (int i = 0; i < GARY_N; i++) {
        gary_ac_t *a = &state->ac[i];
        if (demo_until && i == 0) continue;                /* pretend: never saved */
        bool live = gt_live(&a->flight, now);
        if (live != a->live) { a->live = live; version++; }
        if (test_until && i == 0) { dirty[0] = false; was_live[0] = live; continue; }   /* a test: never saved */
        bool landed = was_live[i] && !live;                /* just ended: save it now */
        was_live[i] = live;
        if (dirty[i] && (landed || saved_at[i] == a->flight.start || now - saved_at[i] >= SAVE_EVERY_S || !live)) {
            flight_save(i);
            saved_at[i] = now;
            dirty[i] = false;
        }
    }
    xSemaphoreGive(lock);
}

/* --- The Devices Database: N177RF's trackers, and may we show them? ----------- */
typedef struct { char *data; size_t len, cap; } body_t;

static esp_err_t on_http_event(esp_http_client_event_t *e)
{
    if (e->event_id != HTTP_EVENT_ON_DATA) return ESP_OK;
    body_t *b = e->user_data;
    if (b->len + e->data_len + 1 > b->cap) return ESP_OK;  /* too long: cut, and the JSON fails */
    memcpy(b->data + b->len, e->data, e->data_len);
    b->len += e->data_len;
    b->data[b->len] = '\0';
    return ESP_OK;
}

static bool ddb_check(void)
{
    body_t b = { .data = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM), .cap = 4096 };
    if (!b.data) return false;
    b.data[0] = '\0';
    esp_http_client_config_t cfg = { .url = DDB_URL, .event_handler = on_http_event, .user_data = &b,
                                     .crt_bundle_attach = esp_crt_bundle_attach, .timeout_ms = 15000,
                                     .user_agent = "esp32-moms-radar/1.0" };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    esp_err_t err = c ? esp_http_client_perform(c) : ESP_ERR_NO_MEM;
    int status = (err == ESP_OK && c) ? esp_http_client_get_status_code(c) : 0;
    if (c) esp_http_client_cleanup(c);
    bool ok = false;
    cJSON *root = status == 200 ? cJSON_ParseWithLength(b.data, b.len) : NULL;
    const cJSON *devs = root ? cJSON_GetObjectItemCaseSensitive(root, "devices") : NULL;
    if (cJSON_IsArray(devs)) {
        ogn_dev_t got[OGN_MAX];                            /* listed for N177RF: nothing else is used */
        uint8_t n = 0;
        const cJSON *d;
        cJSON_ArrayForEach(d, devs) {
            const cJSON *id = cJSON_GetObjectItemCaseSensitive(d, "device_id");
            const cJSON *reg = cJSON_GetObjectItemCaseSensitive(d, "registration");
            const cJSON *tr = cJSON_GetObjectItemCaseSensitive(d, "tracked");
            const cJSON *idf = cJSON_GetObjectItemCaseSensitive(d, "identified");
            if (!cJSON_IsString(id) || strlen(id->valuestring) != 6) continue;
            if (!cJSON_IsString(reg) || strcasecmp(reg->valuestring, OGN_REG) != 0) continue;   /* to be sure */
            if (n == OGN_MAX) { ESP_LOGW(TAG, "More than %d trackers for %s: the rest ignored", OGN_MAX, OGN_REG); break; }
            ogn_dev_t *g = &got[n++];
            memset(g, 0, sizeof(*g));
            for (int k = 0; k < 6; k++) g->id[k] = (char)toupper((unsigned char)id->valuestring[k]);
            g->tracked = cJSON_IsString(tr) && strcmp(tr->valuestring, "Y") == 0;
            g->identified = cJSON_IsString(idf) && strcmp(idf->valuestring, "Y") == 0;
        }
        ok = true;
        bool changed = !ddb_known || n != ogn_n || memcmp(got, ogn_devs, n * sizeof(ogn_dev_t)) != 0;
        memcpy(ogn_devs, got, n * sizeof(ogn_dev_t));
        ogn_n = n;
        ddb_known = true;
        uint8_t tracked = 0;
        for (size_t i = 0; i < ogn_n; i++) tracked += ogn_devs[i].tracked;
        stats.ddb_tracked = tracked;
        stats.ddb_listed = ogn_n;
        if (changed) {                                     /* flash only when it's news */
            nvs_handle_t h;
            if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
                if (ogn_n) nvs_set_blob(h, "ogn", ogn_devs, ogn_n * sizeof(ogn_dev_t));
                else nvs_erase_key(h, "ogn");
                nvs_commit(h);
                nvs_close(h);
            }
        }
        char ids[OGN_MAX * 8 + 1] = "";
        for (size_t i = 0; i < ogn_n; i++) {
            strcat(ids, i ? " " : "");
            strcat(ids, ogn_devs[i].id);
            if (!ogn_devs[i].tracked) strcat(ids, "-");
        }
        ESP_LOGI(TAG, "OGN Devices Database: %s has %u trackers, %u may be shown (%s)%s",
                 OGN_REG, ogn_n, tracked, ids, changed ? ", changed" : "");
    } else {
        ESP_LOGW(TAG, "OGN Devices Database: no answer (HTTP %d); keeping what we knew", status);
    }
    cJSON_Delete(root);
    free(b.data);
    stats.ddb_ok = ok;
    return ok;
}

/* --- One line from OGN ------------------------------------------------------------- */
static void handle_line(const char *line)
{
    stats.ogn_lines++;
    ogn_beacon_t b;
    if (ogn_parse_line(line, &b) != OGN_AIRCRAFT || !b.has_id) return;
    if (b.notrack || b.stealth) return;                    /* the owner's own "don't track me" */
    for (size_t i = 0; i < ogn_n; i++) {
        if (strcasecmp(b.address, ogn_devs[i].id) != 0) continue;
        if (!ogn_devs[i].tracked) return;                  /* the DDB says no */
        uint32_t now = (uint32_t)time(NULL);
        if (now < CLOCK_OK) return;
        gt_fix_t x = { .t = now, .lat = b.lat, .lon = b.lon, .alt_ft = b.alt_ft,
                       .gs_kt = b.has_course ? b.speed_kt : 0, .on_ground = false, .source = 1 };
        stats.ogn_fixes++;
        take(OGN_AC, &x, ogn_devs[i].identified, b.has_course && b.speed_kt >= 5 ? b.track_deg % 360 : GARY_NO_TRK);
        return;
    }
}

/* Sleep in 5 s steps, keeping the books (and the watchdog) up to date. */
static void nap(health_id_t hb, uint32_t seconds)
{
    for (uint32_t s = 0; s < seconds; s += 5) {
        health_beat(hb);
        housekeeping();
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

static void gary_task(void *arg)
{
    enum { BUF_SIZE = 1024 };
    char *buf = heap_caps_malloc(BUF_SIZE, MALLOC_CAP_SPIRAM);
    if (!buf) { ESP_LOGE(TAG, "No PSRAM"); vTaskDelete(NULL); }
    health_id_t hb = health_watch("gary", 150);
    uint32_t backoff_s = 5;
    int64_t next_ddb_us = 0;
    for (;;) {
        if (!(xEventGroupGetBits(net_events) & online)) {   /* no Wi-Fi: keep the books, wait */
            nap(hb, 5);
            continue;
        }
        if (esp_timer_get_time() >= next_ddb_us) {
            bool ok = ddb_check();
            next_ddb_us = esp_timer_get_time() + (int64_t)(ok ? DDB_EVERY_S : DDB_RETRY_S) * 1000000;
            health_beat(hb);
        }
        uint8_t listening = 0;
        for (size_t i = 0; i < ogn_n; i++) listening += ogn_devs[i].tracked;
        if (!listening) {                                  /* none to follow (or no answer yet): wait */
            nap(hb, 60);
            continue;
        }
        struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *ai = NULL;
        int s = -1;
        if (getaddrinfo(SERVER, PORT, &hints, &ai) == 0 && ai) {
            s = socket(ai->ai_family, ai->ai_socktype, 0);
            if (s >= 0 && connect(s, ai->ai_addr, ai->ai_addrlen) != 0) { close(s); s = -1; }
        }
        if (ai) freeaddrinfo(ai);
        health_beat(hb);
        if (s < 0) {
            ESP_LOGW(TAG, "Can't connect to %s: next try in %u s", SERVER, (unsigned)backoff_s);
            nap(hb, backoff_s);
            backoff_s = backoff_s * 2 > 60 ? 60 : backoff_s * 2;
            continue;
        }
        struct timeval tv = { .tv_sec = 5 };
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        char login[700];                                   /* 8 trackers x 6 prefixes: about 520 */
        int n = snprintf(login, sizeof(login), "user MOMS%04u pass -1 vers esp32-moms-radar 1.0 filter b",
                         (unsigned)(esp_random() % 10000));
        static const char *const PREFIX[] = { "OGN", "FLR", "ICA", "SKY", "FNT", "PAW" };   /* however it's relayed */
        for (size_t i = 0; i < ogn_n; i++)
            for (size_t p = 0; ogn_devs[i].tracked && p < sizeof(PREFIX) / sizeof(PREFIX[0]); p++)
                n += snprintf(login + n, sizeof(login) - n, "/%s%s", PREFIX[p], ogn_devs[i].id);
        n += snprintf(login + n, sizeof(login) - n, "\r\n");
        send(s, login, n, 0);
        ESP_LOGI(TAG, "OGN: listening for %s's %u trackers", OGN_REG, listening);
        stats.ogn_connected = true;
        int64_t last_rx = esp_timer_get_time(), last_ka = last_rx, last_house = 0;
        size_t len = 0;
        for (;;) {
            int r = recv(s, buf + len, BUF_SIZE - 1 - len, 0);   /* at most 5 s */
            int64_t now = esp_timer_get_time();
            health_beat(hb);
            if (r > 0) {
                last_rx = now;
                backoff_s = 5;
                len += r;
                buf[len] = '\0';
                char *start = buf, *nl;
                while ((nl = strchr(start, '\n')) != NULL) {
                    *nl = '\0';
                    if (nl > start && nl[-1] == '\r') nl[-1] = '\0';
                    handle_line(start);
                    start = nl + 1;
                }
                len = strlen(start);
                memmove(buf, start, len + 1);
                if (len >= BUF_SIZE - 1) len = 0;
            } else if (r == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
                ESP_LOGW(TAG, "OGN: connection closed");
                break;
            }
            if (now - last_rx > SILENT_US) { ESP_LOGW(TAG, "OGN: nothing for a minute, reconnecting"); break; }
            if (now - last_ka > KEEPALIVE_US) {
                send(s, "# esp32-moms-radar keepalive\r\n", 30, 0);
                last_ka = now;
            }
            if (now - last_house > 5000000) { housekeeping(); last_house = now; }
            if (now >= next_ddb_us) break;                 /* once a day: ask the DDB again, then reconnect */
        }
        close(s);
        stats.ogn_connected = false;
        nap(hb, backoff_s);
        backoff_s = backoff_s * 2 > 60 ? 60 : backoff_s * 2;
    }
}

void gary_start(EventGroupHandle_t net, EventBits_t online_bit)
{
    net_events = net;
    online = online_bit;
    lock = xSemaphoreCreateMutex();
    state = heap_caps_calloc(1, sizeof(gary_t), MALLOC_CAP_SPIRAM);
    if (!lock || !state) { ESP_LOGE(TAG, "Not enough memory: no Gary"); return; }
    for (int i = 0; i < GARY_N; i++) {
        state->ac[i].reg = AIRCRAFT[i].reg;
        state->ac[i].what = AIRCRAFT[i].what;
        state->ac[i].named = true;
    }
    flights_load();
    for (size_t i = 0; i < ogn_n; i++) stats.ddb_tracked += ogn_devs[i].tracked;
    stats.ddb_listed = ogn_n;
    version++;
    /* TLS for the DDB: a bigger stack, in PSRAM like 1.0's ddb task. */
    if (xTaskCreatePinnedToCoreWithCaps(gary_task, "gary", 8 * 1024, NULL, 3, NULL, tskNO_AFFINITY, MALLOC_CAP_SPIRAM) != pdPASS)
        ESP_LOGE(TAG, "Could not start the gary task");
}

void gary_get(gary_t *out)
{
    if (!lock) { memset(out, 0, sizeof(*out)); return; }
    xSemaphoreTake(lock, portMAX_DELAY);
    *out = *state;
    xSemaphoreGive(lock);
}

uint32_t gary_version(void) { return version; }

int gary_pick(const gary_t *g)
{
    if (g->test) return g->ac[0].flight.start ? 0 : -1;    /* a test: nothing else until it ends */
    int best = -1;
    for (int i = 0; i < GARY_N; i++) {
        const gary_ac_t *a = &g->ac[i];
        if (a->flight.start == 0) continue;
        if (best < 0) { best = i; continue; }
        const gary_ac_t *b = &g->ac[best];
        if (a->live != b->live) { if (a->live) best = i; continue; }
        if (a->flight.end > b->flight.end) best = i;
    }
    return best;
}

void gary_stats(gary_stats_t *out) { *out = stats; }

void gary_demo(void)
{
    uint32_t now = (uint32_t)time(NULL);
    if (!state || now < CLOCK_OK) return;
    xSemaphoreTake(lock, portMAX_DELAY);
    if (test_until) slot0_back();                          /* one or the other */
    gary_ac_t *a = &state->ac[0];
    memset(&a->flight, 0, sizeof(a->flight));
    /* 25 minutes so far: out from 5B2 to the north-east, round, and back towards it. */
    const double lat0 = 43.0512, lon0 = -73.8612;
    for (int k = 0; k <= 75; k++) {
        float u = k / 75.0f * 5.0f;                        /* radians round the loop */
        gt_fix_t x = { .t = now - 1500 + k * 20, .gs_kt = 60, .source = 0,
                       .lat = lat0 + 0.09 * sin(u) + 0.04 * sin(u / 2), .lon = lon0 + 0.16 * (1 - cos(u)),
                       .alt_ft = 300 + (int32_t)(3000 * sin(u / 5.0f * 3.1f)) };
        gt_feed(&a->flight, &x);
    }
    double lat, lon;
    int32_t alt;
    gt_last(&a->flight, &lat, &lon, &alt);
    a->seen = now;
    a->seen_lat = lat;
    a->seen_lon = lon;
    a->seen_ground = false;
    a->seen_kt = 60;
    a->seen_trk = GARY_NO_TRK;                             /* pretend: no gliding */
    a->named = true;
    a->live = true;
    state->demo = true;
    demo_until = now + 180;
    version++;
    xSemaphoreGive(lock);
    ESP_LOGI(TAG, "A pretend flight for 3 minutes");
}

bool gary_test(const char *hex)
{
    if (!state || !hex) return false;
    size_t n = strlen(hex);
    if (n != 0 && n != 6) return false;
    for (size_t k = 0; k < n; k++) if (!isxdigit((unsigned char)hex[k])) return false;
    uint32_t now = (uint32_t)time(NULL);
    xSemaphoreTake(lock, portMAX_DELAY);
    if (demo_until || test_until) slot0_back();            /* whatever was on: off first */
    if (n == 6) {
        for (int k = 0; k < 6; k++) test_hex[k] = (char)tolower((unsigned char)hex[k]);
        test_hex[6] = '\0';
        for (int k = 0; k < 6; k++) test_name[k] = (char)toupper((unsigned char)hex[k]);
        test_name[6] = '\0';                               /* until adsb.fi gives its registration */
        test_until = (now > CLOCK_OK ? now : CLOCK_OK) + TEST_S;
        gary_ac_t *a = &state->ac[0];
        memset(&a->flight, 0, sizeof(a->flight));
        a->reg = test_name;
        a->what = "test aircraft";
        a->named = true;
        a->live = false;
        a->seen = 0;
        state->test = true;
        version++;
        ESP_LOGI(TAG, "Test: following %s as Gary for an hour", test_hex);
    } else {
        ESP_LOGI(TAG, "Test stopped");
    }
    xSemaphoreGive(lock);
    return true;
}

void gary_test_words(const gary_t *g, char *out, size_t len)
{
    const gary_ac_t *a = &g->ac[0];
    uint32_t now = (uint32_t)time(NULL);
    if (!g->test) { out[0] = '\0'; return; }
    if (!a->seen) {
        snprintf(out, len, "Not heard yet (adsb.fi is asked every 30 seconds). "
                           "Nothing after 2 minutes? Check the hex code.");
        return;
    }
    uint32_t ago = now > a->seen ? now - a->seen : 0;
    char when[24];
    if (ago < 90) snprintf(when, sizeof(when), "%u seconds ago", (unsigned)ago);
    else snprintf(when, sizeof(when), "%u minutes ago", (unsigned)((ago + 30) / 60));
    int mph = (int)lroundf(a->seen_kt * 1.15078f);
    if (a->live) snprintf(out, len, "%s heard %s, flying at %d mph.", a->reg, when, mph);
    else if (a->flight.start) snprintf(out, len, "%s heard %s: its flight is over, shown as Gary's last flight.", a->reg, when);
    else if (a->seen_ground) snprintf(out, len, "%s heard %s, on the ground (%d mph). It shows once it takes off.", a->reg, when, mph);
    else snprintf(out, len, "%s heard %s.", a->reg, when);
}

void gary_test_heard(char *out, size_t len)
{
    out[0] = '\0';
    if (!lock || !state) return;
    xSemaphoreTake(lock, portMAX_DELAY);
    gary_test_words(state, out, len);
    xSemaphoreGive(lock);
}

void gary_test_status(char hex[7], uint32_t *minutes_left)
{
    uint32_t now = (uint32_t)time(NULL);
    hex[0] = '\0';
    *minutes_left = 0;
    if (!lock) return;
    xSemaphoreTake(lock, portMAX_DELAY);
    if (test_until && test_until > now) {
        strlcpy(hex, test_hex, 7);
        *minutes_left = (test_until - now + 59) / 60;
    }
    xSemaphoreGive(lock);
}

bool gary_poll_fast(void)
{
    bool fast = false;
    if (!lock || !state) return false;
    xSemaphoreTake(lock, portMAX_DELAY);
    fast = test_until != 0;
    for (int i = 0; i < GARY_N; i++) fast |= state->ac[i].live;
    xSemaphoreGive(lock);
    return fast;
}

void gary_hexes(char *out, size_t len)
{
    char t[7] = "";
    if (lock) {
        xSemaphoreTake(lock, portMAX_DELAY);
        strlcpy(t, test_hex, sizeof(t));
        xSemaphoreGive(lock);
    }
    snprintf(out, len, "%s%s%s", GARY_ADSB_HEXES, t[0] ? "," : "", t);
}
