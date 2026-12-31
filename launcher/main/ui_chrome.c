#include "ui_chrome.h"
#include "ui_font.h"
#include "ui_theme.h"
#include "hal_display.h"
#include "hal_power.h"
#include "lvgl.h"
#include <stdbool.h>
#include <string.h>

#define UI_CHROME_BAR_H    16
#define UI_CHROME_GAP      2
#define UI_CHROME_SIDE_W   28
#define UI_CHROME_PAD_HOR  12
#define UI_CHROME_TITLE_W  (HAL_DISPLAY_WIDTH - UI_CHROME_PAD_HOR - UI_CHROME_SIDE_W * 2)

static lv_obj_t *s_active_battery;
static lv_obj_t *s_active_music_label;
static bool s_music_active;
static char s_last_battery_symbol[8];
static bool s_last_battery_valid;

static const char *ui_chrome_battery_symbol(const hal_battery_t *bat) {
  if (bat->charging)
    return LV_SYMBOL_CHARGE;
  if (bat->full || bat->percentage > 75)
    return LV_SYMBOL_BATTERY_FULL;
  if (bat->percentage > 50)
    return LV_SYMBOL_BATTERY_3;
  if (bat->percentage > 25)
    return LV_SYMBOL_BATTERY_2;
  if (bat->percentage > 5)
    return LV_SYMBOL_BATTERY_1;
  return LV_SYMBOL_BATTERY_EMPTY;
}

static void ui_chrome_label_set(lv_obj_t *lbl, const char *text) {
  if (!lbl || !lv_obj_is_valid(lbl))
    return;
  const char *cur = lv_label_get_text(lbl);
  if (cur && text && strcmp(cur, text) == 0)
    return;
  lv_label_set_text(lbl, text ? text : "");
}

lv_coord_t ui_chrome_body_top(void) {
  return UI_CHROME_BAR_H + UI_CHROME_GAP;
}

ui_chrome_t ui_chrome_create(lv_obj_t *parent, const char *title) {
  ui_chrome_t chrome = {0};

  lv_obj_t *bar = lv_obj_create(parent);
  lv_obj_remove_style_all(bar);
  lv_obj_set_size(bar, LV_PCT(100), UI_CHROME_BAR_H);
  lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);
  lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_hor(bar, 6, 0);
  lv_obj_set_style_bg_opa(bar, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(bar, 0, 0);
  lv_obj_remove_flag(bar, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

  lv_obj_t *left = lv_label_create(bar);
  lv_obj_set_width(left, UI_CHROME_SIDE_W);
  lv_obj_set_style_text_align(left, LV_TEXT_ALIGN_LEFT, 0);
  ui_theme_style_label_secondary(left);
  lv_obj_set_style_text_font(left, ui_font_builtin(), 0);
  lv_label_set_text(left, s_music_active ? LV_SYMBOL_AUDIO : "");

  chrome.title_label = lv_label_create(bar);
  lv_label_set_text(chrome.title_label, title ? title : "");
  ui_theme_style_label_accent(chrome.title_label);
  ui_theme_style_label_truncated(chrome.title_label, UI_CHROME_TITLE_W);

  chrome.loading_label = lv_label_create(bar);
  lv_label_set_text(chrome.loading_label, "...");
  ui_theme_style_label_accent(chrome.loading_label);
  lv_obj_set_style_text_align(chrome.loading_label, LV_TEXT_ALIGN_LEFT, 0);
  lv_obj_set_width(chrome.loading_label, 20);
  lv_obj_add_flag(chrome.loading_label,
                  LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_IGNORE_LAYOUT);
  lv_obj_align(chrome.loading_label, LV_ALIGN_CENTER, 34, 0);

  chrome.battery_label = lv_label_create(bar);
  lv_obj_set_width(chrome.battery_label, UI_CHROME_SIDE_W);
  lv_obj_set_style_text_align(chrome.battery_label, LV_TEXT_ALIGN_RIGHT, 0);
  ui_theme_style_label_secondary(chrome.battery_label);
  lv_obj_set_style_text_font(chrome.battery_label, ui_font_builtin(), 0);

  s_active_music_label = left;
  s_active_battery = chrome.battery_label;
  chrome.music_label = left;
  s_last_battery_valid = false;
  s_last_battery_symbol[0] = '\0';
  ui_chrome_update_battery();

  return chrome;
}

void ui_chrome_set_title(ui_chrome_t *chrome, const char *title) {
  if (!chrome || !chrome->title_label)
    return;
  ui_chrome_label_set(chrome->title_label, title);
}

void ui_chrome_set_loading(ui_chrome_t *chrome, bool loading) {
  if (!chrome || !chrome->loading_label ||
      !lv_obj_is_valid(chrome->loading_label))
    return;
  if (loading)
    lv_obj_remove_flag(chrome->loading_label, LV_OBJ_FLAG_HIDDEN);
  else
    lv_obj_add_flag(chrome->loading_label, LV_OBJ_FLAG_HIDDEN);
}

void ui_chrome_set_music_active(bool active) {
  s_music_active = active;
  if (!s_active_music_label || !lv_obj_is_valid(s_active_music_label))
    return;
  ui_chrome_label_set(s_active_music_label, active ? LV_SYMBOL_AUDIO : "");
}

void ui_chrome_detach(ui_chrome_t *chrome) {
  if (!chrome)
    return;
  if (chrome->battery_label == s_active_battery)
    s_active_battery = NULL;
  if (chrome->music_label == s_active_music_label)
    s_active_music_label = NULL;
  chrome->title_label   = NULL;
  chrome->loading_label = NULL;
  chrome->battery_label = NULL;
  chrome->music_label   = NULL;
}

void ui_chrome_update_battery(void) {
  if (!s_active_battery || !lv_obj_is_valid(s_active_battery))
    return;

  hal_battery_t bat;
  if (!hal_power_read_battery(&bat))
    return;

  const char *sym = ui_chrome_battery_symbol(&bat);
  if (s_last_battery_valid && strcmp(s_last_battery_symbol, sym) == 0)
    return;
  size_t sym_len = strlen(sym);
  if (sym_len >= sizeof(s_last_battery_symbol))
    sym_len = sizeof(s_last_battery_symbol) - 1;
  memcpy(s_last_battery_symbol, sym, sym_len);
  s_last_battery_symbol[sym_len] = '\0';
  s_last_battery_valid = true;
  lv_label_set_text(s_active_battery, sym);
}
