/*
 * ESP32 Plane Radar, version 1.0: the start. app_main() loads the
 * settings, starts the screen and Wi-Fi, then the data tasks (adsb.c,
 * ogn.c, routes.c, weather.c). Also here: Wi-Fi, reconnecting, the name
 * on the network, and the one queue other tasks use to reach the screen.
 *
 * The screen is in ui_*.c, one file per part, sharing ui.h:
 *   ui.c            builds the screen, the tabs
 *   ui_widgets.c    panes, text, buttons, list rows (the look)
 *   ui_settings.c   saved settings (NVS), brightness, the clock, night mode,
 *                   the Settings panel and the settings page's values
 *   ui_radar.c      the radar: rings, sweep, runways, aircraft, trails
 *   ui_flights.c    the Flights tab, the detail pane and the full page
 *   ui_movements.c  the Movements tab
 *   ui_wx.c         the Wx tab, the chip, the wind arrow, the runway in use
 *   ui_picker.c     choosing the airport
 *   ui_status.c     live data in, the banner when something's wrong
 *   ui_system.c     memory, updates on trial, crash reports, Wi-Fi setup,
 *                   the board's vitals for /health (vitals.c)
 *   ui_mirror.c     the picture as JSON for the web mirror
 *
 * Built over lessons 01-25 (Jira epic GJA-1007), from Waveshare's 4.3B
 * LVGL v8 demo (tag skeleton-v0); Waveshare's display code in
 * ../components is untouched.
 * Original demo: SPDX-FileCopyrightText 2023-2024 Espressif Systems, CC0-1.0.
 */
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "esp_task_wdt.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/task.h"
#include "esp_lv_adapter.h"
#include "ui.h"
#include "health.h"
#include "mirror.h"
#include "routes.h"
#include "ogn.h"
#include "portal.h"
#include "mdns.h"
#include "waveshare_rgb_lcd_port.h"

static const char *TAG = "radar";

#if !LV_FONT_MONTSERRAT_48
#error "Font Montserrat 48 is off. Add CONFIG_LV_FONT_MONTSERRAT_48=y to sdkconfig.defaults, delete the sdkconfig file, then build again (Lesson 03, step 1)."
#endif

/* --- Online or not --------------------------------------------------------------
 * An event group is a set of on/off flags tasks can wait on. NET_ONLINE is
 * set when Wi-Fi has an IP address and cleared when it drops; the adsb.fi
 * task sleeps until it is set.                                              */
EventGroupHandle_t net_events;

/* --- Wi-Fi ------------------------------------------------------------------
 * Network name and password come from the project settings
 * (SDK Configuration Editor > Plane Radar). They are saved in sdkconfig,
 * which Git ignores, so your password never reaches GitHub.                  */
lv_obj_t *wifi_label;    /* "Wi-Fi: connecting..." or "IP 192.168.1.23" */
char wifi_ssid[33], wifi_pass[64];               /* ticket 19: from NVS, not the code */

/* --- One queue into the screen ----------------------------------------------
 * Golden rule: only the LVGL task touches the screen. Other tasks (the Wi-Fi
 * event task, our counter task) put small messages in a queue instead. An LVGL
 * timer, running inside the LVGL task, empties the queue ten times a second.  */

QueueHandle_t ui_queue;
lv_obj_t *uptime_label;
lv_obj_t *mem_label;
TaskHandle_t uptime_handle;   /* kept so the memory report can ask about its stack */
uint32_t wifi_drops;          /* 1.0: working connections lost since the start (/health) */

/* Post Wi-Fi news. Safe from any task: it only copies a message into the queue. */
static void wifi_show(const char *text, lv_color_t color, bool big)
{
    ui_msg_t m = { .kind = MSG_WIFI, .color = color, .big = big };
    strlcpy(m.text, text, sizeof(m.text));
    if (xQueueSend(ui_queue, &m, 0) != pdTRUE) {
        ESP_LOGW(TAG, "UI queue full, dropped: %s", text);
    }
}

/* A second, independent task: counts seconds and posts them. It never waits
 * for the screen, and the screen never waits for it.                        */
