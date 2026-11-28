/*
 * ESP32 Plane Radar · Ticket 03 (GJA-1010), stage 1: your name on screen.
 * Starts from Waveshare's 4.3B LVGL v8 demo (tag skeleton-v0). Only main.c
 * changes; Waveshare's display code in ../components is untouched.
 * Original demo: SPDX-FileCopyrightText 2023-2024 Espressif Systems, CC0-1.0.
 */
#include <assert.h>

#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "lvgl.h"
#include "waveshare_rgb_lcd_port.h"

#if !LV_FONT_MONTSERRAT_48
#error "Font Montserrat 48 is off. Add CONFIG_LV_FONT_MONTSERRAT_48=y to sdkconfig.defaults, delete the sdkconfig file, then build again (Lesson 03, step 1)."
#endif

static const char *TAG = "radar";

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
}

void app_main(void)
{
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
    ESP_LOGI(TAG, "Name screen shown");
}
