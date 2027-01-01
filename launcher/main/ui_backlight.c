#include "ui_backlight.h"
#include "hal_audio.h"
#include "hal_display.h"
#include "hal_power.h"
#include "hal_settings.h"
#include "platform_log.h"
#include "lvgl.h"

static const char *TAG = "ui_backlight";

#define BACKLIGHT_TIMEOUT_DEFAULT 30000
#define BACKLIGHT_DIM_PCT 1
#define BACKLIGHT_PRE_OFF_MS 1000
#define BACKLIGHT_USB_WAKE_STABLE_MS 3000

typedef enum {
  BACKLIGHT_STATE_ON = 0,
  BACKLIGHT_STATE_SEMI_OFF_PLUGGED,
  BACKLIGHT_STATE_SEMI_OFF_PRE_OFF,
  BACKLIGHT_STATE_OFF,
} backlight_state_t;

static backlight_state_t s_state = BACKLIGHT_STATE_ON;
static uint32_t s_last_activity_ms = 0;
static uint32_t s_preoff_start_ms = 0;
static uint8_t s_preoff_last_pct = 0;
static uint8_t s_restore_brightness = 70;
static int32_t s_timeout_ms = BACKLIGHT_TIMEOUT_DEFAULT;
static bool s_keep_on_charging = true;
static bool s_plugged_cached = false;
static uint32_t s_plugged_check_ms = 0;
static uint32_t s_usb_raw_since_ms = 0;

static uint8_t backlight_dim_pct(void) {
  return (s_restore_brightness < BACKLIGHT_DIM_PCT)
             ? s_restore_brightness
             : BACKLIGHT_DIM_PCT;
}

void ui_backlight_init(void) {
  int32_t saved_bl = 70;
  if (hal_settings_load(SettingBacklight, &saved_bl) == 0) {
    if (saved_bl < 1) saved_bl = 1;
    if (saved_bl > 100) saved_bl = 100;
    s_restore_brightness = (uint8_t)saved_bl;
  }

  int32_t saved_timeout = 30; // default 30s
  if (hal_settings_load(SettingBacklightTimeout, &saved_timeout) == 0) {
      s_timeout_ms = saved_timeout * 1000;
  } else {
      s_timeout_ms = BACKLIGHT_TIMEOUT_DEFAULT;
  }

  int32_t saved_keep = 1;
  if (hal_settings_load(SettingKeepScreenOnCharging, &saved_keep) == 0)
    s_keep_on_charging = saved_keep != 0;
  else
    s_keep_on_charging = true;

  s_state = BACKLIGHT_STATE_ON;
  s_last_activity_ms = lv_tick_get();
  hal_display_set_brightness(s_restore_brightness);
}

void ui_backlight_set_brightness_cache(uint8_t pct) {
  if (pct < 1)
    pct = 1;
  if (pct > 100)
    pct = 100;
  s_restore_brightness = pct;
}


void ui_backlight_set_on(bool on) {
  if (on) {
    if (s_state != BACKLIGHT_STATE_ON) {
      bool was_off = (s_state == BACKLIGHT_STATE_OFF);
      s_state = BACKLIGHT_STATE_ON;
      s_usb_raw_since_ms = 0;
      hal_audio_set_screen_off(false);
      if (was_off)
        hal_display_set_power(true);
      hal_display_set_brightness(s_restore_brightness);
      if (was_off) {
        lv_obj_t *scr = lv_screen_active();
        if (scr)
          lv_obj_invalidate(scr);
      }
      platform_log(PLATFORM_LOG_INFO, TAG, "Backlight ON (%d%%)",
                   (int)s_restore_brightness);
    }
    s_last_activity_ms = lv_tick_get();
    return;
  }

  if (s_state != BACKLIGHT_STATE_OFF) {
    s_state = BACKLIGHT_STATE_OFF;
    s_usb_raw_since_ms = 0;
    hal_display_set_brightness(0);
    hal_display_set_power(false);
    hal_audio_set_screen_off(true);
    platform_log(PLATFORM_LOG_INFO, TAG, "Backlight OFF (auto-timeout)");
  }
  s_last_activity_ms = lv_tick_get();
}

bool ui_backlight_is_on(void) {
  return s_state == BACKLIGHT_STATE_ON;
}

bool ui_backlight_is_semi_off(void) {
  return s_state == BACKLIGHT_STATE_SEMI_OFF_PLUGGED ||
         s_state == BACKLIGHT_STATE_SEMI_OFF_PRE_OFF;
}

bool ui_backlight_is_off(void) {
  return s_state == BACKLIGHT_STATE_OFF;
}

void ui_backlight_refresh_timeout(void) {
  /* Only refresh an already-lit screen. Waking from OFF/semi-off must go
   * through the explicit wake path so noisy input cannot light the panel. */
  if (s_state == BACKLIGHT_STATE_ON)
    s_last_activity_ms = lv_tick_get();
}

