#pragma once

#include <stdbool.h>

typedef struct {
  int millivolts;
  int percentage;
  int charging; /* 1 while actively charging */
  int full;     /* 1 when charger reports charge complete */
  int plugged;  /* 1 when USB power is present (debounced) */
} hal_battery_t;

void hal_power_init(void);
bool hal_power_read_battery(hal_battery_t *out);
/** Read the raw USB VBUS-detect pin (no debounce). */
bool hal_power_usb_present_raw(void);
void hal_power_set_screen_off(bool screen_off);
