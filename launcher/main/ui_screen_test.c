#include "ui_screen_test.h"
#include "ui_app.h"
#include "ui_settings.h"
#include "ui_theme.h"
#include "lvgl.h"
#include <stdio.h>
#include <string.h>

typedef enum {
  TEST_SOLID_RED = 0,
  TEST_SOLID_GREEN,
  TEST_SOLID_BLUE,
  TEST_SOLID_WHITE,
  TEST_SOLID_BLACK,
  TEST_GRAD_H_RGB,
  TEST_GRAD_V_GRAY,
  TEST_GRAD_H_WARM,
  TEST_GAMUT_FULL,
  TEST_COUNT,
} screen_test_mode_t;

static lv_obj_t *s_content;
static lv_obj_t *s_label;
static lv_obj_t *s_hint;
static lv_obj_t *s_fill;
static lv_obj_t *s_gamut_root;
static bool s_gamut_built;
static screen_test_mode_t s_mode;
static bool s_active;

#define SCREEN_TEST_OVERLAY_H 24

enum {
  ST_KIND_FILL = 0,
  ST_KIND_GAMUT,
};

typedef struct {
  const char *name;
  uint8_t kind;
  uint32_t c1;
  uint32_t c2;
  lv_grad_dir_t dir;
} screen_test_desc_t;

static const screen_test_desc_t s_modes[TEST_COUNT] = {
    {"Solid Red", ST_KIND_FILL, 0xFF0000, 0, LV_GRAD_DIR_NONE},
    {"Solid Green", ST_KIND_FILL, 0x00FF00, 0, LV_GRAD_DIR_NONE},
    {"Solid Blue", ST_KIND_FILL, 0x0000FF, 0, LV_GRAD_DIR_NONE},
    {"Solid White", ST_KIND_FILL, 0xFFFFFF, 0, LV_GRAD_DIR_NONE},
    {"Solid Black", ST_KIND_FILL, 0x000000, 0, LV_GRAD_DIR_NONE},
    {"Gradient H RGB", ST_KIND_FILL, 0xFF0000, 0x0000FF, LV_GRAD_DIR_HOR},
    {"Gradient V Gray", ST_KIND_FILL, 0x000000, 0xFFFFFF, LV_GRAD_DIR_VER},
    {"Gradient H Warm", ST_KIND_FILL, 0xFFFF00, 0xFF0066, LV_GRAD_DIR_HOR},
    {"Full Gamut", ST_KIND_GAMUT, 0, 0, LV_GRAD_DIR_NONE},
};

static const char *screen_test_mode_name(screen_test_mode_t mode) {
  if (mode < 0 || mode >= TEST_COUNT)
    return "Test";
  return s_modes[mode].name;
}

static lv_obj_t *screen_test_create_fill(void) {
  lv_obj_t *fill = lv_obj_create(s_content);
  lv_obj_remove_style_all(fill);
  lv_obj_set_size(fill, LV_PCT(100), LV_PCT(100));
  lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
  return fill;
}

static lv_obj_t *screen_test_add_row(lv_obj_t *parent, lv_coord_t height) {
  lv_obj_t *row = lv_obj_create(parent);
  lv_obj_remove_style_all(row);
  lv_obj_set_width(row, LV_PCT(100));
  lv_obj_set_height(row, height);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_all(row, 0, 0);
  lv_obj_set_style_border_width(row, 0, 0);
  lv_obj_set_style_radius(row, 0, 0);
  return row;
}

