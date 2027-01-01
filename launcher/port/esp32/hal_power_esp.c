#include "hal_power.h"

#include "power.h"

void hal_power_init(void) {
  battery_level_init();
}

void hal_power_set_screen_off(bool screen_off) {
  battery_monitor_screen_off_set(screen_off);
}

bool hal_power_usb_present_raw(void) {
  return usb_present_raw();
}

bool hal_power_read_battery(hal_battery_t *out) {
  if (!out)
    return false;

  battery_state s = {0};
  battery_level_read(&s);

  out->millivolts = s.millivolts;
  out->percentage = s.percentage;
  out->charging = (s.state == CHARGING) ? 1 : 0;
  out->full = (s.state == FULL_CHARGED) ? 1 : 0;
  out->plugged = s.usb_present ? 1 : 0;
  return true;
}
