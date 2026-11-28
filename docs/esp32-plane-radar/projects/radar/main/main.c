/*
 * ESP32 Plane Radar · Ticket 03 (GJA-1010), stage 3: brightness remembered across power cuts (NVS).
 * Starts from Waveshare's 4.3B LVGL v8 demo (tag skeleton-v0). Only main.c
 * changes; Waveshare's display code in ../components is untouched.
 * Original demo: SPDX-FileCopyrightText 2023-2024 Espressif Systems, CC0-1.0.
 */
#include <assert.h>
#include <inttypes.h>

#include "driver/i2c.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_lv_adapter.h"
#include "lvgl.h"
#include "waveshare_rgb_lcd_port.h"

#if !LV_FONT_MONTSERRAT_48
#error "Font Montserrat 48 is off. Add CONFIG_LV_FONT_MONTSERRAT_48=y to sdkconfig.defaults, delete the sdkconfig file, then build again (Lesson 03, step 1)."
#endif

static const char *TAG = "radar";

/* --- Backlight -------------------------------------------------------------
 * On this board the backlight is a plain on/off switch: pin EXIO2 of the CH422G
 * IO-expander chip, reached over I2C (address 0x38 sets its output pins).
 * 0x1E = EXIO1..EXIO4 high (backlight on). 0x1A = the same with EXIO2 low (off).
 * Values match Waveshare's waveshare_rgb_lcd_backlight_on().                  */
#define CH422G_OUTPUT_ADDR  0x38
#define CH422G_BL_ON        0x1E
#define CH422G_BL_OFF       0x1A

static void backlight_set(bool on)
{
    uint8_t v = on ? CH422G_BL_ON : CH422G_BL_OFF;
    esp_err_t err = i2c_master_write_to_device(I2C_MASTER_NUM, CH422G_OUTPUT_ADDR, &v, 1,
                                               pdMS_TO_TICKS(I2C_MASTER_TIMEOUT_MS));
    ESP_LOGI(TAG, "Backlight %s (%s)", on ? "on" : "off", esp_err_to_name(err));
}

/* --- Brightness, done in software -------------------------------------------
 * The light cannot dim, so we lay a see-through black sheet over the whole
 * picture on LVGL's "top layer". It is not clickable, so touches pass through. */
static lv_obj_t *dim_sheet;     /* the black sheet                       */
static lv_obj_t *pct_label;     /* shows "70%"                           */
static lv_obj_t *wake_catcher;  /* full-screen tap target while screen off */
static uint8_t brightness = 100; /* 20..100 percent                       */

static void apply_brightness(uint8_t pct)
{
    brightness = pct;
    lv_obj_set_style_bg_opa(dim_sheet, (lv_opa_t)((100 - pct) * 255 / 100), 0);
    lv_label_set_text_fmt(pct_label, "%u%%", pct);
}

/* --- Remembering settings: NVS ---------------------------------------------
 * NVS (non-volatile storage) is a small key/value store in flash, in the "nvs"
 * partition you saw in the boot log. Values survive power cuts and reflashing.
 * Namespace "radar" holds our keys: "bright" (u8) and "boots" (u32).          */
#define NVS_NS "radar"
static uint32_t boot_count;

static void settings_load(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());   /* partition full or old format: start fresh */
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    nvs_handle_t h;
    ESP_ERROR_CHECK(nvs_open(NVS_NS, NVS_READWRITE, &h));
    uint8_t b = 100;
    if (nvs_get_u8(h, "bright", &b) == ESP_OK && b >= 20 && b <= 100) {
        brightness = b;                          /* key missing on first boot: keep 100 */
    }
    nvs_get_u32(h, "boots", &boot_count);       /* missing on first boot: stays 0 */
    boot_count++;
    nvs_set_u32(h, "boots", boot_count);
    ESP_ERROR_CHECK(nvs_commit(h));             /* nothing is saved until commit */
    nvs_close(h);
    ESP_LOGI(TAG, "Boot #%" PRIu32 ", saved brightness %u%%", boot_count, brightness);
}

static void settings_save_brightness(uint8_t pct)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "bright", pct);
    esp_err_t err = nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "Saved brightness %u%% (%s)", pct, esp_err_to_name(err));
}

/* Save once, when the finger lifts, not on every tiny slider movement:
 * flash wears out after many writes, so we write only what we need.  */
static void slider_released_cb(lv_event_t *e)
{
    settings_save_brightness(brightness);
}

