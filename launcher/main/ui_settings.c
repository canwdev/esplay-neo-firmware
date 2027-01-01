#include "ui_settings.h"
#include "hal_audio.h"
#include "hal_display.h"
#include "hal_power.h"
#include "hal_settings.h"
#include "hal_storage.h"
#include "hal_system.h"
#include "input_bridge.h"
#include "input_repeat.h"
#include "platform_log.h"
#include "platform_mem.h"
#include "ui_app.h"
#include "ui_backlight.h"
#include "ui_chrome.h"
#include "ui_font.h"
#include "ui_home.h"
#include "ui_screen_test.h"
#include "ui_theme.h"
#include "lvgl.h"
#include <stdio.h>
#include <string.h>

#ifdef TARGET_ESP32
#include "esp_app_desc.h"
#include "esp_system.h"
#endif

static const char *TAG = "ui_settings";

typedef enum {
  ROW_BACK = 0,
  ROW_BRIGHTNESS,
  ROW_CONTRAST,
  ROW_VOLUME,
  ROW_METADATA,
  ROW_THEME,
  ROW_BACKLIGHT_TIMEOUT,
  ROW_KEEP_ON_CHARGING,
  ROW_SD_LOGGING,
  ROW_RESTART,
  ROW_FACTORY_RESET,
  ROW_SCREEN_TEST,
  ROW_COUNT
} settings_row_t;

static const int32_t s_timeout_options[] = {0, 5, 10, 30, 60};
static const int s_timeout_options_count = sizeof(s_timeout_options) / sizeof(s_timeout_options[0]);

static lv_obj_t *s_row_btns[ROW_COUNT];
static lv_obj_t *s_row_labels[ROW_COUNT];
static lv_obj_t *s_scroll;
static settings_row_t s_focus_row = ROW_BRIGHTNESS;
static lv_coord_t s_scroll_y = 0;
static int32_t s_brightness = 70;
static int32_t s_contrast = 100;
static int32_t s_volume = 50;
static int32_t s_music_metadata = 1;
static int32_t s_theme = 0;
static int32_t s_backlight_timeout = 30;
static int32_t s_keep_on_charging = 1;
static int32_t s_sd_logging_enabled;
static bool s_factory_reset_armed;
static bool s_factory_reset_failed;
static ui_chrome_t s_chrome;
static input_repeat_state_t s_nav_repeat;

static const input_repeat_config_t s_settings_nav_repeat = {
    .initial_delay_ms = 400,
    .repeat_delay_ms = 80,
    .accel_every = 4,
    .max_scale = 4,
};

static const input_repeat_config_t s_settings_adjust_repeat = {
    .initial_delay_ms = 400,
    .repeat_delay_ms = 80,
    .accel_every = 4,
    .max_scale = 4,
};

static const input_repeat_config_t s_settings_discrete_repeat = {
    .initial_delay_ms = 400,
    .repeat_delay_ms = 80,
    .accel_every = 0,
    .max_scale = 1,
};

static void settings_save_backlight_timeout(void) {
  hal_settings_save(SettingBacklightTimeout, s_backlight_timeout);
}

static void settings_save_brightness(void) {
  hal_settings_save(SettingBacklight, s_brightness);
  ui_backlight_set_brightness_cache((uint8_t)s_brightness);
  hal_display_set_brightness((uint8_t)s_brightness);
}

static void settings_save_contrast(void) {
  hal_settings_save(SettingContrast, s_contrast);
  hal_display_set_contrast((uint8_t)s_contrast);
}

static void settings_save_volume(void) {
  hal_settings_save(SettingAudioVolume, s_volume);
  hal_audio_set_volume((uint8_t)s_volume);
}

static void settings_save_metadata(void) {
  hal_settings_save(SettingMusicMetadata, s_music_metadata);
}

static void settings_save_keep_on_charging(void) {
  hal_settings_save(SettingKeepScreenOnCharging, s_keep_on_charging);
  ui_backlight_set_keep_on_charging(s_keep_on_charging != 0);
}

