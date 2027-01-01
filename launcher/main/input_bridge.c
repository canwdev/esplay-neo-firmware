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
#include <string.h>

static input_gamepad_state s_last;
static input_gamepad_state s_sample;
static bool s_last_valid;
static bool s_sample_valid;
static bool s_block_enter_until_a_release;
static bool s_swallow_until_all_released;
static bool s_wake_candidate_active;
static input_gamepad_state s_wake_candidate_gp;

#define INPUT_POLL_MS_ACTIVE 10
#define INPUT_POLL_MS_SEMI_OFF 50
#define INPUT_POLL_MS_OFF 120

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

static bool input_same_pressed(const input_gamepad_state *a,
                               const input_gamepad_state *b) {
  for (int i = 0; i < GAMEPAD_INPUT_MAX; i++) {
    if ((a->values[i] != 0) != (b->values[i] != 0))
      return false;
  }
  return true;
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
  bool any_edge = false;
  for (int i = 0; i < GAMEPAD_INPUT_MAX; i++) {
    if (input_edge(&gp, i)) {
      any_edge = true;
      break;
    }
  }

  if (!ui_backlight_is_on()) {
    bool woke = false;
    if (s_wake_candidate_active) {
      /* Require the key to stay pressed across two poll ticks so a short
       * electrical/I2C glitch cannot wake the backlight by itself. */
      if (any_pressed && input_same_pressed(&gp, &s_wake_candidate_gp))
        woke = true;
      s_wake_candidate_active = false;
    }

    if (!woke && any_edge) {
      s_wake_candidate_active = true;
      s_wake_candidate_gp = gp;
      s_last = gp;
      s_last_valid = true;
      ui_backlight_process();
      input_bridge_sync_poll_period();
      return;
    }

    if (woke) {
      ui_backlight_set_on(true);
      s_swallow_until_all_released = true;
      /* Swallow the wake-up key press. */
      s_last = gp;
      s_last_valid = true;
      ui_backlight_process();
      input_bridge_sync_poll_period();
      return;
    }

    if (any_pressed || s_wake_candidate_active) {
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
  memset(&s_wake_candidate_gp, 0, sizeof(s_wake_candidate_gp));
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