static void screen_test_add_strip(lv_obj_t *row, lv_color_t color) {
  lv_obj_t *strip = lv_obj_create(row);
  lv_obj_remove_style_all(strip);
  lv_obj_set_flex_grow(strip, 1);
  lv_obj_set_height(strip, LV_PCT(100));
  lv_obj_set_style_bg_color(strip, color, 0);
  lv_obj_set_style_bg_opa(strip, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(strip, 0, 0);
  lv_obj_set_style_border_width(strip, 0, 0);
}

static void screen_test_build_gamut(void) {
  lv_obj_t *root = lv_obj_create(s_content);
  s_gamut_root = root;
  lv_obj_remove_style_all(root);
  lv_obj_set_size(root, LV_PCT(100), LV_PCT(100));
  lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(root, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                        LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_all(root, 0, 0);
  lv_obj_set_style_border_width(root, 0, 0);

  // 1. 彩虹色相行 (Hue Row) - H 范围 0~360, S/V 固定为最高 100
  lv_obj_t *hue_row = screen_test_add_row(root, 120);
  for (int i = 0; i < 36; i++) {
    uint16_t hue = (uint16_t)(i * 360 / 36);
    screen_test_add_strip(hue_row, lv_color_hsv_to_rgb(hue, 100, 100));
  }

  // 2. 标准强色彩条行 (Bar Row) - 使用 Hex 确保完全纯色
  static const uint32_t bars[] = {0xFF0000, 0x00FF00, 0x0000FF, 0x00FFFF,
                                  0xFF00FF, 0xFFFF00, 0xFFFFFF};
  lv_obj_t *bar_row = screen_test_add_row(root, 56);
  for (size_t i = 0; i < sizeof(bars) / sizeof(bars[0]); i++) {
    screen_test_add_strip(bar_row, lv_color_hex(bars[i]));
  }

  // 3. 饱和度渐变行 (Saturation Row) - S 范围从 0 渐变到 100
  lv_obj_t *sat_row = screen_test_add_row(root, 56);
  for (int i = 0; i < 16; i++) {
    uint8_t sat = (uint8_t)(i * 100 / 15);
    screen_test_add_strip(sat_row, lv_color_hsv_to_rgb(200, sat, 100));
  }

  // 4. 明度渐变行 (Value Row) - V 范围从 0 渐变到 100
  lv_obj_t *val_row = screen_test_add_row(root, 56);
  for (int i = 0; i < 16; i++) {
    uint8_t val = (uint8_t)(i * 100 / 15);
    screen_test_add_strip(val_row, lv_color_hsv_to_rgb(0, 0, val));
  }
}

static void screen_test_apply_mode(void) {
  if (!s_content)
    return;

  const screen_test_desc_t *desc = &s_modes[s_mode];
  if (desc->kind == ST_KIND_GAMUT) {
    if (s_fill)
      lv_obj_add_flag(s_fill, LV_OBJ_FLAG_HIDDEN);
    if (!s_gamut_built) {
      screen_test_build_gamut();
      s_gamut_built = true;
    }
    if (s_gamut_root)
      lv_obj_remove_flag(s_gamut_root, LV_OBJ_FLAG_HIDDEN);
  } else {
    if (s_gamut_root)
      lv_obj_add_flag(s_gamut_root, LV_OBJ_FLAG_HIDDEN);
    if (!s_fill)
      s_fill = screen_test_create_fill();
    lv_obj_remove_flag(s_fill, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_bg_color(s_fill, lv_color_hex(desc->c1), 0);
    lv_obj_set_style_bg_grad_dir(s_fill, desc->dir, 0);
    if (desc->dir != LV_GRAD_DIR_NONE)
      lv_obj_set_style_bg_grad_color(s_fill, lv_color_hex(desc->c2), 0);
  }

  if (s_label) {
    char buf[48];
    snprintf(buf, sizeof(buf), "%s  %d/%d", screen_test_mode_name(s_mode),
             (int)s_mode + 1, TEST_COUNT);
    const char *cur = lv_label_get_text(s_label);
    if (!cur || strcmp(cur, buf) != 0)
      lv_label_set_text(s_label, buf);
  }
}

static void screen_test_set_overlay_style(bool dark_bar) {
  lv_color_t bar =
      dark_bar ? lv_color_hex(0x000000) : lv_color_hex(0xFFFFFF);
  lv_color_t text =
      dark_bar ? lv_color_hex(0xFFFFFF) : lv_color_hex(0x111111);
  lv_opa_t bar_opa = dark_bar ? LV_OPA_60 : LV_OPA_50;

  if (s_label) {
    lv_obj_set_style_bg_color(s_label, bar, 0);
    lv_obj_set_style_bg_opa(s_label, bar_opa, 0);
    lv_obj_set_style_text_color(s_label, text, 0);
  }
  if (s_hint) {
    lv_obj_set_style_bg_color(s_hint, bar, 0);
    lv_obj_set_style_bg_opa(s_hint, bar_opa, 0);
    lv_obj_set_style_text_color(s_hint, text, 0);
  }
}

static void screen_test_update_overlay(void) {
  screen_test_set_overlay_style(true);
}

void ui_screen_test_open(void) {
  if (!g_ui.screen)
    return;

  s_mode = TEST_SOLID_RED;
  s_active = true;
  s_fill = NULL;
  s_gamut_root = NULL;
  s_gamut_built = false;

  lv_group_remove_all_objs(g_ui.input_group);
  ui_settings_detach_ui();
  lv_obj_clean(g_ui.screen);

  lv_obj_set_style_bg_opa(g_ui.screen, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(g_ui.screen, lv_color_black(), 0);
  lv_obj_set_style_border_width(g_ui.screen, 0, 0);
  lv_obj_set_style_pad_all(g_ui.screen, 0, 0);

  s_content = lv_obj_create(g_ui.screen);
  lv_obj_remove_style_all(s_content);
  lv_obj_set_size(s_content, LV_PCT(100), LV_PCT(100));
  lv_obj_center(s_content);
  lv_obj_set_style_pad_all(s_content, 0, 0);
  lv_obj_set_style_border_width(s_content, 0, 0);

  s_label = lv_label_create(g_ui.screen);
  ui_theme_style_label_truncated(s_label, 300);
  lv_obj_set_height(s_label, SCREEN_TEST_OVERLAY_H);
  lv_obj_set_style_pad_all(s_label, 4, 0);
  lv_obj_set_style_radius(s_label, 2, 0);
  lv_obj_align(s_label, LV_ALIGN_TOP_MID, 0, 4);

  s_hint = lv_label_create(g_ui.screen);
  lv_label_set_text(s_hint,
                    LV_SYMBOL_LEFT LV_SYMBOL_RIGHT " pattern   B back");
  lv_obj_set_height(s_hint, SCREEN_TEST_OVERLAY_H);
  lv_obj_set_style_pad_all(s_hint, 4, 0);
  lv_obj_set_style_radius(s_hint, 2, 0);
  lv_obj_align(s_hint, LV_ALIGN_BOTTOM_MID, 0, -4);

  screen_test_update_overlay();
  screen_test_apply_mode();
  g_ui.current_page = PAGE_SCREEN_TEST;
}

void ui_screen_test_close(void) {
  s_content = NULL;
  s_label = NULL;
  s_hint = NULL;
  s_fill = NULL;
  s_gamut_root = NULL;
  s_gamut_built = false;
  s_active = false;
  ui_settings_create();
}

bool ui_screen_test_is_active(void) { return s_active; }

void ui_screen_test_on_key(bool left, bool right) {
  if (!s_active)
    return;

  if (right)
    s_mode = (screen_test_mode_t)((s_mode + 1) % TEST_COUNT);
  else if (left)
    s_mode = (screen_test_mode_t)((s_mode + TEST_COUNT - 1) % TEST_COUNT);
  else
    return;

  screen_test_apply_mode();
}