/* Ticket 20: the uptime task is also the watchdogs' heartbeat. The task
 * watchdog watches it (10 s), and once a second it checks that the
 * network tasks are still beating (health.c).                        */
static void uptime_task(void *arg)
{
    uint32_t seconds = 0;
    esp_task_wdt_add(NULL);                  /* watched: if this loop stops, restart */
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));     /* sleep politely; other tasks run */
        esp_task_wdt_reset();                /* "still here" */
        health_check();                      /* and the network tasks? */
        ui_msg_t m = { .kind = MSG_UPTIME, .seconds = ++seconds };
        xQueueSend(ui_queue, &m, 0);         /* 0 = never block if full        */
    }
}

/* Ticket 20: the screen's own watchdog entry. The LVGL task can't be added
 * to the task watchdog directly (the adapter owns it), so it is a "user":
 * this LVGL timer feeds it once a second. If the screen task hangs, the
 * timer stops, and 10 s later the board restarts instead of freezing.  */
static esp_task_wdt_user_handle_t screen_wdt;
void screen_wdt_cb(lv_timer_t *t)
{
    if (screen_wdt == NULL) esp_task_wdt_add_user("screen", &screen_wdt);   /* first time: join */
    else esp_task_wdt_reset_user(screen_wdt);
}

void ui_queue_timer_cb(lv_timer_t *t)
{
    ui_msg_t m;
    while (xQueueReceive(ui_queue, &m, 0) == pdTRUE) {
        if (m.kind == MSG_SETUP) {                 /* ticket 19: no Wi-Fi saved */
            setup_panel_show();
            continue;
        }
        if (m.kind == MSG_CONFIG) {                /* ticket 19: the settings page */
            config_apply();
            continue;
        }
        if (m.kind == MSG_UPTIME) {
            lv_label_set_text_fmt(uptime_label, "Uptime %" PRIu32 " s", m.seconds);
        } else if (m.kind == MSG_MEM) {
            lv_label_set_text_fmt(mem_label, "RAM %" PRIu32 " KB  PSRAM %" PRIu32 " KB", m.ram_kb, m.psram_kb);
        } else {
            lv_label_set_text(wifi_label, m.text);
            lv_obj_set_style_text_color(wifi_label, m.color, 0);
            lv_obj_set_style_text_font(wifi_label, m.big ? &lv_font_montserrat_48 : &lv_font_montserrat_24, 0);
        }
    }
}

/* --- Reconnecting politely ---------------------------------------------------
 * After a drop we wait 1 s, then 2, 4, 8, 16, then 30 s between tries, so a
 * router reboot does not get hammered. A one-shot esp_timer does the waiting:
 * the event handler must never sleep, or every other event queues up.       */
static esp_timer_handle_t retry_timer;
static uint32_t retry_count;

static void retry_timer_cb(void *arg)
{
    ESP_LOGI(TAG, "Wi-Fi retry #%" PRIu32, retry_count);
    esp_wifi_connect();
}

static uint32_t backoff_seconds(uint32_t attempt)
{
    uint32_t s = 1u << (attempt < 5 ? attempt : 5);   /* 1, 2, 4, 8, 16, 32 */
    return s > 30 ? 30 : s;
}

/* Turn the most common disconnect codes into words. */
static const char *reason_text(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_NO_AP_FOUND:             return "network not found";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:       return "wrong password?";
    case WIFI_REASON_BEACON_TIMEOUT:          return "signal lost";
    case WIFI_REASON_ASSOC_LEAVE:             return "disconnected";
    case WIFI_REASON_CONNECTION_FAIL:         return "connection failed";
    default:                                  return "see log";
    }
}

/* --- A name on the network (ticket 19, stage 3) -----------------------------------
 * mDNS ("multicast DNS") lets phones and PCs on the same Wi-Fi find the radar
 * as planeradar.local, with no router settings: they ask the whole network
 * "who is planeradar.local?" and the radar answers with its address.
 * Announcing "_http._tcp" also lists it in network browsers.
 * Version 1.0: the same name goes to the router when it hands out the address
 * (DHCP), so its list of devices says "planeradar", not "espressif"; that is
 * also where to give it a fixed address for a TV's bookmark. A second radar
 * on the same network needs another name: change RADAR_HOSTNAME.          */