static bool settings_save_sd_logging(void) {
  bool enabled = s_sd_logging_enabled != 0;
  if (!platform_log_set_sd_enabled(enabled)) {
    platform_log(PLATFORM_LOG_WARN, TAG,
                 "Could not enable SD logging; check SD card availability");
    return false;
  }
  hal_settings_save(SettingSdLogEnabled, s_sd_logging_enabled);
  if (enabled)
    platform_log(PLATFORM_LOG_INFO, TAG, "SD logging enabled");
  else
    platform_log(PLATFORM_LOG_INFO, TAG, "SD logging disabled");
  return true;
}

static void settings_save_theme(void) {
  hal_settings_save(SettingUiTheme, s_theme);
  ui_theme_set((int)s_theme);
  if (g_ui.screen)
    ui_theme_apply_screen(g_ui.screen);
}

static void settings_label_set(lv_obj_t *lbl, const char *text) {
  if (!lbl || !lv_obj_is_valid(lbl) || !text)
    return;
  const char *cur = lv_label_get_text(lbl);
  if (cur && strcmp(cur, text) == 0)
    return;
  lv_label_set_text(lbl, text);
}

static void settings_update_row_label(settings_row_t row) {
  if (row < 0 || row >= ROW_COUNT || !s_row_labels[row])
    return;
  char buf[48];
  switch (row) {
  case ROW_BRIGHTNESS:
    snprintf(buf, sizeof(buf), "Brightness: %ld%%", (long)s_brightness);
    settings_label_set(s_row_labels[row], buf);
    break;
  case ROW_CONTRAST:
    snprintf(buf, sizeof(buf), "Contrast: %ld%%", (long)s_contrast);
    settings_label_set(s_row_labels[row], buf);
    break;
  case ROW_VOLUME:
    snprintf(buf, sizeof(buf), "Volume: %ld%%", (long)s_volume);
    settings_label_set(s_row_labels[row], buf);
    break;
  case ROW_METADATA:
    settings_label_set(s_row_labels[row],
                       s_music_metadata ? "Music Metadata: On"
                                        : "Music Metadata: Off");
    break;
  case ROW_THEME:
    snprintf(buf, sizeof(buf), "Theme: %s", ui_theme_name((int)s_theme));
    settings_label_set(s_row_labels[row], buf);
    break;
  case ROW_BACKLIGHT_TIMEOUT:
    if (s_backlight_timeout == 0)
      settings_label_set(s_row_labels[row], "Screen Off: Never");
    else {
      snprintf(buf, sizeof(buf), "Screen Off: %lds",
               (long)s_backlight_timeout);
      settings_label_set(s_row_labels[row], buf);
    }
    break;
  case ROW_KEEP_ON_CHARGING:
    settings_label_set(s_row_labels[row],
                       s_keep_on_charging ? "Stay On While Plugged: On"
                                          : "Stay On While Plugged: Off");
    break;
  case ROW_SD_LOGGING:
    settings_label_set(s_row_labels[row],
                       s_sd_logging_enabled ? "SD Logging: On"
                                            : "SD Logging: Off");
    break;
  case ROW_FACTORY_RESET:
    settings_label_set(s_row_labels[row],
                       s_factory_reset_armed
                           ? "Click again to do factory reset."
                           : (s_factory_reset_failed ? "Factory reset failed"
                                                     : "Factory Reset"));
    break;
  default:
    break;
  }
}

static void settings_update_row_labels(void) {
  if (!s_row_labels[ROW_BRIGHTNESS])
    return;
  settings_update_row_label(ROW_BRIGHTNESS);
  settings_update_row_label(ROW_CONTRAST);
  settings_update_row_label(ROW_VOLUME);
  settings_update_row_label(ROW_METADATA);
  settings_update_row_label(ROW_THEME);
  settings_update_row_label(ROW_BACKLIGHT_TIMEOUT);
  settings_update_row_label(ROW_KEEP_ON_CHARGING);
  settings_update_row_label(ROW_SD_LOGGING);
  settings_update_row_label(ROW_FACTORY_RESET);
}

static lv_obj_t *settings_focused_obj(void) {
  return g_ui.input_group ? lv_group_get_focused(g_ui.input_group) : NULL;
}

