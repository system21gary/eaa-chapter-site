/*
 * Mom's Radar · internal_stack.c: see internal_stack.h.
 */
#include "internal_stack.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define STACK_BYTES 4096                   /* esp_ota_end checks the image: SHA-256 and all */

typedef struct {
    void (*fn)(void *arg);
    void *arg;
    SemaphoreHandle_t done;
} job_t;

static void job_task(void *p)
{
    job_t *j = p;
    j->fn(j->arg);
    xSemaphoreGive(j->done);
    vTaskDelete(NULL);
}

esp_err_t on_internal_stack(void (*fn)(void *arg), void *arg)
{
    job_t j = { .fn = fn, .arg = arg, .done = xSemaphoreCreateBinary() };
    if (!j.done) return ESP_ERR_NO_MEM;
    /* xTaskCreate takes the stack from internal RAM (unlike ...WithCaps). */
    if (xTaskCreate(job_task, "intstack", STACK_BYTES, &j, uxTaskPriorityGet(NULL), NULL) != pdPASS) {
        vSemaphoreDelete(j.done);
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(j.done, portMAX_DELAY);
    vSemaphoreDelete(j.done);
    return ESP_OK;
}