#define RADAR_HOSTNAME "planeradar"

static void mdns_announce(void)
{
    static bool started;
    if (started) return;                               /* Wi-Fi came back: already running */
    if (mdns_init() != ESP_OK) { ESP_LOGW(TAG, "mDNS didn't start: use the IP address"); return; }
    started = true;
    mdns_hostname_set(RADAR_HOSTNAME);
    mdns_instance_name_set("Plane Radar");
    mdns_service_add("Plane Radar settings", "_http", "_tcp", 80, NULL, 0);
    ESP_LOGI(TAG, "Settings page also at http://%s.local/", RADAR_HOSTNAME);
}

/* ESP-IDF calls this for every Wi-Fi and IP event: our "event loop" callback. */

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (setup_mode) return;                                /* setup: the portal is in charge */
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        ESP_LOGI(TAG, "Wi-Fi started, connecting to \"%s\"", wifi_ssid);
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        ESP_LOGI(TAG, "Wi-Fi joined, waiting for an IP address");
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        if (xEventGroupGetBits(net_events) & NET_ONLINE) wifi_drops++;   /* was working: a drop */
        xEventGroupClearBits(net_events, NET_ONLINE);      /* adsb.fi task: pause */
        uint32_t wait = backoff_seconds(retry_count++);
        char text[48];
        snprintf(text, sizeof(text), "Wi-Fi: %s, retry in %" PRIu32 " s", reason_text(d->reason), wait);
        ESP_LOGW(TAG, "Wi-Fi disconnected (reason %d: %s), retry #%" PRIu32 " in %" PRIu32 " s",
                 d->reason, reason_text(d->reason), retry_count, wait);
        wifi_show(text, lv_palette_main(LV_PALETTE_AMBER), false);
        esp_timer_stop(retry_timer);                       /* harmless if not running */
        esp_timer_start_once(retry_timer, (uint64_t)wait * 1000000);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        char text[48];
        snprintf(text, sizeof(text), "Page: " RADAR_HOSTNAME ".local or " IPSTR, IP2STR(&e->ip_info.ip));
        ESP_LOGI(TAG, "Online: %s (after %" PRIu32 " retries)", text, retry_count);
        retry_count = 0;                                   /* next drop starts at 1 s again */
        xEventGroupSetBits(net_events, NET_ONLINE);        /* adsb.fi task: go */
        wifi_show(text, lv_palette_main(LV_PALETTE_GREY), false);   /* the clock is the star now */
        static const char *zone_names[ZONE_COUNT], *site_names[SITE_COUNT];
        for (size_t i = 0; i < ZONE_COUNT; i++) zone_names[i] = ZONES[i].label;
        for (size_t i = 0; i < SITE_COUNT; i++) site_names[i] = SITES[i].label;
        const webconfig_t web = { .get = config_get, .set = config_set,
                                  .zone_names = zone_names, .zones = ZONE_COUNT,
                                  .ranges = RANGES_NM, .nranges = RANGE_COUNT,
                                  .site_names = site_names, .sites = SITE_COUNT,
                                  .find = find_place };
        webconfig_start(&web);                             /* ticket 19: once; later calls do nothing */
        mdns_announce();                                   /* stage 3: http://planeradar.local */
        mirror_start();                                    /* ticket 21: /data.json on the same server */
    }
}