static settings_row_t settings_row_from_obj(lv_obj_t *obj) {
  for (int i = 0; i < ROW_COUNT; i++) {
    if (s_row_btns[i] == obj)
      return (settings_row_t)i;
  }
  return ROW_COUNT;
}

static void settings_sync_focus_row_from_obj(lv_obj_t *obj) {
  settings_row_t row = settings_row_from_obj(obj);
  if (row != ROW_COUNT)
    s_focus_row = row;
}

static const input_repeat_config_t *settings_adjust_repeat_for_obj(lv_obj_t *obj) {
  settings_row_t row = settings_row_from_obj(obj);
  if (row == ROW_BRIGHTNESS || row == ROW_CONTRAST || row == ROW_VOLUME)
    return &s_settings_adjust_repeat;
  if (row == ROW_METADATA || row == ROW_THEME ||
      row == ROW_BACKLIGHT_TIMEOUT || row == ROW_KEEP_ON_CHARGING ||
      row == ROW_SD_LOGGING)
    return &s_settings_discrete_repeat;
  return NULL;
}

static void settings_focus_move(int delta) {
  if (!g_ui.input_group || delta == 0)
    return;
  int steps = delta > 0 ? delta : -delta;
  while (steps-- > 0) {
    if (delta > 0)
      lv_group_focus_next(g_ui.input_group);
    else
      lv_group_focus_prev(g_ui.input_group);
  }
  settings_sync_focus_row_from_obj(settings_focused_obj());
}

static void settings_adjust_timeout(int delta) {
  if (delta == 0)
    return;
  int cur_idx = -1;
  for (int i = 0; i < s_timeout_options_count; i++) {
    if (s_timeout_options[i] == s_backlight_timeout) {
      cur_idx = i;
      break;
    }
  }
  if (cur_idx < 0)
    cur_idx = 0;
  if (delta > 0)
    cur_idx = (cur_idx + 1) % s_timeout_options_count;
  else
    cur_idx = (cur_idx + s_timeout_options_count - 1) % s_timeout_options_count;
  s_backlight_timeout = s_timeout_options[cur_idx];
  settings_save_backlight_timeout();
  ui_backlight_set_timeout(s_backlight_timeout);
  settings_update_row_label(ROW_BACKLIGHT_TIMEOUT);
}

static bool settings_adjust_obj(lv_obj_t *obj, int delta, int scale) {
  settings_row_t row = settings_row_from_obj(obj);
  if (row == ROW_COUNT || delta == 0)
    return false;
  if (scale < 1)
    scale = 1;

  if (row == ROW_BRIGHTNESS) {
    s_brightness += delta * scale;
    if (s_brightness < 1)
      s_brightness = 1;
    if (s_brightness > 100)
      s_brightness = 100;
    settings_save_brightness();
    settings_update_row_label(ROW_BRIGHTNESS);
    return true;
  }
  if (row == ROW_CONTRAST) {
    s_contrast += delta * scale * 5;
    if (s_contrast < 50)
      s_contrast = 50;
    if (s_contrast > 200)
      s_contrast = 200;
    settings_save_contrast();
    settings_update_row_label(ROW_CONTRAST);
    return true;
  }
  if (row == ROW_VOLUME) {
    s_volume += delta * scale;
    if (s_volume < 0)
      s_volume = 0;
    if (s_volume > 100)
      s_volume = 100;
    settings_save_volume();
    settings_update_row_label(ROW_VOLUME);
    return true;
  }
  if (row == ROW_METADATA) {
    s_music_metadata = (delta > 0) ? 1 : 0;
    settings_save_metadata();
    settings_update_row_label(ROW_METADATA);
    return true;
  }
  if (row == ROW_THEME) {
    if (delta > 0)
      s_theme = (s_theme + 1) % UI_THEME_COUNT;
    else
      s_theme = (s_theme + UI_THEME_COUNT - 1) % UI_THEME_COUNT;
    settings_save_theme();
    settings_update_row_label(ROW_THEME);
    return true;
  }
  if (row == ROW_BACKLIGHT_TIMEOUT) {
    settings_adjust_timeout(delta);
    return true;
  }
  if (row == ROW_KEEP_ON_CHARGING) {
    s_keep_on_charging = (delta > 0) ? 1 : 0;
    settings_save_keep_on_charging();
    settings_update_row_label(ROW_KEEP_ON_CHARGING);
    return true;
  }
  if (row == ROW_SD_LOGGING) {
    int32_t previous = s_sd_logging_enabled;
    s_sd_logging_enabled = (delta > 0) ? 1 : 0;
    if (!settings_save_sd_logging())
      s_sd_logging_enabled = previous;
    settings_update_row_label(ROW_SD_LOGGING);
    return true;
  }
  return false;
}

