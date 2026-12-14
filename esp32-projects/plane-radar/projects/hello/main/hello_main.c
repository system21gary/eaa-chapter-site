/*
 * ESP32 Plane Radar · Lesson 01 (GJA-1008)
 * First program for the Waveshare ESP32-S3-Touch-LCD-4.3B.
 * Prints a greeting and chip facts to the monitor, counts down, then restarts.
 * The screen stays dark: this program never touches it.
 *
 * Based on ESP-IDF's get-started/hello_world example (CC0-1.0).
 * change hello greeting to "Hello Handsome!" (CC0-1.0).
 */
#include <inttypes.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"c
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_system.h"

static const char *TAG = "hello";

void app_main(void)
{
    ESP_LOGI(TAG, "Hello Handsome!");

    /* Chip facts: proves we are really talking to the ESP32-S3. */
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint32_t flash_size = 0;
    esp_flash_get_size(NULL, &flash_size);
    ESP_LOGI(TAG, "Chip: %s, %d CPU core(s), Wi-Fi%s%s",
             CONFIG_IDF_TARGET, chip.cores,
             (chip.features & CHIP_FEATURE_BT) ? "/BT" : "",
             (chip.features & CHIP_FEATURE_BLE) ? "/BLE" : "");
    ESP_LOGI(TAG, "Flash: %" PRIu32 " MB", flash_size / (1024 * 1024));
    ESP_LOGI(TAG, "Free heap: %" PRIu32 " bytes", esp_get_minimum_free_heap_size());

    /* Count down politely: vTaskDelay lets other tasks run while we wait. */
    for (int i = 10; i > 0; i--) {
        ESP_LOGI(TAG, "Restarting in %d seconds...", i);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    ESP_LOGW(TAG, "Restarting now. Exit the monitor with Ctrl+]");
    esp_restart();
}
