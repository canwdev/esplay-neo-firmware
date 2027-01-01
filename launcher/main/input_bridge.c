#include "input_bridge.h"
#include "file_manager.h"
#include "hal_input.h"
#include "preview.h"
#include "preview_audio.h"
#include "ui_app.h"
#include "ui_home.h"
#include "ui_screen_test.h"
#include "ui_settings.h"
#include "ui_backlight.h"
#include "platform_log.h"
#include <string.h>

static input_gamepad_state s_last;
static input_gamepad_state s_sample;
static bool s_last_valid;
static bool s_sample_valid;
static bool s_block_enter_until_a_release;
static bool s_swallow_until_all_released;
static bool s_wake_candidate_active;
static uint32_t s_wake_candidate_mask;
static uint32_t s_wake_candidate_start_ms;
static uint32_t s_last_dark_idle_log_ms;

#define INPUT_POLL_MS_ACTIVE 10
#define INPUT_POLL_MS_SEMI_OFF 50
#define INPUT_POLL_MS_OFF 50
#define INPUT_WAKE_CONFIRM_MS 50
#define INPUT_WAKE_IDLE_LOG_INTERVAL_MS 30000

void input_bridge_block_enter_until_release(void) {
  s_block_enter_until_a_release = true;
}

static bool input_edge(const input_gamepad_state *cur, int idx) {
  return cur->values[idx] == 1 &&
         (!s_last_valid || s_last.values[idx] == 0);
}

static bool input_any_pressed(const input_gamepad_state *gp) {
  for (int i = 0; i < GAMEPAD_INPUT_MAX; i++) {
    if (gp->values[i] == 1)
      return true;
  }
  return false;
}

static uint32_t input_pressed_mask(const input_gamepad_state *gp) {
  uint32_t mask = 0;
  for (int i = 0; i < GAMEPAD_INPUT_MAX; i++) {
    if (gp->values[i] == 1)
      mask |= (1u << i);
  }
  return mask;
}

static uint32_t input_pressed_edge_mask(const input_gamepad_state *gp) {
  uint32_t mask = 0;
  for (int i = 0; i < GAMEPAD_INPUT_MAX; i++) {
    if (input_edge(gp, i))
      mask |= (1u << i);
  }
  return mask;
}

static void input_bridge_sync_poll_period(void) {
  uint32_t period = ui_backlight_is_off()
                        ? INPUT_POLL_MS_OFF
                        : (ui_backlight_is_semi_off()
                               ? INPUT_POLL_MS_SEMI_OFF
                               : INPUT_POLL_MS_ACTIVE);
  hal_input_set_poll_period_ms(period);
}