static void settings_factory_reset_activate(void) {
  if (!s_factory_reset_armed) {
    s_factory_reset_armed = true;
    s_factory_reset_failed = false;
    platform_log(PLATFORM_LOG_INFO, TAG,
                 "Factory reset armed; select again to confirm");
    settings_update_row_label(ROW_FACTORY_RESET);
    return;
  }

  s_factory_reset_armed = false;
  platform_log(PLATFORM_LOG_WARN, TAG, "Factory reset confirmed");
  if (hal_settings_factory_reset() == 0) {
    hal_system_reboot();
    return;
  }

  s_factory_reset_failed = true;
  platform_log(PLATFORM_LOG_ERROR, TAG, "Factory reset failed");
  settings_update_row_label(ROW_FACTORY_RESET);
}

static bool settings_activate_obj(lv_obj_t *obj) {
  settings_row_t row = settings_row_from_obj(obj);
  if (row == ROW_BACK) {
    input_bridge_block_enter_until_release();
    ui_home_create();
    return true;
  }
  if (row == ROW_METADATA) {
    s_music_metadata = !s_music_metadata;
    settings_save_metadata();
    settings_update_row_label(ROW_METADATA);
    return true;
  }
  if (row == ROW_KEEP_ON_CHARGING) {
    s_keep_on_charging = !s_keep_on_charging;
    settings_save_keep_on_charging();
    settings_update_row_label(ROW_KEEP_ON_CHARGING);
    return true;
  }
  if (row == ROW_SD_LOGGING) {
    int32_t previous = s_sd_logging_enabled;
    s_sd_logging_enabled = !s_sd_logging_enabled;
    if (!settings_save_sd_logging())
      s_sd_logging_enabled = previous;
    settings_update_row_label(ROW_SD_LOGGING);
    return true;
  }
  if (row == ROW_RESTART) {
    hal_system_reboot();
    return true;
  }
  if (row == ROW_FACTORY_RESET) {
    settings_factory_reset_activate();
    return true;
  }
  if (row == ROW_SCREEN_TEST) {
    s_focus_row = ROW_SCREEN_TEST;
    if (s_scroll)
      s_scroll_y = lv_obj_get_scroll_y(s_scroll);
    ui_screen_test_open();
    return true;
  }
  return false;
}

#define SETTINGS_ROW_H 24
#define SETTINGS_ICON_W 20

static lv_obj_t *settings_add_row(lv_obj_t *parent, settings_row_t row,
                                  const char *symbol, const char *text) {
  lv_obj_t *btn = lv_btn_create(parent);
  lv_obj_remove_style_all(btn);
  ui_theme_style_list_btn(btn);
  lv_obj_set_width(btn, LV_PCT(100));
  lv_obj_set_height(btn, SETTINGS_ROW_H);
  lv_obj_add_flag(btn, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
  lv_obj_remove_flag(btn, LV_OBJ_FLAG_STATE_TRICKLE);
  lv_obj_set_style_pad_top(btn, 0, 0);
  lv_obj_set_style_pad_bottom(btn, 0, 0);
  lv_obj_set_style_pad_left(btn, 6, 0);
  lv_obj_set_style_pad_right(btn, 6, 0);
  lv_obj_set_style_pad_column(btn, 4, 0);
  lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);

  lv_obj_t *icon = lv_label_create(btn);
  lv_obj_remove_style_all(icon);
  lv_label_set_text(icon, symbol ? symbol : "");
  lv_obj_set_style_text_font(icon, ui_font_builtin(), 0);
  lv_obj_set_width(icon, SETTINGS_ICON_W);
  ui_theme_style_label_row(icon, SETTINGS_ROW_H);
  lv_obj_set_style_text_align(icon, LV_TEXT_ALIGN_CENTER, 0);

  lv_obj_t *lbl = lv_label_create(btn);
  lv_obj_remove_style_all(lbl);
  lv_label_set_text(lbl, text);
  lv_obj_set_style_text_font(lbl, ui_font_default(), 0);
  lv_obj_set_flex_grow(lbl, 1);
  lv_obj_set_width(lbl, 0);
  ui_theme_style_label_row(lbl, SETTINGS_ROW_H);
  lv_label_set_long_mode(lbl, LV_LABEL_LONG_MODE_DOTS);

  s_row_labels[row] = lbl;
  return btn;
}

