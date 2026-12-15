/*
 * Mom's Radar · the board itself: updates on trial (rollback), crash
 * reports, the Wi-Fi setup screen, "No internet" with its Wi-Fi help, and
 * the board's vitals for /health. From Plane Radar 1.0's ui_system.c,
 * without the Debug panel.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "esp_core_dump.h"
#include "esp_ota_ops.h"
#include "internal_stack.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/task.h"
#include "ui.h"
#include "health.h"
#include "healthweb.h"
#include "portal.h"

static const char *TAG = "moms";

/* --- Memory, in the log every 5 minutes (1.0 showed it in Settings) ------------- */
void memory_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(5000));
    for (;;) {
        ESP_LOGI(TAG, "Memory: RAM %u KB free (lowest %u KB), PSRAM %u KB free (lowest %u KB)",
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                 (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
                 (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM) / 1024));
        vTaskDelay(pdMS_TO_TICKS(300000));
    }
}

#if OTA_TEST_BAD
static int *volatile crash_ptr = NULL;     /* volatile: the compiler can't "fix" it */
#endif

/* --- Updates over Wi-Fi: the trial (ticket 20) -------------------------------------
 * After an update the bootloader starts the new version "on trial"
 * (PENDING_VERIFY). It has 3 minutes to prove itself: reach Wi-Fi and run
 * a full minute with the screen and network tasks healthy (any watchdog
 * or crash restarts it). Then we tell the bootloader to keep it. If it
 * restarts before that, or can't get there in 3 minutes, the bootloader
 * goes back to the version before, by itself. A version flashed by USB
 * is never on trial.
 * OTA_TEST_BAD 1 makes a deliberately broken build, to watch that happen:
 * it crashes 20 s after starting, every time. Build it, install it from
 * the page, watch it go back. Then set it to 0 again!                    */

#define TRIAL_OK_S   60
#define TRIAL_MAX_S  180
bool on_trial;
char update_note[96];                   /* Settings: "Update to ... rolled back" */

void ota_boot_check(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(run, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
        on_trial = true;
        ESP_LOGW(TAG, "New version %s on trial: Wi-Fi and %d s healthy to keep it", esp_app_get_description()->version, TRIAL_OK_S);
    }
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();   /* an update that failed */
    esp_app_desc_t d;
    if (bad && esp_ota_get_partition_description(bad, &d) == ESP_OK) {
        snprintf(update_note, sizeof(update_note), "Update to %.32s failed to start: rolled back", d.version);
        ESP_LOGW(TAG, "%s", update_note);
    }
}

/* These change the OTA data, which means mapping it: not from the LVGL
 * task's PSRAM stack (see internal_stack.h). */
static void mark_valid(void *arg) { esp_ota_mark_app_valid_cancel_rollback(); }
static void mark_invalid(void *arg) { esp_ota_mark_app_invalid_rollback_and_reboot(); }

void ota_trial_cb(lv_timer_t *t)          /* LVGL timer, once a second, while on trial */
{
    int64_t up_s = esp_timer_get_time() / 1000000;
    bool online = net_events && (xEventGroupGetBits(net_events) & NET_ONLINE);
    static int64_t online_since;
    if (!online) online_since = 0;
    else if (online_since == 0) online_since = up_s;
    if (online_since && up_s - online_since >= TRIAL_OK_S) {
        on_internal_stack(mark_valid, NULL);       /* the bootloader keeps it from now on */
        on_trial = false;
        ESP_LOGI(TAG, "New version %s passed its trial: kept", esp_app_get_description()->version);
        lv_timer_del(t);
    } else if (up_s >= TRIAL_MAX_S) {
        ESP_LOGE(TAG, "New version failed its trial (no Wi-Fi in %d s): going back", TRIAL_MAX_S);
        on_internal_stack(mark_invalid, NULL);    /* restarts into the old one */
    }
}

#if OTA_TEST_BAD
void bad_build_task(void *arg)
{
    ESP_LOGE(TAG, "OTA_TEST_BAD: this build crashes in 20 s, on purpose");
    vTaskDelay(pdMS_TO_TICKS(20000));
    *crash_ptr = 42;                             /* as Debug > Crash: a NULL write */
}
#endif

/* --- Crash reports (core dumps) --------------------------------------------------
 * When the board panics, ESP-IDF saves a snapshot of every task to the
 * "coredump" partition before rebooting. At the next start we read a short
 * summary and show it on screen; "idf.py coredump-info" gives the full story.  */
char last_crash[96];

static const char *cause_text(uint32_t cause)
{
    switch (cause) {                        /* Xtensa CPU exception codes */
    case 0:  return "IllegalInstruction";
    case 6:  return "IntegerDivideByZero";
    case 9:  return "LoadStoreAlignment";
    case 28: return "LoadProhibited (bad read)";
    case 29: return "StoreProhibited (bad write)";
    default: return "CPU exception";
    }
}