static void input_poll_once(void) {
  input_bridge_sync_poll_period();

  input_gamepad_state gp;
  hal_input_poll();
  hal_input_read(&gp);
  s_sample = gp;
  s_sample_valid = true;

  bool any_pressed = input_any_pressed(&gp);

  /* Handle global backlight logic. */
  uint32_t pressed_mask = input_pressed_mask(&gp);
  uint32_t edge_mask = input_pressed_edge_mask(&gp);

  if (!ui_backlight_is_on()) {
    /* Hardware input is already debounced. Confirm only the initiating key
     * for one more poll interval; other keys changing must not cancel wake. */
    if (!any_pressed) {
      if (s_wake_candidate_active)
        platform_log(PLATFORM_LOG_WARN, "input_wake",
                     "candidate cancelled: released mask=0x%08lx",
                     (unsigned long)s_wake_candidate_mask);
      s_wake_candidate_active = false;
      uint32_t now = lv_tick_get();
      if (s_last_dark_idle_log_ms == 0 ||
          lv_tick_elaps(s_last_dark_idle_log_ms) >=
              INPUT_WAKE_IDLE_LOG_INTERVAL_MS) {
        s_last_dark_idle_log_ms = now ? now : 1;
        platform_log(PLATFORM_LOG_INFO, "input_wake",
                     "dark poll idle screen=%s period=%u ms",
                     ui_backlight_is_off() ? "off" : "dim",
                     (unsigned)(ui_backlight_is_off() ? INPUT_POLL_MS_OFF
                                                     : INPUT_POLL_MS_SEMI_OFF));
      }
    } else if (!s_wake_candidate_active && edge_mask != 0) {
      s_wake_candidate_active = true;
      s_wake_candidate_mask = edge_mask;
      s_wake_candidate_start_ms = lv_tick_get();
      platform_log(PLATFORM_LOG_INFO, "input_wake",
                   "candidate start mask=0x%08lx screen=%s",
                   (unsigned long)edge_mask,
                   ui_backlight_is_off() ? "off" : "dim");
    } else if (s_wake_candidate_active &&
               (pressed_mask & s_wake_candidate_mask) == 0) {
      platform_log(PLATFORM_LOG_WARN, "input_wake",
                   "candidate changed mask=0x%08lx now=0x%08lx",
                   (unsigned long)s_wake_candidate_mask,
                   (unsigned long)pressed_mask);
      s_wake_candidate_active = false;
      if (edge_mask != 0) {
        s_wake_candidate_active = true;
        s_wake_candidate_mask = edge_mask;
        s_wake_candidate_start_ms = lv_tick_get();
        platform_log(PLATFORM_LOG_INFO, "input_wake",
                     "candidate restart mask=0x%08lx",
                     (unsigned long)edge_mask);
      }
    }

    if (s_wake_candidate_active &&
        (pressed_mask & s_wake_candidate_mask) != 0 &&
        lv_tick_elaps(s_wake_candidate_start_ms) >= INPUT_WAKE_CONFIRM_MS) {
      platform_log(PLATFORM_LOG_INFO, "input_wake",
                   "wake accepted mask=0x%08lx held_ms=%lu screen=%s",
                   (unsigned long)s_wake_candidate_mask,
                   (unsigned long)lv_tick_elaps(s_wake_candidate_start_ms),
                   ui_backlight_is_off() ? "off" : "dim");
      ui_backlight_set_on(true);
      s_swallow_until_all_released = true;
      s_wake_candidate_active = false;
      s_last = gp;
      s_last_valid = true;
      ui_backlight_process();
      input_bridge_sync_poll_period();
      return;
    }

    if (any_pressed) {
      ui_backlight_process();
      input_bridge_sync_poll_period();
      if (preview_is_active())
        preview_on_timer();
      else
        preview_audio_session_poll();
      s_last = gp;
      s_last_valid = true;
      return;
    }

    ui_backlight_process();
    input_bridge_sync_poll_period();
    if (preview_is_active())
      preview_on_timer();
    else
      preview_audio_session_poll();
    s_last = gp;
    s_last_valid = true;
    return;
  }

  if (any_pressed)
    ui_backlight_refresh_timeout();
  ui_backlight_process();
  input_bridge_sync_poll_period();
  preview_audio_session_poll();

  bool edge[GAMEPAD_INPUT_MAX];
  for (int i = 0; i < GAMEPAD_INPUT_MAX; i++)
    edge[i] = input_edge(&gp, i);

  if (preview_is_active()) {
    bool handled = preview_on_key(&gp, edge);
    if (!handled && edge[GAMEPAD_INPUT_B])
      fm_handle_back();
    preview_on_timer();
    s_last = gp;
    s_last_valid = true;
    return;
  }

  if (g_ui.current_page == PAGE_HOME) {
    bool handled = false;
    if (edge[GAMEPAD_INPUT_L])
      handled = preview_audio_session_switch_track(-1);
    else if (edge[GAMEPAD_INPUT_R])
      handled = preview_audio_session_switch_track(1);
    if (handled) {
      s_last = gp;
      s_last_valid = true;
      return;
    }
  }

  if (edge[GAMEPAD_INPUT_B]) {
    if (g_ui.current_page == PAGE_FILES)
      fm_handle_back();
    else if (g_ui.current_page == PAGE_SETTINGS)
      ui_settings_handle_back();
    else if (g_ui.current_page == PAGE_SCREEN_TEST)
      ui_screen_test_close();
  }

  if (g_ui.current_page == PAGE_SCREEN_TEST) {
    ui_screen_test_on_key(edge[GAMEPAD_INPUT_LEFT], edge[GAMEPAD_INPUT_RIGHT]);
  }

  if (g_ui.current_page == PAGE_FILES && edge[GAMEPAD_INPUT_MENU])
    fm_handle_menu_on_focus();

  if (ui_settings_uses_direct_nav()) {
    if (edge[GAMEPAD_INPUT_UP])
      ui_settings_on_nav_key(LV_KEY_UP);
    else if (edge[GAMEPAD_INPUT_DOWN])
      ui_settings_on_nav_key(LV_KEY_DOWN);
    else if (edge[GAMEPAD_INPUT_LEFT])
      ui_settings_on_nav_key(LV_KEY_LEFT);
    else if (edge[GAMEPAD_INPUT_RIGHT])
      ui_settings_on_nav_key(LV_KEY_RIGHT);
    else
      ui_settings_on_nav_hold_tick(gp.values[GAMEPAD_INPUT_UP] == 1,
                                   gp.values[GAMEPAD_INPUT_DOWN] == 1,
                                   gp.values[GAMEPAD_INPUT_LEFT] == 1,
                                   gp.values[GAMEPAD_INPUT_RIGHT] == 1);
    if (edge[GAMEPAD_INPUT_A])
      ui_settings_on_nav_key(LV_KEY_ENTER);
  } else if (fm_uses_direct_nav()) {
    if (edge[GAMEPAD_INPUT_UP])
      fm_on_nav_key(LV_KEY_UP);
    else if (edge[GAMEPAD_INPUT_DOWN])
      fm_on_nav_key(LV_KEY_DOWN);
    else if (edge[GAMEPAD_INPUT_LEFT])
      fm_on_nav_key(LV_KEY_LEFT);
    else if (edge[GAMEPAD_INPUT_RIGHT])
      fm_on_nav_key(LV_KEY_RIGHT);
    else
      fm_on_nav_hold_tick(gp.values[GAMEPAD_INPUT_UP] == 1,
                          gp.values[GAMEPAD_INPUT_DOWN] == 1,
                          gp.values[GAMEPAD_INPUT_LEFT] == 1,
                          gp.values[GAMEPAD_INPUT_RIGHT] == 1);
    if (edge[GAMEPAD_INPUT_A])
      fm_on_nav_key(LV_KEY_ENTER);
  }

  s_last = gp;
  s_last_valid = true;
}