static void slider_changed_cb(lv_event_t *e)
{
    lv_obj_t *slider = lv_event_get_target(e);
    apply_brightness((uint8_t)lv_slider_get_value(slider));
}

static void wake_cb(lv_event_t *e)
{
    lv_obj_add_flag(wake_catcher, LV_OBJ_FLAG_HIDDEN);
    backlight_set(true);
}

static void screen_off_cb(lv_event_t *e)
{
    backlight_set(false);
    lv_obj_clear_flag(wake_catcher, LV_OBJ_FLAG_HIDDEN);   /* next tap anywhere wakes it */
}

/* A plain full-screen object with no border, padding or rounded corners. */
static lv_obj_t *full_screen_layer(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(o, lv_color_black(), 0);
    return o;
}

/* Build the screen. Runs once, with the LVGL lock held. */
static void build_ui(void)
{
    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    lv_obj_t *name = lv_label_create(scr);
    lv_label_set_text(name, "Gary Jones");
    lv_obj_set_style_text_font(name, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(name, lv_color_white(), 0);
    lv_obj_align(name, LV_ALIGN_CENTER, 0, -60);

    lv_obj_t *sub = lv_label_create(scr);
    lv_label_set_text(sub, "ESP32 Plane Radar");
    lv_obj_set_style_text_font(sub, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(sub, lv_palette_main(LV_PALETTE_GREEN), 0);
    lv_obj_align_to(sub, name, LV_ALIGN_OUT_BOTTOM_MID, 0, 16);

    /* Proof that memory survives power cuts: a counter that only ever goes up. */
    lv_obj_t *boots = lv_label_create(scr);
    lv_label_set_text_fmt(boots, "Boot #%" PRIu32, boot_count);
    lv_obj_set_style_text_font(boots, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(boots, lv_palette_main(LV_PALETTE_GREY), 0);
    lv_obj_align(boots, LV_ALIGN_TOP_LEFT, 24, 30);

    /* Brightness row along the bottom: label, slider, percentage. */
    lv_obj_t *bl = lv_label_create(scr);
    lv_label_set_text(bl, "Brightness");
    lv_obj_set_style_text_font(bl, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(bl, lv_color_white(), 0);
    lv_obj_align(bl, LV_ALIGN_BOTTOM_LEFT, 30, -50);

    lv_obj_t *slider = lv_slider_create(scr);
    lv_slider_set_range(slider, 20, 100);            /* never fully black */
    lv_slider_set_value(slider, brightness, LV_ANIM_OFF);
    lv_obj_set_size(slider, 380, 24);
    lv_obj_align(slider, LV_ALIGN_BOTTOM_LEFT, 190, -54);
    lv_obj_add_event_cb(slider, slider_changed_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(slider, slider_released_cb, LV_EVENT_RELEASED, NULL);

    pct_label = lv_label_create(scr);
    lv_obj_set_style_text_font(pct_label, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(pct_label, lv_color_white(), 0);
    lv_obj_align(pct_label, LV_ALIGN_BOTTOM_LEFT, 600, -50);

    /* Screen off button, top right. */
    lv_obj_t *btn = lv_btn_create(scr);
    lv_obj_set_size(btn, 200, 64);
    lv_obj_align(btn, LV_ALIGN_TOP_RIGHT, -24, 24);
    lv_obj_add_event_cb(btn, screen_off_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *btn_txt = lv_label_create(btn);
    lv_label_set_text(btn_txt, "Screen off");
    lv_obj_set_style_text_font(btn_txt, &lv_font_montserrat_24, 0);
    lv_obj_center(btn_txt);

    /* Top layer: the dimming sheet (touches pass through) ... */
    dim_sheet = full_screen_layer(lv_layer_top());
    lv_obj_clear_flag(dim_sheet, LV_OBJ_FLAG_CLICKABLE);
    /* ... and the hidden wake-up catcher (catches the first tap when dark). */
    wake_catcher = full_screen_layer(lv_layer_top());
    lv_obj_set_style_bg_opa(wake_catcher, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(wake_catcher, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(wake_catcher, wake_cb, LV_EVENT_CLICKED, NULL);

    apply_brightness(brightness);
}

void app_main(void)
{
    settings_load();   /* first: read saved settings before building the screen */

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
    ESP_LOGI(TAG, "Name screen shown, brightness %u%%", brightness);
}