void crash_report_check(void)
{
    if (esp_core_dump_image_check() != ESP_OK) {
        ESP_LOGI(TAG, "No crash report in flash");
        return;
    }
    esp_core_dump_summary_t *s = calloc(1, sizeof(*s));
    if (s && esp_core_dump_get_summary(s) == ESP_OK) {
        snprintf(last_crash, sizeof(last_crash), "Last crash: '%s' %s", s->exc_task, cause_text(s->ex_info.exc_cause));
        esp_core_dump_image_erase();               /* noted (the log and /health): not again next time */
        ESP_LOGW(TAG, "%s at PC 0x%08" PRIx32 ". Full details: idf.py coredump-info", last_crash, s->exc_pc);
    } else {
        ESP_LOGW(TAG, "A crash report exists but could not be read");
    }
    free(s);
}

/* --- Wi-Fi setup from a phone (1.0, ticket 19) -----------------------------------
 * No Wi-Fi saved (or asked for again, below): the radar makes its own
 * network and explains, in big words, how someone with a phone sets it up.
 * Written for a visitor, not for its owner.                                */
bool setup_mode;

void setup_panel_show(void)
{
    lv_obj_t *p = full_screen_layer(lv_layer_top());
    lv_obj_set_style_bg_color(p, lv_color_hex(0x0b1220), 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_add_flag(p, LV_OBJ_FLAG_CLICKABLE);              /* nothing underneath reacts */
    char join[96];
    snprintf(join, sizeof(join), "WIFI:T:WPA;S:%s;P:%s;;", portal_ssid(), portal_password());
    lv_obj_t *card = plain(p, 20, 100, 280, 280);           /* a white margin: cameras need it */
    lv_obj_set_style_bg_color(card, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 8, 0);
    lv_obj_t *qr = lv_qrcode_create(card, 250, lv_color_black(), lv_color_white());
    lv_qrcode_update(qr, join, strlen(join));
    lv_obj_center(qr);
    lv_obj_t *h = text_at(p, 20, 16, 760, FONT_40, lv_color_white());
    lv_label_set_text(h, "I need the Wi-Fi");
    lv_obj_t *t = text_at(p, 330, 90, 450, FONT_BIG, lv_color_white());
    lv_label_set_text_fmt(t, "Please ask someone with a phone:\n\n"
                             "1. Point the phone's camera at the code, or join the Wi-Fi \"%s\" "
                             "(password %s)\n\n"
                             "2. Choose the home Wi-Fi and type its password\n\n"
                             "3. Press Save. The radar starts again by itself.",
                          portal_ssid(), portal_password());
}

/* --- No internet (gift) ---------------------------------------------------------------
 * After a minute without Wi-Fi, a calm amber strip says so across the bottom
 * of the windows: the radar keeps trying by itself. After 10 minutes it
 * also offers "Wi-Fi setup", for when the router or its password has
 * changed. A hold of 3 seconds, not a tap, so it can't happen by accident;
 * and the old Wi-Fi is kept: if nobody finishes the setup in 15 minutes,
 * the radar goes back to trying it.                                       */
#define OFFLINE_SHOW_S  60
#define OFFLINE_HELP_S  600
#define HOLD_MS         3000
static lv_obj_t *offline_box, *offline_text, *offline_btn, *offline_hint;
static int64_t offline_since_us;
static int64_t press_us;
static bool fired;
static char wifi_words[48] = "";

void offline_wifi_text(const char *t) { strlcpy(wifi_words, t, sizeof(wifi_words)); }

static void hold_cb(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_PRESSED) { press_us = esp_timer_get_time(); fired = false; }
    else if (c == LV_EVENT_PRESSING && !fired && esp_timer_get_time() - press_us >= HOLD_MS * 1000LL) {
        fired = true;
        set_text(offline_hint, "Starting Wi-Fi setup...");
        ESP_LOGW(TAG, "Wi-Fi setup asked for on the screen");
        wifi_setup_again();
    } else if (c == LV_EVENT_RELEASED && !fired) {
        set_text(offline_hint, "Keep a finger on it for 3 seconds");
    }
}

