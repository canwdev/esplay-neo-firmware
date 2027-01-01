#include "platform_thread.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <stdlib.h>

typedef struct {
  platform_thread_fn fn;
  void *arg;
} thread_start_t;

static void thread_trampoline(void *arg) {
  thread_start_t *start = (thread_start_t *)arg;
  platform_thread_fn fn = start->fn;
  void *fn_arg = start->arg;
  free(start);
  if (fn)
    fn(fn_arg);
  vTaskDelete(NULL);
}

bool platform_thread_start(const char *name, platform_thread_fn fn, void *arg,
                           uint32_t stack_bytes, int priority) {
  if (!fn)
    return false;
  thread_start_t *start = (thread_start_t *)malloc(sizeof(*start));
  if (!start)
    return false;
  start->fn = fn;
  start->arg = arg;
  BaseType_t ok =
      xTaskCreate(thread_trampoline, name ? name : "worker", stack_bytes,
                  start, (UBaseType_t)priority, NULL);
  if (ok != pdPASS) {
    free(start);
    return false;
  }
  return true;
}

void *platform_mutex_create(void) {
  return (void *)xSemaphoreCreateMutex();
}

void platform_mutex_lock(void *mutex) {
  if (mutex)
    xSemaphoreTake((SemaphoreHandle_t)mutex, portMAX_DELAY);
}

void platform_mutex_unlock(void *mutex) {
  if (mutex)
    xSemaphoreGive((SemaphoreHandle_t)mutex);
}

void platform_mutex_destroy(void *mutex) {
  if (mutex)
    vSemaphoreDelete((SemaphoreHandle_t)mutex);
}

void *platform_event_create(void) {
  return (void *)xSemaphoreCreateBinary();
}

void platform_event_signal(void *event) {
  if (event)
    xSemaphoreGive((SemaphoreHandle_t)event);
}

bool platform_event_wait(void *event, uint32_t timeout_ms) {
  if (!event)
    return false;
  TickType_t timeout = timeout_ms == UINT32_MAX
                          ? portMAX_DELAY
                          : pdMS_TO_TICKS(timeout_ms);
  return xSemaphoreTake((SemaphoreHandle_t)event, timeout) == pdTRUE;
}