static bool backlight_plugged(void) {
  uint32_t now = lv_tick_get();
  if (s_plugged_check_ms == 0 ||
      (uint32_t)(now - s_plugged_check_ms) >= 1000u) {
    s_plugged_check_ms = now ? now : 1;
    hal_battery_t bat = {0};
    s_plugged_cached = hal_power_read_battery(&bat) && bat.plugged;
  }
  return s_plugged_cached;
}

static void backlight_enter_dim_plugged(void) {
  s_state = BACKLIGHT_STATE_SEMI_OFF_PLUGGED;
  uint8_t dim_pct = backlight_dim_pct();
  hal_display_set_brightness(dim_pct);
  platform_log(PLATFORM_LOG_INFO, TAG,
               "Backlight semi-off (%d%%, plugged, key wakes)",
               (int)dim_pct);
}

static void backlight_enter_pre_off(void) {
  s_state = BACKLIGHT_STATE_SEMI_OFF_PRE_OFF;
  s_preoff_start_ms = lv_tick_get();
  s_preoff_last_pct = s_restore_brightness;
  platform_log(PLATFORM_LOG_INFO, TAG,
               "Backlight semi-off pre-off (%d%% -> %d%% in %d ms)",
               (int)s_restore_brightness, (int)backlight_dim_pct(),
               (int)BACKLIGHT_PRE_OFF_MS);
}

static void backlight_process_pre_off(void) {
  if (s_keep_on_charging && backlight_plugged()) {
    backlight_enter_dim_plugged();
    return;
  }

  uint32_t elapsed = lv_tick_elaps(s_preoff_start_ms);
  if (elapsed >= BACKLIGHT_PRE_OFF_MS) {
    ui_backlight_set_on(false);
    return;
  }

  uint8_t from = s_restore_brightness;
  uint8_t target = backlight_dim_pct();
  uint8_t pct = from;
  if (from > target) {
    uint32_t span = (uint32_t)(from - target);
    uint32_t drop = (span * elapsed) / BACKLIGHT_PRE_OFF_MS;
    pct = (uint8_t)(from - drop);
    if (pct < target)
      pct = target;
  }
  if (pct != s_preoff_last_pct) {
    s_preoff_last_pct = pct;
    hal_display_set_brightness(pct);
  }
}

void ui_backlight_process(void) {
  bool plugged = backlight_plugged();
  uint32_t now = lv_tick_get();

  if (s_state == BACKLIGHT_STATE_OFF) {
    /* Sample the raw VBUS pin on every dark poll (50ms) and require it to stay
     * continuously high. Sparse debounced charger samples can latch a noisy
     * VBUS glitch as "plugged" for several seconds and falsely wake the panel. */
    bool raw_usb = hal_power_usb_present_raw();
    if (raw_usb) {
      if (s_usb_raw_since_ms == 0)
        s_usb_raw_since_ms = now ? now : 1;
    } else {
      s_usb_raw_since_ms = 0;
    }
    bool usb_stable = raw_usb && s_usb_raw_since_ms != 0 &&
                      lv_tick_elaps(s_usb_raw_since_ms) >=
                          BACKLIGHT_USB_WAKE_STABLE_MS;
    if (s_keep_on_charging && usb_stable) {
      platform_log(PLATFORM_LOG_INFO, TAG,
                   "Backlight wake: continuous USB present for %d ms",
                   (int)lv_tick_elaps(s_usb_raw_since_ms));
      ui_backlight_set_on(true);
    }
    return;
  }

  s_usb_raw_since_ms = 0;

  if (s_state == BACKLIGHT_STATE_SEMI_OFF_PLUGGED) {
    if (!(s_keep_on_charging && plugged))
      ui_backlight_set_on(false);
    return;
  }

  if (s_state == BACKLIGHT_STATE_SEMI_OFF_PRE_OFF) {
    backlight_process_pre_off();
    return;
  }

  if (s_timeout_ms <= 0)
    return;

  if (lv_tick_elaps(s_last_activity_ms) > (uint32_t)s_timeout_ms) {
    if (s_keep_on_charging && plugged)
      backlight_enter_dim_plugged();
    else
      backlight_enter_pre_off();
  }
}

void ui_backlight_toggle(void) {
    ui_backlight_set_on(s_state != BACKLIGHT_STATE_ON);
}

void ui_backlight_set_timeout(int32_t seconds) {
    s_timeout_ms = seconds * 1000;
    s_last_activity_ms = lv_tick_get();
    platform_log(PLATFORM_LOG_INFO, TAG, "Timeout updated: %ld ms",
                 (long)s_timeout_ms);
}

void ui_backlight_set_keep_on_charging(bool enabled) {
  s_keep_on_charging = enabled;
  s_plugged_check_ms = 0;
  s_usb_raw_since_ms = 0;
  s_last_activity_ms = lv_tick_get();
}