void offline_build(void)
{
    offline_box = plain(lv_scr_act(), 0, 372, WIN_W, 108);
    lv_obj_set_style_bg_color(offline_box, lv_palette_darken(LV_PALETTE_AMBER, 4), 0);
    lv_obj_set_style_bg_opa(offline_box, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(offline_box, 14, 0);
    offline_text = text_at(offline_box, 16, 10, 370, FONT_BIG, lv_color_white());
    offline_btn = big_button(offline_box, "Wi-Fi setup", FONT_BIG, lv_color_hex(0x37474f), 220, 64, NULL, NULL);
    lv_obj_add_event_cb(offline_btn, hold_cb, LV_EVENT_ALL, NULL);
    lv_obj_set_pos(offline_btn, WIN_W - 236, 8);
    offline_hint = text_at(offline_box, WIN_W - 260, 76, 260, FONT_SMALL, lv_color_white());
    lv_obj_set_style_text_align(offline_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(offline_hint, "Hold for 3 seconds");
    lv_obj_add_flag(offline_box, LV_OBJ_FLAG_HIDDEN);
}

void offline_timer_cb(lv_timer_t *t)
{
    bool online = net_events && (xEventGroupGetBits(net_events) & NET_ONLINE);
    int64_t now = esp_timer_get_time();
    if (online || setup_mode) {
        offline_since_us = 0;
        if (!lv_obj_has_flag(offline_box, LV_OBJ_FLAG_HIDDEN)) lv_obj_add_flag(offline_box, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    if (offline_since_us == 0) offline_since_us = now;
    int64_t s = (now - offline_since_us) / 1000000;
    if (s < OFFLINE_SHOW_S) return;
    char buf[120];
    snprintf(buf, sizeof(buf), "No internet for %d min.\nTrying again by itself.", (int)(s / 60));
    set_text(offline_text, buf);
    bool help = s >= OFFLINE_HELP_S;
    if (help == lv_obj_has_flag(offline_btn, LV_OBJ_FLAG_HIDDEN)) {
        if (help) { lv_obj_clear_flag(offline_btn, LV_OBJ_FLAG_HIDDEN); lv_obj_clear_flag(offline_hint, LV_OBJ_FLAG_HIDDEN); }
        else { lv_obj_add_flag(offline_btn, LV_OBJ_FLAG_HIDDEN); lv_obj_add_flag(offline_hint, LV_OBJ_FLAG_HIDDEN); }
    }
    if (lv_obj_has_flag(offline_box, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_clear_flag(offline_box, LV_OBJ_FLAG_HIDDEN);
        ESP_LOGW(TAG, "No internet for a minute (%s)", wifi_words);
    }
}

/* --- The board's vitals (version 1.0) -----------------------------------------------
 * Every 10 s the screen task writes down how the board is doing (vitals.c)
 * and hands it to healthweb.c, which serves it as /health.json and shows it at
 * /health. One sample an hour is kept for 48 hours, so after a long run the
 * page answers "is anything leaking, did anything stop?" at a glance.     */
#define VITALS_BUF (6 * 1024)          /* 48 hours of samples: about 4 KB */
typedef struct {
    vitals_hist_t ring;                /* the last 48 hours, as they come     */
    vitals_sample_t ordered[VITALS_HOURS];   /* ... oldest first, for the JSON */
} vitals_mem_t;
static vitals_mem_t *vitals_mem;       /* in PSRAM, with the buffer */
static char *vitals_buf;
static uint32_t vitals_next_min;       /* when the next hourly sample is due */

static void vitals_sample(vitals_sample_t *s, uint32_t up_min)
{
    *s = (vitals_sample_t){
        .up_min = up_min,
        .ram_kb = heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024,
        .ram_low_kb = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024,
        .ram_big_kb = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024,
        .psram_kb = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024,
        .psram_low_kb = heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM) / 1024,
    };
    wifi_ap_record_t ap;
    bool online = net_events && (xEventGroupGetBits(net_events) & NET_ONLINE);
    if (online && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) s->rssi = ap.rssi;
}

void vitals_timer_cb(lv_timer_t *t)
{
    if (vitals_mem == NULL) {
        vitals_mem = heap_caps_calloc(1, sizeof(*vitals_mem), MALLOC_CAP_SPIRAM);
        vitals_buf = heap_caps_malloc(VITALS_BUF, MALLOC_CAP_SPIRAM);
        if (vitals_mem == NULL || vitals_buf == NULL) { ESP_LOGW(TAG, "Vitals: no memory"); return; }
    }
    uint32_t up_s = (uint32_t)(esp_timer_get_time() / 1000000);
    vitals_t v = {
        .version = esp_app_get_description()->version,
        .up_s = up_s, .starts = boot_count, .last_restart = health_last_restart(),
        .wifi_drops = wifi_drops, .place = "EGBB",
    };
    vitals_sample(&v.now, up_s / 60);
    if (v.now.up_min >= vitals_next_min) {                   /* on the hour since the start */
        vitals_hist_add(&vitals_mem->ring, &v.now);
        vitals_next_min = v.now.up_min / 60 * 60 + 60;
        ESP_LOGI(TAG, "Vitals, hour %" PRIu32 ": RAM %u KB free, lowest %u KB, largest block %u KB; PSRAM %u KB; Wi-Fi %d dBm, %" PRIu32 " drops",
                 v.now.up_min / 60, v.now.ram_kb, v.now.ram_low_kb, v.now.ram_big_kb, v.now.psram_kb, v.now.rssi, wifi_drops);
    }
    v.n_hist = vitals_hist_get(&vitals_mem->ring, vitals_mem->ordered);
    v.hist = vitals_mem->ordered;
    status_vitals(&v);                                       /* each feed (ui_planes.c) */
    size_t len = vitals_json(vitals_buf, VITALS_BUF, &v);
    if (len) healthweb_publish(vitals_buf, len);
    else ESP_LOGW(TAG, "Vitals didn't fit in %d bytes", VITALS_BUF);
}
