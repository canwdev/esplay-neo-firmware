#include "hal_power.h"

#include <stdlib.h>

static int sim_env_flag(const char *name) {
  const char *v = getenv(name);
  return (v && v[0] != '\0' && v[0] != '0') ? 1 : 0;
}

void hal_power_init(void) {
}

void hal_power_set_screen_off(bool screen_off) {
  (void)screen_off;
}

bool hal_power_usb_present_raw(void) {
  return sim_env_flag("LAUNCHER_SIM_BATTERY_PLUGGED") != 0;
}

bool hal_power_read_battery(hal_battery_t *out) {
  if (!out)
    return false;
  out->millivolts = 4200;
  out->percentage = 85;
  out->charging = sim_env_flag("LAUNCHER_SIM_BATTERY_CHARGING");
  out->full = sim_env_flag("LAUNCHER_SIM_BATTERY_FULL");
  out->plugged = sim_env_flag("LAUNCHER_SIM_BATTERY_PLUGGED");
  return true;
}
