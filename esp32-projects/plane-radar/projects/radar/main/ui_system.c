/*
 * The board itself: the memory report, the Debug panel, updates on trial
 * (rollback), crash reports, the Wi-Fi setup panel, and the board's vitals
 * for /health (version 1.0).
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "esp_core_dump.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/task.h"
#include "ui.h"
#include "health.h"
#include "mirror.h"
#include "portal.h"

static const char *TAG = "radar";

/* --- Memory report -------------------------------------------------------------
 * Two kinds of RAM: fast internal (about 300 KB, needed by Wi-Fi and DMA) and
 * 8 MB PSRAM (screen pictures). "Lowest ever" is the number that matters: if it
 * creeps down hour after hour, something is leaking. Stack "left" is the least
 * free stack a task has ever had: near 0 means it is about to overflow.      */
static void memory_report(void)
{
    size_t ram   = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t ram_lo = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    size_t ps    = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t ps_lo = heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM);
    ESP_LOGI(TAG, "Memory: RAM %u KB free (lowest %u KB), PSRAM %u KB free (lowest %u KB)",
             (unsigned)(ram / 1024), (unsigned)(ram_lo / 1024), (unsigned)(ps / 1024), (unsigned)(ps_lo / 1024));
    ESP_LOGD(TAG, "Largest RAM block %u KB; uptime task stack left %u bytes",
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
             uptime_handle ? (unsigned)uxTaskGetStackHighWaterMark(uptime_handle) : 0u);
    ui_msg_t m = { .kind = MSG_MEM, .ram_kb = ram / 1024, .psram_kb = ps / 1024 };
    xQueueSend(ui_queue, &m, 0);
}

void memory_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(5000));          /* first report once things settle */
    for (;;) {
        memory_report();
        vTaskDelay(pdMS_TO_TICKS(30000));     /* then every 30 seconds          */
    }
}

/* --- Breaking things on purpose (Debug panel) ------------------------------------
 * Long-press your name to open it. Each "break" runs in its own small task with
 * a plain name, so the crash report points straight at it.                     */
static int *volatile crash_ptr = NULL;     /* volatile: the compiler can't "fix" it */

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
lv_obj_t *version_label;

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

void ota_trial_cb(lv_timer_t *t)          /* LVGL timer, once a second, while on trial */
{
    int64_t up_s = esp_timer_get_time() / 1000000;
    bool online = net_events && (xEventGroupGetBits(net_events) & NET_ONLINE);
    static int64_t online_since;
    if (!online) online_since = 0;
    else if (online_since == 0) online_since = up_s;
    if (online_since && up_s - online_since >= TRIAL_OK_S) {
        esp_ota_mark_app_valid_cancel_rollback();  /* the bootloader keeps it from now on */
        on_trial = false;
        ESP_LOGI(TAG, "New version %s passed its trial: kept", esp_app_get_description()->version);
        lv_label_set_text_fmt(version_label, "Version %s", esp_app_get_description()->version);
        lv_timer_del(t);
    } else if (up_s >= TRIAL_MAX_S) {
        ESP_LOGE(TAG, "New version failed its trial (no Wi-Fi in %d s): going back", TRIAL_MAX_S);
        esp_ota_mark_app_invalid_rollback_and_reboot();   /* restarts into the old one */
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

static void crasher_task(void *arg)
{
    ESP_LOGW(TAG, "Crashing on purpose in 1 s: writing to a NULL pointer");
    vTaskDelay(pdMS_TO_TICKS(1000));
    *crash_ptr = 42;                       /* address 0: the CPU refuses -> panic  */
    vTaskDelete(NULL);                     /* never reached */
}

static void hog_task(void *arg)
{
    ESP_LOGW(TAG, "Hogging core 0 for 15 s without ever sleeping...");
    int64_t end = esp_timer_get_time() + 15 * 1000000;
    while (esp_timer_get_time() < end) {
        /* No vTaskDelay: the IDLE task on core 0 never gets a turn. Ticket 20:
         * after 10 s the task watchdog restarts the board (it used to only
         * report it), and Settings says why.                              */
    }
    ESP_LOGI(TAG, "Hog finished, core 0 is free again");
    vTaskDelete(NULL);
}

lv_obj_t *debug_panel;

/* --- Crash reports (core dumps) --------------------------------------------------
 * When the board panics, ESP-IDF saves a snapshot of every task to the
 * "coredump" partition before rebooting. At the next start we read a short
 * summary and show it on screen; "idf.py coredump-info" gives the full story.  */
char last_crash[96];
lv_obj_t *crash_label;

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
        ESP_LOGW(TAG, "%s at PC 0x%08" PRIx32 ". Full details: idf.py coredump-info", last_crash, s->exc_pc);
    } else {
        ESP_LOGW(TAG, "A crash report exists but could not be read");
    }
    free(s);
}