void input_bridge_init(void) {
  s_last_valid = false;
  s_sample_valid = false;
  memset(&s_sample, 0, sizeof(s_sample));
  s_swallow_until_all_released = false;
  s_wake_candidate_active = false;
  s_wake_candidate_mask = 0;
  s_wake_candidate_start_ms = 0;
  s_last_dark_idle_log_ms = 0;
  input_bridge_sync_poll_period();
}

void input_bridge_lvgl_read(lv_indev_t *indev, lv_indev_data_t *data) {
  (void)indev;
  if (!ui_backlight_is_on()) {
    data->state = LV_INDEV_STATE_RELEASED;
    return;
  }

  input_gamepad_state gamepad_state = s_sample;
  if (!s_sample_valid)
    memset(&gamepad_state, 0, sizeof(gamepad_state));

  data->state = LV_INDEV_STATE_RELEASED;

  if (s_swallow_until_all_released) {
    if (!input_any_pressed(&gamepad_state))
      s_swallow_until_all_released = false;
    return;
  }

  if (s_block_enter_until_a_release) {
    if (gamepad_state.values[GAMEPAD_INPUT_A] == 0)
      s_block_enter_until_a_release = false;
    else
      return;
  }

  if (preview_is_active())
    return;

  if (ui_screen_test_is_active())
    return;

  if (ui_settings_uses_direct_nav())
    return;

  if (fm_uses_direct_nav())
    return;

  if (gamepad_state.values[GAMEPAD_INPUT_UP] == 1) {
    data->state = LV_INDEV_STATE_PRESSED;
    data->key = LV_KEY_UP;
  } else if (gamepad_state.values[GAMEPAD_INPUT_DOWN] == 1) {
    data->state = LV_INDEV_STATE_PRESSED;
    data->key = LV_KEY_DOWN;
  } else if (gamepad_state.values[GAMEPAD_INPUT_LEFT] == 1) {
    data->state = LV_INDEV_STATE_PRESSED;
    data->key = LV_KEY_LEFT;
  } else if (gamepad_state.values[GAMEPAD_INPUT_RIGHT] == 1) {
    data->state = LV_INDEV_STATE_PRESSED;
    data->key = LV_KEY_RIGHT;
  } else if (gamepad_state.values[GAMEPAD_INPUT_A] == 1) {
    data->state = LV_INDEV_STATE_PRESSED;
    data->key = LV_KEY_ENTER;
  }
}

void input_bridge_poll(void) { input_poll_once(); }
