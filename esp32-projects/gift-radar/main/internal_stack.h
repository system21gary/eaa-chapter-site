/*
 * Mom's Radar · internal_stack.h: run a function on a stack in internal RAM.
 *
 * Most of our tasks (the web server, LVGL, gary, forecast) keep their
 * stacks in PSRAM to save internal RAM. That is fine for ordinary flash
 * reads and writes (NVS, OTA writes) because the code itself runs from
 * PSRAM here (CONFIG_SPIRAM_XIP_FROM_PSRAM). But mapping flash into memory
 * (esp_partition_mmap) freezes the caches, and ESP-IDF then insists the
 * stack is in internal RAM: from a PSRAM stack it stops with
 *   assert failed: esp_cache_freeze_caches_disable_interrupts
 *   (s_task_stack_is_sane_when_cache_frozen())
 * The OTA functions that read the "which app boots" data (otadata) map it:
 * esp_ota_begin, esp_ota_end, esp_ota_set_boot_partition,
 * esp_ota_get_state_partition, esp_ota_get_last_invalid_partition,
 * esp_ota_mark_app_valid_cancel_rollback and the like. Call those through
 * on_internal_stack() from any task whose stack may be in PSRAM.
 */
#pragma once
#include "esp_err.h"

/* Runs fn(arg) on a short-lived task with a 4 KB stack in internal RAM and
 * waits for it to finish. ESP_ERR_NO_MEM if that task can't be made
 * (fn was not run). Not from an interrupt.                              */
esp_err_t on_internal_stack(void (*fn)(void *arg), void *arg);