static void wifi_start(void)
{
    /* Ticket 19: the Wi-Fi comes from NVS. The very first time, a Wi-Fi
     * built in the old way (sdkconfig.secrets, lesson 04) is copied over, so
     * nothing needs setting up again; after that, the code's copy is unused. */
    bool have = wifi_creds_load(wifi_ssid, sizeof(wifi_ssid), wifi_pass, sizeof(wifi_pass));
    if (!have && !wifi_creds_ever_saved() && strlen(CONFIG_RADAR_WIFI_SSID) > 0) {
        strlcpy(wifi_ssid, CONFIG_RADAR_WIFI_SSID, sizeof(wifi_ssid));
        strlcpy(wifi_pass, CONFIG_RADAR_WIFI_PASSWORD, sizeof(wifi_pass));
        wifi_creds_save(wifi_ssid, wifi_pass);
        have = true;
    }
    setup_mode = !have;
    const esp_timer_create_args_t targs = { .callback = retry_timer_cb, .name = "wifi_retry" };
    ESP_ERROR_CHECK(esp_timer_create(&targs, &retry_timer));

    ESP_ERROR_CHECK(esp_netif_init());                 /* the TCP/IP stack        */

    /* Network time (SNTP): ask pool.ntp.org as soon as Wi-Fi is up, then
     * re-check every hour. Until the first answer the clock shows dashes.  */
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    sntp.sync_cb = time_synced_cb;
    ESP_ERROR_CHECK(esp_netif_sntp_init(&sntp));
    ESP_ERROR_CHECK(esp_event_loop_create_default());  /* where events are posted */
    esp_netif_t *sta = esp_netif_create_default_wifi_sta();   /* "station" = a client */
    esp_netif_set_hostname(sta, RADAR_HOSTNAME);       /* 1.0: the router lists it by name too */

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                        wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                        wifi_event_handler, NULL, NULL));

    if (setup_mode) {                                  /* nothing saved: set up from a phone */
        portal_start();
        ui_msg_t m = { .kind = MSG_SETUP };
        xQueueSend(ui_queue, &m, 0);
        wifi_show("Wi-Fi: setup mode", lv_palette_main(LV_PALETTE_AMBER), false);
        return;
    }

    wifi_config_t wc = { 0 };
    strlcpy((char *)wc.sta.ssid, wifi_ssid, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, wifi_pass, sizeof(wc.sta.password));
    wc.sta.threshold.authmode = strlen(wifi_pass) ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;            /* also works with WPA3 routers */

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());                 /* -> WIFI_EVENT_STA_START */
    wifi_show("Wi-Fi: connecting...", lv_palette_main(LV_PALETTE_GREY), false);
}