static void settings_row_event_handler(lv_event_t *e) {
  lv_event_code_t code = lv_event_get_code(e);
  lv_obj_t *obj = lv_event_get_target(e);

  if (code == LV_EVENT_FOCUSED) {
    settings_sync_focus_row_from_obj(obj);
    return;
  }
  if (code == LV_EVENT_DEFOCUSED) {
    if (obj == s_row_btns[ROW_FACTORY_RESET] && s_factory_reset_armed) {
      s_factory_reset_armed = false;
      settings_update_row_label(ROW_FACTORY_RESET);
    }
    return;
  }

  if (code == LV_EVENT_KEY) {
    uint32_t key = lv_indev_get_key(lv_indev_get_act());
    if (key == LV_KEY_DOWN) {
      settings_focus_move(1);
      return;
    }
    if (key == LV_KEY_UP) {
      settings_focus_move(-1);
      return;
    }
    if (key == LV_KEY_LEFT || key == LV_KEY_RIGHT) {
      settings_adjust_obj(obj, (key == LV_KEY_RIGHT) ? 1 : -1, 1);
    }
    return;
  }

  if (code != LV_EVENT_CLICKED)
    return;

  settings_activate_obj(obj);
}

static void settings_add_info_block(lv_obj_t *parent, const char *title,
                                    const char *body) {
  lv_obj_t *box = lv_obj_create(parent);
  lv_obj_remove_style_all(box);
  ui_theme_style_list_btn(box);
  lv_obj_set_width(box, LV_PCT(100));
  lv_obj_set_height(box, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_all(box, 8, 0);
  lv_obj_set_style_pad_row(box, 4, 0);
  lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_flag(box, LV_OBJ_FLAG_SCROLL_ON_FOCUS);

  if (g_ui.input_group) {
    lv_group_add_obj(g_ui.input_group, box);
  }
  lv_obj_add_event_cb(box, settings_row_event_handler, LV_EVENT_ALL, NULL);

  lv_obj_t *t = lv_label_create(box);
  lv_label_set_text(t, title);
  ui_theme_style_label_accent(t);

  lv_obj_t *b = lv_label_create(box);
  lv_label_set_text(b, body);
  lv_obj_set_width(b, LV_PCT(100));
  lv_label_set_long_mode(b, LV_LABEL_LONG_MODE_WRAP);
  ui_theme_style_label_primary(b);
}

bool ui_settings_sd_log_enabled(void) {
  return s_sd_logging_enabled != 0;
}

static int32_t settings_migrate_theme(int32_t theme) {
  if (theme >= 0 && theme < UI_THEME_COUNT)
    return theme;
  return UI_THEME_DARK;
}

bool ui_settings_music_metadata_enabled(void) {
  return s_music_metadata != 0;
}

void ui_settings_sync_volume(uint8_t volume) {
  if (volume > 100)
    volume = 100;
  s_volume = volume;
  hal_settings_save(SettingAudioVolume, s_volume);
  settings_update_row_labels();
}

void ui_settings_detach_ui(void) {
  memset(s_row_btns, 0, sizeof(s_row_btns));
  memset(s_row_labels, 0, sizeof(s_row_labels));
  s_scroll = NULL;
  s_factory_reset_armed = false;
  s_factory_reset_failed = false;
  input_repeat_reset(&s_nav_repeat);
}

void ui_settings_load_persisted(void) {
  if (hal_settings_load(SettingBacklight, &s_brightness) != 0)
    s_brightness = 70;
  if (hal_settings_load(SettingContrast, &s_contrast) != 0)
    s_contrast = 100;
  if (hal_settings_load(SettingAudioVolume, &s_volume) != 0)
    s_volume = 50;
  if (hal_settings_load(SettingUiTheme, &s_theme) != 0)
    s_theme = 0;
  if (hal_settings_load(SettingBacklightTimeout, &s_backlight_timeout) != 0)
    s_backlight_timeout = 30;
  if (hal_settings_load(SettingMusicMetadata, &s_music_metadata) != 0)
    s_music_metadata = 1;
  if (hal_settings_load(SettingKeepScreenOnCharging, &s_keep_on_charging) != 0)
    s_keep_on_charging = 1;
  if (hal_settings_load(SettingSdLogEnabled, &s_sd_logging_enabled) != 0)
    s_sd_logging_enabled = 0;
  if (s_music_metadata)
    s_music_metadata = 1;
  else
    s_music_metadata = 0;
  s_keep_on_charging = s_keep_on_charging ? 1 : 0;
  s_sd_logging_enabled = s_sd_logging_enabled ? 1 : 0;
  s_theme = settings_migrate_theme(s_theme);

  if (s_brightness < 1)
    s_brightness = 1;
  if (s_brightness > 100)
    s_brightness = 100;
  if (s_contrast < 50)
    s_contrast = 50;
  if (s_contrast > 200)
    s_contrast = 200;
  if (s_volume < 0)
    s_volume = 0;
  if (s_volume > 100)
    s_volume = 100;
  if (s_theme < 0 || s_theme >= UI_THEME_COUNT)
    s_theme = 0;

  hal_display_set_brightness((uint8_t)s_brightness);
  ui_backlight_set_brightness_cache((uint8_t)s_brightness);
  hal_display_set_contrast((uint8_t)s_contrast);
  hal_audio_set_volume((uint8_t)s_volume);
  ui_backlight_set_keep_on_charging(s_keep_on_charging != 0);

  int32_t eq_preset = 0;
  hal_settings_load(SettingEqPreset, &eq_preset);
  hal_audio_set_eq_preset(eq_preset);

  ui_theme_set((int)s_theme);
}

void ui_settings_create(void) {
  if (!g_ui.input_group || !g_ui.screen) {
    platform_log(PLATFORM_LOG_ERROR, TAG, "UI state not initialized");
    return;
  }

  settings_row_t restore_focus_row = s_focus_row;
  lv_coord_t restore_scroll_y = s_scroll_y;

  if (g_ui.current_page == PAGE_SETTINGS) {
    lv_obj_t *focused = lv_group_get_focused(g_ui.input_group);
    for (int i = 0; i < ROW_COUNT; i++) {
      if (focused == s_row_btns[i]) {
        restore_focus_row = (settings_row_t)i;
        break;
      }
    }
    if (s_scroll)
      restore_scroll_y = lv_obj_get_scroll_y(s_scroll);
  } else if (g_ui.current_page != PAGE_SCREEN_TEST) {
    restore_focus_row = ROW_BRIGHTNESS;
    restore_scroll_y = 0;
  }

  lv_group_remove_all_objs(g_ui.input_group);
  lv_group_set_wrap(g_ui.input_group, false);
  ui_settings_detach_ui();
  ui_chrome_detach(&s_chrome);
  lv_obj_clean(g_ui.screen);
  ui_theme_apply_screen(g_ui.screen);

  s_chrome = ui_chrome_create(g_ui.screen, "Settings");

  lv_obj_t *scroll = lv_obj_create(g_ui.screen);
  s_scroll = scroll;
  lv_obj_remove_style_all(scroll);
  lv_obj_set_size(scroll, 310, 186);
  lv_obj_align(scroll, LV_ALIGN_TOP_MID, 0, ui_chrome_body_top() + 1);
  lv_obj_set_style_pad_bottom(scroll, 16, 0);
  lv_obj_set_style_bg_opa(scroll, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(scroll, 0, 0);
  lv_obj_set_flex_flow(scroll, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(scroll, 2, 0);
  lv_obj_set_scrollbar_mode(scroll, LV_SCROLLBAR_MODE_AUTO);
  lv_obj_add_flag(scroll, LV_OBJ_FLAG_SCROLLABLE);
  ui_theme_style_scroll(scroll);

  static const struct {
    settings_row_t row;
    const char *symbol;
    const char *text;
  } rows[] = {
      {ROW_BACK, LV_SYMBOL_LEFT, "Back"},
      {ROW_BRIGHTNESS, LV_SYMBOL_IMAGE, "Brightness"},
      {ROW_CONTRAST, LV_SYMBOL_TINT, "Contrast"},
      {ROW_VOLUME, LV_SYMBOL_VOLUME_MAX, "Volume"},
      {ROW_METADATA, LV_SYMBOL_FILE, "Music Metadata"},
      {ROW_THEME, LV_SYMBOL_TINT, "Theme"},
      {ROW_BACKLIGHT_TIMEOUT, LV_SYMBOL_EYE_OPEN, "Screen Off"},
      {ROW_KEEP_ON_CHARGING, LV_SYMBOL_CHARGE, "Stay On While Plugged"},
      {ROW_SD_LOGGING, LV_SYMBOL_LIST, "SD Logging"},
      {ROW_RESTART, LV_SYMBOL_REFRESH, "Reboot"},
      {ROW_FACTORY_RESET, LV_SYMBOL_WARNING, "Factory Reset"},
      {ROW_SCREEN_TEST, LV_SYMBOL_IMAGE, "Screen Test"},
  };
  for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
    s_row_btns[rows[i].row] =
        settings_add_row(scroll, rows[i].row, rows[i].symbol, rows[i].text);
    lv_obj_add_event_cb(s_row_btns[rows[i].row], settings_row_event_handler,
                        LV_EVENT_ALL, NULL);
    lv_group_add_obj(g_ui.input_group, s_row_btns[rows[i].row]);
  }

  settings_update_row_labels();

  char storage_body[96];
  uint32_t tot = 0, free_space = 0;
  hal_storage_get_free_kb(&tot, &free_space);
  snprintf(storage_body, sizeof(storage_body), "Total %lu MB\nFree %lu MB",
           (unsigned long)tot / 1024, (unsigned long)free_space / 1024);
  settings_add_info_block(scroll, LV_SYMBOL_SD_CARD " Storage", storage_body);

  char memory_body[96];
  uint32_t flash = platform_flash_size();
  uint32_t psram = platform_psram_size();
  if (psram > 0) {
    snprintf(memory_body, sizeof(memory_body), "Flash %lu MB\nPSRAM %lu MB\nFree DRAM %lu KB",
             (unsigned long)flash / 1024 / 1024,
             (unsigned long)psram / 1024 / 1024,
             (unsigned long)platform_free_heap() / 1024);
  } else {
    snprintf(memory_body, sizeof(memory_body), "Flash %lu MB\nNo PSRAM\nFree DRAM %lu KB",
             (unsigned long)flash / 1024 / 1024,
             (unsigned long)platform_free_heap() / 1024);
  }
  settings_add_info_block(scroll, LV_SYMBOL_LIST " Memory", memory_body);

  hal_battery_t bat = {0};
  const char *charge_status = "Unknown";
  if (hal_power_read_battery(&bat)) {
    if (bat.charging)
      charge_status = "Charging";
    else if (bat.full)
      charge_status = "Fully charged";
    else
      charge_status = "Discharging";
  }
  char battery_body[96];
  snprintf(battery_body, sizeof(battery_body),
           "Status: %s\nVoltage: %d mV\nLevel: %d%%", charge_status,
           bat.millivolts, bat.percentage);
  settings_add_info_block(scroll, LV_SYMBOL_BATTERY_2 " Battery", battery_body);

  char about_body[160];
#ifdef TARGET_ESP32
  const esp_app_desc_t *desc = esp_app_get_description();
  if (desc) {
    snprintf(about_body, sizeof(about_body), "Launcher %s\nIDF %s\nBuilt %s %s",
             desc->version, desc->idf_ver, desc->date, desc->time);
  } else {
    snprintf(about_body, sizeof(about_body), "Launcher\nVersion info unavailable");
  }
#else
  snprintf(about_body, sizeof(about_body), "Launcher Sim\n%s",
           hal_system_app_version());
#endif
  settings_add_info_block(scroll, LV_SYMBOL_SETTINGS " About", about_body);

  lv_obj_t *hint = lv_label_create(g_ui.screen);
  lv_label_set_text(hint, LV_SYMBOL_UP LV_SYMBOL_DOWN " scroll  "
                           LV_SYMBOL_LEFT LV_SYMBOL_RIGHT " adjust  A open  B back");
  ui_theme_style_label_secondary(hint);
  lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -2);

  lv_obj_scroll_to_y(scroll, restore_scroll_y, LV_ANIM_OFF);
  if (restore_focus_row >= 0 && restore_focus_row < ROW_COUNT &&
      s_row_btns[restore_focus_row]) {
    lv_group_focus_obj(s_row_btns[restore_focus_row]);
    s_focus_row = restore_focus_row;
  }
  s_scroll_y = restore_scroll_y;
  g_ui.current_page = PAGE_SETTINGS;
}

void ui_settings_handle_back(void) {
  input_bridge_block_enter_until_release();
  ui_home_create();
}

void ui_settings_on_nav_key(uint32_t lv_key) {
  if (g_ui.current_page != PAGE_SETTINGS)
    return;

  lv_obj_t *obj = settings_focused_obj();
  if (lv_key == LV_KEY_UP) {
    settings_focus_move(-1);
    input_repeat_arm(&s_nav_repeat, LV_KEY_UP, lv_tick_get(),
                     &s_settings_nav_repeat);
    return;
  }
  if (lv_key == LV_KEY_DOWN) {
    settings_focus_move(1);
    input_repeat_arm(&s_nav_repeat, LV_KEY_DOWN, lv_tick_get(),
                     &s_settings_nav_repeat);
    return;
  }
  if (lv_key == LV_KEY_LEFT || lv_key == LV_KEY_RIGHT) {
    const input_repeat_config_t *config = settings_adjust_repeat_for_obj(obj);
    if (!config)
      return;
    settings_adjust_obj(obj, (lv_key == LV_KEY_RIGHT) ? 1 : -1, 1);
    input_repeat_arm(&s_nav_repeat, lv_key, lv_tick_get(), config);
    return;
  }
  if (lv_key == LV_KEY_ENTER)
    settings_activate_obj(obj);
}

void ui_settings_on_nav_hold_tick(bool up, bool down, bool left, bool right) {
  if (g_ui.current_page != PAGE_SETTINGS) {
    input_repeat_reset(&s_nav_repeat);
    return;
  }

  int held_count = (up ? 1 : 0) + (down ? 1 : 0) + (left ? 1 : 0) + (right ? 1 : 0);
  if (held_count != 1) {
    input_repeat_reset(&s_nav_repeat);
    return;
  }

  lv_obj_t *obj = settings_focused_obj();
  uint32_t dir = 0;
  const input_repeat_config_t *config = NULL;
  if (up) {
    dir = LV_KEY_UP;
    config = &s_settings_nav_repeat;
  } else if (down) {
    dir = LV_KEY_DOWN;
    config = &s_settings_nav_repeat;
  } else if (left) {
    dir = LV_KEY_LEFT;
    config = settings_adjust_repeat_for_obj(obj);
  } else if (right) {
    dir = LV_KEY_RIGHT;
    config = settings_adjust_repeat_for_obj(obj);
  }

  if (!config) {
    input_repeat_reset(&s_nav_repeat);
    return;
  }

  uint16_t repeat_count = 0;
  if (!input_repeat_tick(&s_nav_repeat, true, dir, lv_tick_get(), config,
                         &repeat_count))
    return;

  int scale = input_repeat_scale_for_count(config, repeat_count);
  if (dir == LV_KEY_UP)
    settings_focus_move(-scale);
  else if (dir == LV_KEY_DOWN)
    settings_focus_move(scale);
  else
    settings_adjust_obj(settings_focused_obj(),
                        (dir == LV_KEY_RIGHT) ? 1 : -1, scale);
}

bool ui_settings_uses_direct_nav(void) {
  return g_ui.current_page == PAGE_SETTINGS;
}
