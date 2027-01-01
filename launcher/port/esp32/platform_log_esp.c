#include "platform_log.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define SD_LOG_PATH "/sd/launcher.log"
#define SD_LOG_MAX_BYTES (512u * 1024u)
#define SD_LOG_QUEUE_LENGTH 24
#define SD_LOG_LINE_MAX 512
#define SD_LOG_TASK_STACK 4096

typedef struct {
  bool stop;
  size_t len;
  char line[SD_LOG_LINE_MAX];
} sd_log_record_t;

static QueueHandle_t s_sd_log_queue;
static SemaphoreHandle_t s_sd_log_stop_ack;
static TaskHandle_t s_sd_log_task;
static volatile bool s_sd_log_enabled;
static bool s_log_hook_installed;
static vprintf_like_t s_previous_vprintf;

static bool sd_log_prepare_file(void) {
  FILE *file = fopen(SD_LOG_PATH, "a+");
  if (!file)
    return false;

  bool ok = fseek(file, 0, SEEK_END) == 0;
  long size = ok ? ftell(file) : -1;
  if (size < 0)
    ok = false;
  if (fclose(file) != 0)
    ok = false;
  if (!ok)
    return false;

  if ((unsigned long)size >= SD_LOG_MAX_BYTES) {
    file = fopen(SD_LOG_PATH, "w");
    if (!file)
      return false;
    ok = fclose(file) == 0;
  }
  return ok;
}

static FILE *sd_log_open_append(void) {
  FILE *file = fopen(SD_LOG_PATH, "a");
  if (!file)
    return NULL;
  if (fseek(file, 0, SEEK_END) != 0) {
    fclose(file);
    return NULL;
  }
  long size = ftell(file);
  if (size < 0) {
    fclose(file);
    return NULL;
  }
  if ((unsigned long)size >= SD_LOG_MAX_BYTES) {
    fclose(file);
    file = fopen(SD_LOG_PATH, "w");
  }
  return file;
}

static void sd_log_writer_task(void *arg) {
  (void)arg;
  FILE *file = NULL;
  sd_log_record_t record;

  for (;;) {
    if (xQueueReceive(s_sd_log_queue, &record, portMAX_DELAY) != pdTRUE)
      continue;
    if (record.stop) {
      if (file) {
        fflush(file);
        fclose(file);
        file = NULL;
      }
      if (s_sd_log_stop_ack)
        xSemaphoreGive(s_sd_log_stop_ack);
      continue;
    }

    if (!file)
      file = sd_log_open_append();
    if (!file)
      continue;

    long position = ftell(file);
    if (position < 0) {
      fclose(file);
      file = NULL;
      continue;
    }
    if ((unsigned long)position + record.len > SD_LOG_MAX_BYTES) {
      fclose(file);
      file = fopen(SD_LOG_PATH, "w");
      if (!file)
        continue;
    }

    if (record.len > 0 && fwrite(record.line, 1, record.len, file) != record.len) {
      fclose(file);
      file = NULL;
      continue;
    }
    /* fflush() only drains the stdio buffer into FatFs; f_sync() via fsync()
     * is required to update the directory entry (file size) on the SD card. */
    if (fflush(file) != 0 || fsync(fileno(file)) != 0) {
      fclose(file);
      file = NULL;
    }
  }
}

static bool sd_log_start_worker(void) {
  if (!s_sd_log_queue) {
    s_sd_log_queue = xQueueCreate(SD_LOG_QUEUE_LENGTH, sizeof(sd_log_record_t));
    if (!s_sd_log_queue)
      return false;
    s_sd_log_stop_ack = xSemaphoreCreateBinary();
    if (!s_sd_log_stop_ack) {
      vQueueDelete(s_sd_log_queue);
      s_sd_log_queue = NULL;
      return false;
    }
  }
  if (!s_sd_log_task &&
      xTaskCreate(sd_log_writer_task, "sd_log", SD_LOG_TASK_STACK, NULL, 3,
                  &s_sd_log_task) != pdPASS) {
    vQueueDelete(s_sd_log_queue);
    vSemaphoreDelete(s_sd_log_stop_ack);
    s_sd_log_queue = NULL;
    s_sd_log_stop_ack = NULL;
    return false;
  }
  return true;
}

static int sd_log_vprintf(const char *fmt, va_list args) {
  va_list console_args;
  va_copy(console_args, args);
  int result = s_previous_vprintf
                   ? s_previous_vprintf(fmt, console_args)
                   : vprintf(fmt, console_args);
  va_end(console_args);

  if (!s_sd_log_enabled || !s_sd_log_queue || xPortInIsrContext())
    return result;

  sd_log_record_t record = {0};
  va_list file_args;
  va_copy(file_args, args);
  int n = vsnprintf(record.line, sizeof(record.line), fmt, file_args);
  va_end(file_args);
  if (n <= 0)
    return result;
  record.len = ((size_t)n < sizeof(record.line)) ? (size_t)n
                                                  : sizeof(record.line) - 1;
  (void)xQueueSend(s_sd_log_queue, &record, 0);
  return result;
}

bool platform_log_set_sd_enabled(bool enabled) {
  if (enabled && s_sd_log_enabled)
    return true;

  if (!enabled) {
    s_sd_log_enabled = false;
    if (s_sd_log_queue && s_sd_log_task) {
      sd_log_record_t stop = {.stop = true};
      (void)xSemaphoreTake(s_sd_log_stop_ack, 0);
      if (xQueueSend(s_sd_log_queue, &stop, portMAX_DELAY) == pdTRUE)
        (void)xSemaphoreTake(s_sd_log_stop_ack, portMAX_DELAY);
    }
    return true;
  }

  if (!sd_log_prepare_file() || !sd_log_start_worker())
    return false;

  if (!s_log_hook_installed) {
    s_previous_vprintf = esp_log_set_vprintf(sd_log_vprintf);
    s_log_hook_installed = true;
  }
  s_sd_log_enabled = true;
  return true;
}

void platform_log(int level, const char *tag, const char *fmt, ...) {
  esp_log_level_t esp_level = ESP_LOG_INFO;
  if (level <= PLATFORM_LOG_ERROR)
    esp_level = ESP_LOG_ERROR;
  else if (level == PLATFORM_LOG_WARN)
    esp_level = ESP_LOG_WARN;
  else if (level == PLATFORM_LOG_INFO)
    esp_level = ESP_LOG_INFO;
  else
    esp_level = ESP_LOG_DEBUG;

  if (esp_level > esp_log_level_get(tag ? tag : ""))
    return;

  char buf[384];
  buf[0] = '\0';

  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt ? fmt : "", ap);
  va_end(ap);

  size_t len = (n > 0) ? (size_t)n : 0;
  if (len >= sizeof(buf))
    len = sizeof(buf) - 1;
  if (len == 0) {
    buf[0] = '\n';
    buf[1] = '\0';
  } else if (buf[len - 1] != '\n') {
    if (len + 1 < sizeof(buf)) {
      buf[len] = '\n';
      buf[len + 1] = '\0';
    } else {
      buf[sizeof(buf) - 2] = '\n';
      buf[sizeof(buf) - 1] = '\0';
    }
  }

  esp_log_write(esp_level, tag ? tag : "", "%s", buf);
}