void app_main(void)
{
    /* Log levels per tag: Wi-Fi only speaks up for warnings; our own "radar"
     * tag shows its DEBUG lines too (allowed by CONFIG_LOG_MAXIMUM_LEVEL_DEBUG). */
    esp_log_level_set("wifi", ESP_LOG_WARN);
    esp_log_level_set(TAG, ESP_LOG_DEBUG);

    settings_load();   /* first: read saved settings before building the screen */
    traffic_n = traffic_demo(traffic, TRAFFIC_MAX);  /* fake traffic until ticket 12 */
    centre = find_place(saved_centre);             /* ticket 18: where you left it ... */
    if (centre == NULL) centre = airport_find("EGBB");   /* ... or Birmingham the first time */
    watched = linked ? centre : find_place(saved_watched);   /* Movements: linked, or held elsewhere */
    if (watched == NULL) watched = centre;
    char *save = NULL;                                /* Recent: "KALB,5B2" -> buttons */
    size_t nr = 0;
    for (char *code = strtok_r(saved_recent, ",", &save); code && nr < RECENT_MAX; code = strtok_r(NULL, ",", &save)) {
        const airport_t *r = find_place(code);
        if (r && r != centre) recent[nr++] = r;
    }
    ESP_LOGI(TAG, "Airports: %u in the table", (unsigned)AIRPORT_COUNT);   /* ticket 18 */
    traffic_compute_geometry(traffic, traffic_n, centre->lat, centre->lon);   /* lat/lon -> nm, bearing */
    traffic_sort(traffic, traffic_n);                /* flying first, nearest first  */
    for (size_t i = 0; i < traffic_n; i++) {
        ESP_LOGD(TAG, "%-8s %5.1f nm bearing %03u", traffic[i].callsign, traffic[i].dist_nm, traffic[i].bearing_deg);
    }
    crash_report_check();                            /* any crash since last time? */
    ota_boot_check();                                /* ticket 20: new version on trial? one rolled back? */
    mirror_init();                                   /* ticket 21: before the screen publishes to it */
    mirror_buf = heap_caps_malloc(MIRROR_BUF, MALLOC_CAP_SPIRAM);
    wx = heap_caps_calloc(1, sizeof(weather_t), MALLOC_CAP_SPIRAM);   /* ticket 23 */
    use = heap_caps_calloc(1, sizeof(ru_result_t), MALLOC_CAP_SPIRAM);   /* ticket 24 */
    if (use) use->rwy = -1;
    const char *why = health_last_restart();         /* ticket 20: a watchdog? say so */
    if (why[0]) snprintf(last_crash, sizeof(last_crash), "Last restart: %s", why);
    apply_zone(zone_idx);                            /* saved time zone (UK first time) */
    ui_queue = xQueueCreate(16, sizeof(ui_msg_t));     /* room for 16 messages */
    adsb_queue = xQueueCreate(2, sizeof(adsb_batch_t *));   /* a pointer per batch */
    net_events = xEventGroupCreate();
    assert(ui_queue != NULL);

    /* Display and touch start-up: unchanged from Waveshare's demo. */
    const esp_lv_adapter_rotation_t rotation = ESP_LV_ADAPTER_ROTATE_0;
    const esp_lv_adapter_tear_avoid_mode_t tear_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_DEFAULT_RGB;
    const uint8_t frame_buffer_count = esp_lv_adapter_get_required_frame_buffer_count(tear_mode, rotation);

    esp_lcd_panel_handle_t panel_handle = NULL;
    esp_lcd_touch_handle_t touch_handle = NULL;
    ESP_ERROR_CHECK(waveshare_esp32_s3_rgb_lcd_init(frame_buffer_count, &panel_handle, &touch_handle));
    ESP_ERROR_CHECK(waveshare_rgb_lcd_backlight_on());

    esp_lv_adapter_config_t adapter_config = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    adapter_config.task_stack_size = 12 * 1024;
    adapter_config.stack_in_psram = true;
    ESP_ERROR_CHECK(esp_lv_adapter_init(&adapter_config));

    esp_lv_adapter_display_config_t disp_config = ESP_LV_ADAPTER_DISPLAY_RGB_DEFAULT_CONFIG(
        panel_handle, NULL, EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES, rotation);
    disp_config.profile.use_psram = true;
    lv_display_t *disp = esp_lv_adapter_register_display(&disp_config);
    assert(disp != NULL);

    if (touch_handle != NULL) {
        esp_lv_adapter_touch_config_t touch_config = ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(disp, touch_handle);
        lv_indev_t *touch = esp_lv_adapter_register_touch(&touch_config);
        assert(touch != NULL);
    }
    ESP_ERROR_CHECK(esp_lv_adapter_start());

    /* Our screen. LVGL runs in its own task, so take the lock before touching it. */
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        build_ui();
        esp_lv_adapter_unlock();
    }
    ESP_LOGI(TAG, "Radar layout shown, range %u nm, brightness %u%%", RANGES_NM[range_idx], brightness);

    wifi_start();      /* after the screen exists, so we can show progress */
#if OTA_TEST_BAD
    xTaskCreate(bad_build_task, "badbuild", 2048, NULL, 5, NULL);   /* ticket 20: the rollback test */
#endif
    adsb_watch(watched);                                          /* ticket 15: arrivals/departures here */
    ogn_watch(centre);                                            /* ticket 18: gliders around the radar */
    adsb_start(net_events, NET_ONLINE, adsb_queue, adsb_where);   /* waits for Wi-Fi by itself */
    routes_start(net_events, NET_ONLINE);                         /* so does this one */
    ogn_start(net_events, NET_ONLINE);                            /* ticket 17: gliders (and the DDB) */
    weather_start(net_events, NET_ONLINE);                        /* ticket 23: METAR and TAF */
    weather_watch(centre);
    adsb_runways_at(centre);                                      /* ticket 24: the runway in use */
    adsb_set_source(source <= ADSB_SOURCE_BOTH ? source : ADSB_SOURCE_BOTH);   /* as saved */
    ogn_show_unnamed(ogn_unnamed);                   /* ticket 19: as saved */
    xTaskCreate(uptime_task, "uptime", 3072, NULL, 5, &uptime_handle);  /* name, stack bytes, priority, handle */
    xTaskCreate(memory_task, "memory", 3072, NULL, 3, NULL);
}
