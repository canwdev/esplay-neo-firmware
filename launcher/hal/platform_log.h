#pragma once

#include <stdbool.h>

enum {
  PLATFORM_LOG_ERROR = 0,
  PLATFORM_LOG_WARN,
  PLATFORM_LOG_INFO,
  PLATFORM_LOG_DEBUG,
};

void platform_log(int level, const char *tag, const char *fmt, ...);

/** Enable or disable writing platform/ESP logs to the SD log file. */
bool platform_log_set_sd_enabled(bool enabled);