void crash_label_tapped_cb(lv_event_t *e)   /* tap to clear the report */
{
    esp_err_t err = esp_core_dump_image_erase();
    ESP_LOGI(TAG, "Crash report cleared (%s)", esp_err_to_name(err));
    lv_obj_add_flag(crash_label, LV_OBJ_FLAG_HIDDEN);
    if (gear_btn) lv_obj_remove_local_style_prop(gear_btn, LV_STYLE_BG_COLOR, 0);  /* gear back to normal */
}

static void debug_crash_cb(lv_event_t *e) { xTaskCreate(crasher_task, "crasher", 3072, NULL, 5, NULL); }
static void debug_hang_cb(lv_event_t *e)  { xTaskCreatePinnedToCore(hog_task, "hog", 3072, NULL, 5, NULL, 0); }
static void debug_mem_cb(lv_event_t *e)   { memory_report(); }
static void debug_close_cb(lv_event_t *e) { lv_obj_add_flag(debug_panel, LV_OBJ_FLAG_HIDDEN); }

static void debug_button(lv_obj_t *parent, const char *text, lv_color_t color, lv_event_cb_t cb)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_size(btn, 520, 52);
    lv_obj_set_style_bg_color(btn, color, 0);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *t = lv_label_create(btn);
    lv_label_set_text(t, text);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_24, 0);
    lv_obj_center(t);
}

void build_debug_panel(void)
{
    debug_panel = lv_obj_create(lv_scr_act());
    lv_obj_set_size(debug_panel, 580, 360);
    lv_obj_center(debug_panel);
    lv_obj_set_style_bg_color(debug_panel, lv_color_hex(0x1b2333), 0);
    lv_obj_set_flex_flow(debug_panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(debug_panel, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *title = lv_label_create(debug_panel);
    lv_label_set_text(title, "Debug tools (watch the monitor)");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    debug_button(debug_panel, "Crash: NULL pointer",  lv_palette_main(LV_PALETTE_RED),   debug_crash_cb);
    debug_button(debug_panel, "Hang core 0 (restarts)", lv_palette_main(LV_PALETTE_AMBER), debug_hang_cb);
    debug_button(debug_panel, "Memory report now",    lv_palette_main(LV_PALETTE_BLUE),  debug_mem_cb);
    debug_button(debug_panel, "Close",                lv_palette_main(LV_PALETTE_GREY),  debug_close_cb);
    lv_obj_add_flag(debug_panel, LV_OBJ_FLAG_HIDDEN);
}

/* Runs inside the LVGL task every 100 ms (lock already held): apply messages. */
/* --- Wi-Fi setup (ticket 19) ------------------------------------------------------
 * No Wi-Fi saved: the radar makes its own network and shows how to join it,
 * with a QR code your phone's camera understands ("WIFI:T:WPA;S:...;P:...;;").
 * Shown on LVGL's top layer, above everything, until the board restarts.  */
bool setup_mode;

void setup_panel_show(void)
{
    lv_obj_t *p = lv_obj_create(lv_layer_top());
    lv_obj_set_size(p, 760, 440);
    lv_obj_center(p);
    lv_obj_set_style_bg_color(p, lv_color_hex(0x0b1220), 0);
    lv_obj_set_style_border_color(p, lv_palette_main(LV_PALETTE_GREEN), 0);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_all(p, 16, 0);                     /* stage 4: known room inside */
    char join[96];
    snprintf(join, sizeof(join), "WIFI:T:WPA;S:%s;P:%s;;", portal_ssid(), portal_password());
    /* Stage 4: the code was 280 px with its border and ran under the text.
     * Now 220 px on a 244 px white card (cameras need a white margin),
     * on the left; the text starts 30 px to the right of the card.       */
    lv_obj_t *card = lv_obj_create(p);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, 244, 244);
    lv_obj_set_style_bg_color(card, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 6, 0);
    lv_obj_align(card, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *qr = lv_qrcode_create(card, 220, lv_color_black(), lv_color_white());
    lv_qrcode_update(qr, join, strlen(join));
    lv_obj_center(qr);
    lv_obj_t *t = text(p, "", FONT_BIG, lv_color_white());
    lv_obj_set_width(t, 450);
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    lv_obj_align(t, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_label_set_text_fmt(t, "Set up Wi-Fi from your phone\n\n"
                             "1. Scan the code with the camera,\n    or join Wi-Fi \"%s\",\n    password %s\n\n"
                             "2. The setup page opens by itself\n    (or go to http://192.168.4.1)\n\n"
                             "3. Choose your Wi-Fi, type its\n    password, tap Save",
                          portal_ssid(), portal_password());
}

/* --- The board's vitals (version 1.0) -----------------------------------------------
 * Every 10 s the screen task writes down how the board is doing (vitals.c)
 * and hands it to mirror.c, which serves it as /health.json and shows it at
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
        .wifi_drops = wifi_drops, .place = centre ? centre->code : "",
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
    status_vitals(&v);                                       /* each feed (ui_status.c) */
    size_t len = vitals_json(vitals_buf, VITALS_BUF, &v);
    if (len) mirror_publish_health(vitals_buf, len);
    else ESP_LOGW(TAG, "Vitals didn't fit in %d bytes", VITALS_BUF);
}
