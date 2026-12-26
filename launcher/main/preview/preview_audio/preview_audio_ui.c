#include "preview_audio_ui.h"

#ifdef TARGET_SIM
#include "sim_compat.h"
#endif

#include "preview_audio_lrc.h"
#include "misc/cache/instance/lv_image_cache.h"
#include "ui_backlight.h"
#include "ui_chrome.h"
#include "ui_font.h"
#include "ui_theme.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ---- helpers ---- */

#define AUDIO_UI_LYRIC_SCROLL_MS    160
#define AUDIO_UI_LYRIC_SENTINEL     (-10000)

static void audio_lyric_anim_cb(void *var, int32_t value);

static void audio_ui_label_set(lv_obj_t *lbl, const char *text) {
  if (!lbl || !lv_obj_is_valid(lbl) || !text)
    return;
  const char *cur = lv_label_get_text(lbl);
  if (cur && strcmp(cur, text) == 0)
    return;
  lv_label_set_text(lbl, text);
}

static const char *play_mode_text(play_mode_t m) {
  switch (m) {
    case PLAY_MODE_LIST_LOOP:   return LV_SYMBOL_LOOP " All Loop";
    case PLAY_MODE_SHUFFLE:     return LV_SYMBOL_SHUFFLE " Random";
    case PLAY_MODE_SINGLE_LOOP: return LV_SYMBOL_LOOP " x1 Loop";
    case PLAY_MODE_LIST_PLAY:   return LV_SYMBOL_NEXT " Sequential";
    default: return "";
  }
}

/* ---- public API ---- */

void audio_ui_init(audio_ui_t *ui) {
  memset(ui, 0, sizeof(*ui));
}

bool audio_ui_build(audio_ui_t *ui, lv_obj_t *screen,
                    const char *title, const char *artist,
                    play_mode_t play_mode, const char *eq_name) {
  if (!ui || !screen)
    return false;

  ui_chrome_detach(&ui->chrome);
  lv_obj_clean(screen);
  ui_theme_apply_screen(screen);

  ui->chrome = ui_chrome_create(screen, "Music Player");

  lv_obj_t *card = lv_obj_create(screen);
  lv_obj_remove_style_all(card);
  ui_theme_style_panel(card);
  lv_obj_set_size(card, LV_PCT(98), 160);
  lv_obj_align(card, LV_ALIGN_TOP_MID, 0, ui_chrome_body_top());
  lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                        LV_FLEX_ALIGN_START);
  lv_obj_set_style_pad_hor(card, 6, 0);
  lv_obj_set_style_pad_ver(card, 4, 0);
  lv_obj_set_style_pad_row(card, 2, 0);

  /* header row: metadata on the left, cover art at top-right */
  lv_obj_t *header_row = lv_obj_create(card);
  lv_obj_remove_style_all(header_row);
  lv_obj_set_size(header_row, LV_PCT(100), AUDIO_UI_COVER_BOX_SIZE);
  lv_obj_set_flex_flow(header_row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(header_row, LV_FLEX_ALIGN_START,
                        LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_all(header_row, 0, 0);
  lv_obj_set_style_pad_column(header_row, 4, 0);
  lv_obj_remove_flag(header_row, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(header_row, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

  lv_obj_t *meta_col = lv_obj_create(header_row);
  lv_obj_remove_style_all(meta_col);
  lv_obj_set_height(meta_col, LV_PCT(100));
  lv_obj_set_flex_grow(meta_col, 1);
  lv_obj_set_flex_flow(meta_col, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(meta_col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                        LV_FLEX_ALIGN_START);
  lv_obj_set_style_pad_all(meta_col, 0, 0);
  lv_obj_set_style_pad_row(meta_col, 2, 0);
  lv_obj_remove_flag(meta_col, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(meta_col, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

  ui->tag_title_label = lv_label_create(meta_col);
  lv_obj_set_width(ui->tag_title_label, LV_PCT(100));
  lv_label_set_long_mode(ui->tag_title_label, LV_LABEL_LONG_MODE_DOTS);
  lv_label_set_text(ui->tag_title_label, title);
  ui_theme_style_label_primary(ui->tag_title_label);

  ui->tag_artist_label = lv_label_create(meta_col);
  lv_obj_set_width(ui->tag_artist_label, LV_PCT(100));
  lv_label_set_long_mode(ui->tag_artist_label, LV_LABEL_LONG_MODE_DOTS);
  lv_label_set_text(ui->tag_artist_label, artist);
  ui_theme_style_label_secondary(ui->tag_artist_label);

  ui->tech_label = lv_label_create(meta_col);
  lv_obj_set_width(ui->tech_label, LV_PCT(100));
  lv_label_set_long_mode(ui->tech_label, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
  lv_label_set_text(ui->tech_label, "");
  ui_theme_style_label_secondary(ui->tech_label);

  ui->cover_box = lv_obj_create(header_row);
  lv_obj_remove_style_all(ui->cover_box);
  ui_theme_style_panel(ui->cover_box);
  lv_obj_set_size(ui->cover_box, AUDIO_UI_COVER_BOX_SIZE,
                  AUDIO_UI_COVER_BOX_SIZE);
  lv_obj_set_style_pad_all(ui->cover_box, 0, 0);
  lv_obj_set_style_radius(ui->cover_box, 2, 0);
  lv_obj_remove_flag(ui->cover_box, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(ui->cover_box, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

  ui->cover_img = lv_image_create(ui->cover_box);
  lv_obj_set_size(ui->cover_img, LV_PCT(100), LV_PCT(100));
  lv_image_set_inner_align(ui->cover_img, LV_IMAGE_ALIGN_CENTER);
  lv_obj_add_flag(ui->cover_img, LV_OBJ_FLAG_HIDDEN);

  ui->cover_placeholder = lv_label_create(ui->cover_box);
  lv_label_set_text(ui->cover_placeholder, LV_SYMBOL_AUDIO);
  lv_obj_set_style_text_font(ui->cover_placeholder, ui_font_icon(), 0);
  ui_theme_style_label_accent(ui->cover_placeholder);
  lv_obj_center(ui->cover_placeholder);
  ui->cover_has = false;
  memset(&ui->cover_dsc, 0, sizeof(ui->cover_dsc));

  /* clipped lyric viewport: 1 line above + current (up to 2 lines) + 1 below */
  ui->lyric_viewport = lv_obj_create(card);
  lv_obj_remove_style_all(ui->lyric_viewport);
  lv_obj_set_size(ui->lyric_viewport, LV_PCT(100), AUDIO_UI_LYRIC_VIEW_H);
  lv_obj_set_style_pad_all(ui->lyric_viewport, 0, 0);
  lv_obj_set_style_border_width(ui->lyric_viewport, 0, 0);
  lv_obj_set_style_bg_opa(ui->lyric_viewport, LV_OPA_TRANSP, 0);
  lv_obj_remove_flag(ui->lyric_viewport, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(ui->lyric_viewport, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

  for (int i = 0; i < AUDIO_UI_LYRIC_POOL; i++) {
    lv_obj_t *row = lv_label_create(ui->lyric_viewport);
    lv_obj_set_width(row, LV_PCT(100));
    lv_label_set_long_mode(row, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(row, "");
    ui_theme_style_label_secondary(row);
    ui_theme_style_label_row(row, AUDIO_UI_LYRIC_ROW_H);
    lv_obj_set_style_pad_hor(row, 4, 0);
    lv_obj_set_style_radius(row, 2, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
    ui->lyric_rows[i] = row;
  }

  /* ---- time row: pos / status / dur (space-between) ---- */
  lv_obj_t *time_row = lv_obj_create(screen);
  lv_obj_remove_style_all(time_row);
  lv_obj_set_size(time_row, LV_PCT(100), 22);
  lv_obj_align(time_row, LV_ALIGN_BOTTOM_MID, 0, -34);
  lv_obj_set_flex_flow(time_row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(time_row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                        LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_hor(time_row, 6, 0);

  ui->time_pos_label = lv_label_create(time_row);
  lv_label_set_text(ui->time_pos_label, "0:00");
  ui_theme_style_label_secondary(ui->time_pos_label);

  ui->status_label = lv_label_create(time_row);
  lv_label_set_text(ui->status_label, LV_SYMBOL_PLAY " Playing");
  ui_theme_style_label_primary(ui->status_label);

  ui->time_dur_label = lv_label_create(time_row);
  lv_label_set_text(ui->time_dur_label, "0:00");
  ui_theme_style_label_secondary(ui->time_dur_label);

  /* ---- progress bar (full width) ---- */
  ui->progress_bar = lv_bar_create(screen);
  lv_obj_set_size(ui->progress_bar, LV_PCT(96), 10);
  lv_bar_set_range(ui->progress_bar, 0, 100);
  ui_theme_style_bar(ui->progress_bar);
  lv_obj_align(ui->progress_bar, LV_ALIGN_BOTTOM_MID, 0, -22);

  /* ---- info row (justify-between via spacers, vol icon+% grouped) ---- */
  lv_obj_t *info_row = lv_obj_create(screen);
  lv_obj_remove_style_all(info_row);
  lv_obj_set_size(info_row, LV_PCT(100), 22);
  lv_obj_align(info_row, LV_ALIGN_BOTTOM_MID, 0, -0);
  lv_obj_set_flex_flow(info_row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(info_row, LV_FLEX_ALIGN_START,
                        LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_hor(info_row, 6, 0);
  lv_obj_set_style_pad_column(info_row, 4, 0);

  ui->track_label = lv_label_create(info_row);
  lv_label_set_text(ui->track_label, "1/1");
  ui_theme_style_label_secondary(ui->track_label);

  /* spacer between track and mode */
  lv_obj_t *sp0 = lv_obj_create(info_row);
  lv_obj_remove_style_all(sp0);
  lv_obj_set_flex_grow(sp0, 1);
  lv_obj_set_height(sp0, 1);

  ui->mode_label = lv_label_create(info_row);
  lv_label_set_text(ui->mode_label, play_mode_text(play_mode));
  ui_theme_style_label_secondary(ui->mode_label);

  /* spacer between mode and eq */
  lv_obj_t *sp1 = lv_obj_create(info_row);
  lv_obj_remove_style_all(sp1);
  lv_obj_set_flex_grow(sp1, 1);
  lv_obj_set_height(sp1, 1);

  ui->eq_label = lv_label_create(info_row);
  lv_label_set_text(ui->eq_label, eq_name);
  ui_theme_style_label_accent(ui->eq_label);

  /* spacer between eq and volume group */
  lv_obj_t *sp2 = lv_obj_create(info_row);
  lv_obj_remove_style_all(sp2);
  lv_obj_set_flex_grow(sp2, 1);
  lv_obj_set_height(sp2, 1);

  /* volume group: icon + % together */
  lv_obj_t *vol_group = lv_obj_create(info_row);
  lv_obj_set_size(vol_group, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(vol_group, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(vol_group, LV_FLEX_ALIGN_START,
                        LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_all(vol_group, 0, 0);
  lv_obj_set_style_pad_column(vol_group, 2, 0);
  lv_obj_set_style_border_width(vol_group, 0, 0);
  lv_obj_set_style_bg_opa(vol_group, LV_OPA_TRANSP, 0);

  lv_obj_t *vol_icon = lv_label_create(vol_group);
  lv_label_set_text(vol_icon, LV_SYMBOL_VOLUME_MAX);
  lv_obj_set_style_text_font(vol_icon, ui_font_builtin(), 0);
  ui_theme_style_label_accent(vol_icon);

  ui->vol_pct_label = lv_label_create(vol_group);
  lv_label_set_text(ui->vol_pct_label, "50%");
  ui_theme_style_label_secondary(ui->vol_pct_label);

  /* initialise dedup caches */
  ui->last_ui_ms          = 0;
  ui->last_vol            = 0xFF;
  ui->last_progress       = -1;
  ui->last_pos_sec        = UINT32_MAX;
  ui->last_dur_sec        = UINT32_MAX;
  ui->last_paused         = false;
  ui->last_playing        = false;
  ui->last_track_index    = -1;
  ui->last_track_count    = -1;
  ui->last_tech_text[0]   = '\0';
  ui->lyric_group         = AUDIO_UI_LYRIC_SENTINEL;
  ui->lyric_count         = -1;
  ui->lyric_anim_mask     = 0;
  ui->lyric_anim_running  = false;
  for (int i = 0; i < AUDIO_UI_LYRIC_POOL; i++)
    ui->lyric_row_group[i] = AUDIO_UI_LYRIC_SENTINEL;

  return true;
}

void audio_ui_reset_track(audio_ui_t *ui) {
  if (!ui)
    return;
  ui->last_progress    = -1;
  ui->last_pos_sec     = UINT32_MAX;
  ui->last_dur_sec     = UINT32_MAX;
  ui->last_track_index = -1;
  ui->last_track_count = -1;
  ui->last_tech_text[0] = '\0';

  lv_anim_delete(ui, audio_lyric_anim_cb);
  ui->lyric_anim_running = false;
  ui->lyric_anim_mask = 0;
  for (int i = 0; i < AUDIO_UI_LYRIC_POOL; i++) {
    ui->lyric_row_group[i] = AUDIO_UI_LYRIC_SENTINEL;
    lv_obj_t *row = ui->lyric_rows[i];
    if (row && lv_obj_is_valid(row)) {
      lv_label_set_text(row, "");
      lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
      lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
    }
  }
  ui->lyric_group = AUDIO_UI_LYRIC_SENTINEL;
  ui->lyric_count = -1;
}

void audio_ui_set_volume(audio_ui_t *ui, uint8_t volume) {
  if (!ui || !ui->vol_pct_label)
    return;
  if (volume == ui->last_vol)
    return;
  ui->last_vol = volume;
  if (lv_obj_is_valid(ui->vol_pct_label))
    lv_label_set_text_fmt(ui->vol_pct_label, "%u%%", volume);
}

void audio_ui_clear_cover(audio_ui_t *ui) {
  if (!ui)
    return;
  if (ui->cover_img && lv_obj_is_valid(ui->cover_img)) {
    if (ui->cover_has)
      lv_image_cache_drop(&ui->cover_dsc);
    lv_image_set_src(ui->cover_img, NULL);
    lv_obj_add_flag(ui->cover_img, LV_OBJ_FLAG_HIDDEN);
  }
  if (ui->cover_placeholder && lv_obj_is_valid(ui->cover_placeholder))
    lv_obj_remove_flag(ui->cover_placeholder, LV_OBJ_FLAG_HIDDEN);
  ui->cover_has = false;
}

void audio_ui_set_cover(audio_ui_t *ui, const void *pixels, int32_t width,
                        int32_t height) {
  if (!ui || !pixels || width <= 0 || height <= 0) {
    audio_ui_clear_cover(ui);
    return;
  }
  if (!ui->cover_img || !lv_obj_is_valid(ui->cover_img)) {
    audio_ui_clear_cover(ui);
    return;
  }
  if (ui->cover_has)
    lv_image_cache_drop(&ui->cover_dsc);
  memset(&ui->cover_dsc, 0, sizeof(ui->cover_dsc));
  ui->cover_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
  ui->cover_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
  ui->cover_dsc.header.w = (uint32_t)width;
  ui->cover_dsc.header.h = (uint32_t)height;
  ui->cover_dsc.header.stride = (uint32_t)width * 2u;
  ui->cover_dsc.header.flags = 0;
  ui->cover_dsc.data_size = (uint32_t)(width * height * 2);
  ui->cover_dsc.data = (const uint8_t *)pixels;
  lv_image_cache_drop(&ui->cover_dsc);
  lv_image_set_src(ui->cover_img, &ui->cover_dsc);
  lv_obj_remove_flag(ui->cover_img, LV_OBJ_FLAG_HIDDEN);
  if (ui->cover_placeholder && lv_obj_is_valid(ui->cover_placeholder))
    lv_obj_add_flag(ui->cover_placeholder, LV_OBJ_FLAG_HIDDEN);
  ui->cover_has = true;
}

static void audio_lyric_row_style(lv_obj_t *row, bool active) {
  if (!row || !lv_obj_is_valid(row))
    return;
  lv_obj_set_style_text_color(
      row, active ? ui_theme_color_accent() : ui_theme_color_text_dim(), 0);
  lv_obj_set_style_bg_color(row, ui_theme_color_focus_bg(), 0);
  lv_obj_set_style_bg_opa(row, active ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
}

typedef struct {
  int group;
  int y;
  int h;
  bool active;
} audio_lyric_place_t;

static int audio_lyric_measure_h(audio_ui_t *ui, const char *text) {
  if (!text || text[0] == '\0')
    return AUDIO_UI_LYRIC_ROW_H;
  lv_obj_t *row = ui->lyric_rows[0];
  if (!row || !lv_obj_is_valid(row))
    return AUDIO_UI_LYRIC_ROW_H;
  const lv_font_t *font = lv_obj_get_style_text_font(row, LV_PART_MAIN);
  if (!font)
    return AUDIO_UI_LYRIC_ROW_H;
  lv_coord_t max_w = lv_obj_get_content_width(row);
  if (max_w <= 0)
    max_w = 280;
  lv_point_t sz = {0};
  lv_text_get_size(&sz, text, font, 0, 0, max_w, LV_TEXT_FLAG_BREAK_ALL);
  return (sz.y > lv_font_get_line_height(font)) ? (2 * AUDIO_UI_LYRIC_ROW_H)
                                                 : AUDIO_UI_LYRIC_ROW_H;
}

/* Build the target row placements for the current lyric group.
 * Sync mode: 1 line above + current (1-2 lines) + 1 line below.
 * Unsynced / before-first mode: up to 4 plain lines, no highlight. */
static int audio_lyric_layout(audio_ui_t *ui, int current_group, int count,
                              audio_lyric_place_t *out) {
  int n = 0;
  if (count <= 0)
    return 0;

  if (current_group < 0) {
    int shown = count < AUDIO_UI_LYRIC_POOL ? count : AUDIO_UI_LYRIC_POOL;
    int total = shown * AUDIO_UI_LYRIC_ROW_H;
    int pad = (AUDIO_UI_LYRIC_VIEW_H - total) / 2;
    if (pad < 0)
      pad = 0;
    for (int i = 0; i < shown; i++) {
      out[n].group = i;
      out[n].y = pad + i * AUDIO_UI_LYRIC_ROW_H;
      out[n].h = AUDIO_UI_LYRIC_ROW_H;
      out[n].active = false;
      n++;
    }
    return n;
  }

  int cur = current_group;
  if (cur >= count)
    cur = count - 1;
  if (cur < 0)
    cur = 0;
  const char *cur_text = preview_audio_lrc_group_text(cur);
  int cur_h = audio_lyric_measure_h(ui, cur_text);
  int total = AUDIO_UI_LYRIC_ROW_H + cur_h + AUDIO_UI_LYRIC_ROW_H;
  int pad = (AUDIO_UI_LYRIC_VIEW_H - total) / 2;
  if (pad < 0)
    pad = 0;
  int prev_y = pad;
  int cur_y = prev_y + AUDIO_UI_LYRIC_ROW_H;
  int next_y = cur_y + cur_h;

  if (cur - 1 >= 0) {
    out[n].group = cur - 1;
    out[n].y = prev_y;
    out[n].h = AUDIO_UI_LYRIC_ROW_H;
    out[n].active = false;
    n++;
  }
  out[n].group = cur;
  out[n].y = cur_y;
  out[n].h = cur_h;
  out[n].active = true;
  n++;
  if (cur + 1 < count) {
    out[n].group = cur + 1;
    out[n].y = next_y;
    out[n].h = AUDIO_UI_LYRIC_ROW_H;
    out[n].active = false;
    n++;
  }
  return n;
}

static int audio_lyric_place_find(const audio_lyric_place_t *arr, int n,
                                  int group) {
  for (int i = 0; i < n; i++) {
    if (arr[i].group == group)
      return i;
  }
  return -1;
}

static void audio_lyric_label_text(lv_obj_t *row, int group, int count) {
  if (!row || !lv_obj_is_valid(row))
    return;
  const char *text = (group >= 0 && group < count)
                         ? preview_audio_lrc_group_text(group)
                         : "";
  lv_label_set_text(row, text ? text : "");
}

static void audio_lyric_anim_cb(void *var, int32_t value) {
  audio_ui_t *ui = (audio_ui_t *)var;
  if (!ui)
    return;
  int32_t p = value;
  for (int i = 0; i < AUDIO_UI_LYRIC_POOL; i++) {
    if ((ui->lyric_anim_mask & (1u << i)) == 0)
      continue;
    lv_obj_t *row = ui->lyric_rows[i];
    if (!row || !lv_obj_is_valid(row))
      continue;
    int32_t y = ui->lyric_anim_y0[i] +
                (ui->lyric_anim_y1[i] - ui->lyric_anim_y0[i]) * p / 1000;
    int32_t h = ui->lyric_anim_h0[i] +
                (ui->lyric_anim_h1[i] - ui->lyric_anim_h0[i]) * p / 1000;
    lv_obj_set_y(row, y);
    lv_obj_set_height(row, h);
  }
}

static void audio_lyric_anim_completed_cb(lv_anim_t *a) {
  audio_ui_t *ui = (audio_ui_t *)a->var;
  if (!ui)
    return;
  ui->lyric_anim_running = false;
  for (int i = 0; i < AUDIO_UI_LYRIC_POOL; i++) {
    if ((ui->lyric_anim_mask & (1u << i)) == 0)
      continue;
    lv_obj_t *row = ui->lyric_rows[i];
    if (!row || !lv_obj_is_valid(row))
      continue;
    int32_t y = ui->lyric_anim_y1[i];
    int32_t h = ui->lyric_anim_h1[i];
    if (y + h <= 0 || y >= AUDIO_UI_LYRIC_VIEW_H)
      lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
  }
  ui->lyric_anim_mask = 0;
}

static void audio_lyric_apply_reset(audio_ui_t *ui, int current_group,
                                    int count,
                                    const audio_lyric_place_t *places,
                                    int n) {
  lv_anim_delete(ui, audio_lyric_anim_cb);
  ui->lyric_anim_running = false;
  ui->lyric_anim_mask = 0;

  int slots[AUDIO_UI_LYRIC_POOL];
  bool used[AUDIO_UI_LYRIC_POOL];
  memset(slots, -1, sizeof(slots));
  memset(used, 0, sizeof(used));

  /* Prefer reusing the label already assigned to the same group id. */
  for (int p = 0; p < n && p < AUDIO_UI_LYRIC_POOL; p++) {
    for (int i = 0; i < AUDIO_UI_LYRIC_POOL; i++) {
      if (!used[i] && ui->lyric_row_group[i] == places[p].group) {
        slots[p] = i;
        used[i] = true;
        break;
      }
    }
  }
  for (int p = 0; p < n && p < AUDIO_UI_LYRIC_POOL; p++) {
    if (slots[p] >= 0)
      continue;
    for (int i = 0; i < AUDIO_UI_LYRIC_POOL; i++) {
      if (!used[i]) {
        slots[p] = i;
        used[i] = true;
        break;
      }
    }
  }

  for (int p = 0; p < n && p < AUDIO_UI_LYRIC_POOL; p++) {
    int slot = slots[p];
    if (slot < 0)
      continue;
    lv_obj_t *row = ui->lyric_rows[slot];
    if (!row || !lv_obj_is_valid(row))
      continue;
    ui->lyric_row_group[slot] = places[p].group;
    lv_obj_remove_flag(row, LV_OBJ_FLAG_HIDDEN);
    audio_lyric_label_text(row, places[p].group, count);
    lv_obj_set_y(row, places[p].y);
    lv_obj_set_height(row, places[p].h);
    audio_lyric_row_style(row, places[p].active);
  }
  for (int i = 0; i < AUDIO_UI_LYRIC_POOL; i++) {
    if (used[i])
      continue;
    lv_obj_t *row = ui->lyric_rows[i];
    ui->lyric_row_group[i] = AUDIO_UI_LYRIC_SENTINEL;
    if (row && lv_obj_is_valid(row)) {
      lv_label_set_text(row, "");
      lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
      lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
    }
  }
  ui->lyric_group = current_group;
  ui->lyric_count = count;
  lv_obj_invalidate(ui->lyric_viewport);
}

static void audio_lyric_apply_animate(audio_ui_t *ui, int old_group,
                                      int old_count, int new_group,
                                      int new_count) {
  audio_lyric_place_t old_places[AUDIO_UI_LYRIC_POOL];
  audio_lyric_place_t new_places[AUDIO_UI_LYRIC_POOL];
  int old_n = audio_lyric_layout(ui, old_group, old_count, old_places);
  int new_n = audio_lyric_layout(ui, new_group, new_count, new_places);
  int delta = new_group - old_group;

  int union_groups[2 * AUDIO_UI_LYRIC_POOL];
  int un = 0;
  for (int i = 0; i < old_n; i++) {
    bool exists = false;
    for (int j = 0; j < un; j++) {
      if (union_groups[j] == old_places[i].group) {
        exists = true;
        break;
      }
    }
    if (!exists)
      union_groups[un++] = old_places[i].group;
  }
  for (int i = 0; i < new_n; i++) {
    bool exists = false;
    for (int j = 0; j < un; j++) {
      if (union_groups[j] == new_places[i].group) {
        exists = true;
        break;
      }
    }
    if (!exists)
      union_groups[un++] = new_places[i].group;
  }
  if (un > AUDIO_UI_LYRIC_POOL) {
    audio_lyric_apply_reset(ui, new_group, new_count, new_places, new_n);
    return;
  }

  int start_y[2 * AUDIO_UI_LYRIC_POOL];
  int start_h[2 * AUDIO_UI_LYRIC_POOL];
  int target_y[2 * AUDIO_UI_LYRIC_POOL];
  int target_h[2 * AUDIO_UI_LYRIC_POOL];
  bool active[2 * AUDIO_UI_LYRIC_POOL];

  for (int u = 0; u < un; u++) {
    int group = union_groups[u];
    int oi = audio_lyric_place_find(old_places, old_n, group);
    int ni = audio_lyric_place_find(new_places, new_n, group);
    if (oi >= 0) {
      start_y[u] = old_places[oi].y;
      start_h[u] = old_places[oi].h;
    } else {
      start_h[u] = new_places[ni].h;
      start_y[u] = (delta > 0) ? AUDIO_UI_LYRIC_VIEW_H : -start_h[u];
    }
    if (ni >= 0) {
      target_y[u] = new_places[ni].y;
      target_h[u] = new_places[ni].h;
      active[u] = new_places[ni].active;
    } else if (oi >= 0) {
      target_h[u] = old_places[oi].h;
      target_y[u] = (delta > 0) ? -target_h[u] : AUDIO_UI_LYRIC_VIEW_H;
      active[u] = false;
    } else {
      /* Unreachable: every union group exists in old or new placements. */
      target_y[u] = 0;
      target_h[u] = AUDIO_UI_LYRIC_ROW_H;
      active[u] = false;
    }
  }

  int slots[2 * AUDIO_UI_LYRIC_POOL];
  bool used[AUDIO_UI_LYRIC_POOL];
  bool reserved[AUDIO_UI_LYRIC_POOL];
  memset(slots, -1, sizeof(slots));
  memset(used, 0, sizeof(used));
  memset(reserved, 0, sizeof(reserved));
  for (int u = 0; u < un; u++) {
    for (int i = 0; i < AUDIO_UI_LYRIC_POOL; i++) {
      if (ui->lyric_row_group[i] == union_groups[u] && !reserved[i]) {
        slots[u] = i;
        reserved[i] = true;
        used[i] = true;
        break;
      }
    }
  }
  for (int u = 0; u < un; u++) {
    if (slots[u] >= 0)
      continue;
    for (int i = 0; i < AUDIO_UI_LYRIC_POOL; i++) {
      if (!used[i]) {
        slots[u] = i;
        used[i] = true;
        break;
      }
    }
    if (slots[u] < 0) {
      audio_lyric_apply_reset(ui, new_group, new_count, new_places, new_n);
      return;
    }
  }

  lv_anim_delete(ui, audio_lyric_anim_cb);
  ui->lyric_anim_mask = 0;

  for (int u = 0; u < un; u++) {
    int slot = slots[u];
    int group = union_groups[u];
    lv_obj_t *row = ui->lyric_rows[slot];
    if (!row || !lv_obj_is_valid(row))
      continue;
    ui->lyric_row_group[slot] = group;
    lv_obj_remove_flag(row, LV_OBJ_FLAG_HIDDEN);
    audio_lyric_label_text(row, group, new_count);
    lv_obj_set_y(row, start_y[u]);
    lv_obj_set_height(row, start_h[u]);
    audio_lyric_row_style(row, active[u]);
    ui->lyric_anim_y0[slot] = start_y[u];
    ui->lyric_anim_y1[slot] = target_y[u];
    ui->lyric_anim_h0[slot] = start_h[u];
    ui->lyric_anim_h1[slot] = target_h[u];
    ui->lyric_anim_mask |= (1u << slot);
  }
  for (int i = 0; i < AUDIO_UI_LYRIC_POOL; i++) {
    if (used[i])
      continue;
    ui->lyric_row_group[i] = AUDIO_UI_LYRIC_SENTINEL;
    lv_obj_t *row = ui->lyric_rows[i];
    if (row && lv_obj_is_valid(row)) {
      lv_label_set_text(row, "");
      lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
      lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
    }
  }

  ui->lyric_group = new_group;
  ui->lyric_count = new_count;
  ui->lyric_anim_running = true;

  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, ui);
  lv_anim_set_values(&a, 0, 1000);
  lv_anim_set_time(&a, AUDIO_UI_LYRIC_SCROLL_MS);
  lv_anim_set_exec_cb(&a, audio_lyric_anim_cb);
  lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
  lv_anim_set_completed_cb(&a, audio_lyric_anim_completed_cb);
  lv_anim_start(&a);
}

void audio_ui_update_lyrics(audio_ui_t *ui, int current_group, bool force) {
  if (!ui || !ui->lyric_viewport || !lv_obj_is_valid(ui->lyric_viewport))
    return;

  int count = preview_audio_lrc_group_count();
  if (!force && count == ui->lyric_count &&
      current_group == ui->lyric_group)
    return;

  lv_obj_update_layout(ui->lyric_viewport);

  int delta = current_group - ui->lyric_group;
  bool adjacent = current_group >= 0 && ui->lyric_group >= 0 &&
                  (delta == 1 || delta == -1) &&
                  ui->lyric_count == count;
  bool reset = force || count != ui->lyric_count || !adjacent ||
               ui->lyric_anim_running;

  if (reset) {
    audio_lyric_place_t places[AUDIO_UI_LYRIC_POOL];
    int n = audio_lyric_layout(ui, current_group, count, places);
    audio_lyric_apply_reset(ui, current_group, count, places, n);
    return;
  }

  audio_lyric_apply_animate(ui, ui->lyric_group, ui->lyric_count,
                            current_group, count);
}

/* ---- update ---- */

void audio_ui_update(audio_ui_t *ui, bool force, const audio_ui_snap_t *snap) {
  (void)force;
  if (!ui || !snap)
    return;
  /* No point updating widgets the user cannot see. */
  if (!ui_backlight_is_on())
    return;
  if (!ui->progress_bar || !ui->time_pos_label || !ui->status_label)
    return;
  if (!lv_obj_is_valid(ui->progress_bar) ||
      !lv_obj_is_valid(ui->time_pos_label) || !lv_obj_is_valid(ui->status_label))
    return;

  /* progress bar */
  if (snap->progress != ui->last_progress) {
    lv_bar_set_value(ui->progress_bar, snap->progress, LV_ANIM_OFF);
    ui->last_progress = snap->progress;
  }

  /* volume */
  if (snap->volume != ui->last_vol)
    audio_ui_set_volume(ui, snap->volume);

  /* time pos */
  if (snap->pos_sec != ui->last_pos_sec) {
    if (ui->time_pos_label && lv_obj_is_valid(ui->time_pos_label))
      lv_label_set_text_fmt(ui->time_pos_label, "%lu:%02lu",
                            (unsigned long)(snap->pos_sec / 60),
                            (unsigned long)(snap->pos_sec % 60));
    ui->last_pos_sec = snap->pos_sec;
  }

  /* time dur */
  if (snap->dur_sec != ui->last_dur_sec) {
    if (ui->time_dur_label && lv_obj_is_valid(ui->time_dur_label))
      lv_label_set_text_fmt(ui->time_dur_label, "%lu:%02lu",
                            (unsigned long)(snap->dur_sec / 60),
                            (unsigned long)(snap->dur_sec % 60));
    ui->last_dur_sec = snap->dur_sec;
  }

  /* track "3/12" */
  if (ui->track_label && lv_obj_is_valid(ui->track_label) &&
      snap->track_count > 0) {
    if (snap->track_index != ui->last_track_index ||
        snap->track_count != ui->last_track_count) {
      lv_label_set_text_fmt(ui->track_label, "%d/%d",
                            snap->track_index + 1, snap->track_count);
      ui->last_track_index = snap->track_index;
      ui->last_track_count = snap->track_count;
    }
  }

  /* status: Playing / Paused / Stopped */
  if (snap->paused != ui->last_paused ||
      snap->playing != ui->last_playing) {
    if (snap->paused)
      lv_label_set_text(ui->status_label, LV_SYMBOL_PAUSE " Paused");
    else if (snap->playing)
      lv_label_set_text(ui->status_label, LV_SYMBOL_PLAY " Playing");
    else
      lv_label_set_text(ui->status_label, LV_SYMBOL_STOP " Stopped");
    ui->last_paused  = snap->paused;
    ui->last_playing = snap->playing;
  }

  /* tech label (codec, sample rate, bitrate…) — dedup by string */
  if (snap->tech_text && snap->tech_text[0] &&
      ui->tech_label && lv_obj_is_valid(ui->tech_label)) {
    if (strcmp(snap->tech_text, ui->last_tech_text) != 0) {
      strlcpy(ui->last_tech_text, snap->tech_text,
              sizeof(ui->last_tech_text));
      lv_label_set_text(ui->tech_label, snap->tech_text);
    }
  }

}

/* ---- close ---- */

void audio_ui_close(audio_ui_t *ui) {
  if (!ui)
    return;
  ui_chrome_detach(&ui->chrome);
  ui->tag_title_label  = NULL;
  ui->tag_artist_label = NULL;
  ui->tech_label       = NULL;
  ui->track_label      = NULL;
  ui->time_pos_label   = NULL;
  ui->time_dur_label   = NULL;
  ui->status_label     = NULL;
  ui->progress_bar     = NULL;
  ui->vol_pct_label    = NULL;
  ui->mode_label       = NULL;
  ui->eq_label         = NULL;
  audio_ui_clear_cover(ui);
  ui->cover_box        = NULL;
  ui->cover_img        = NULL;
  ui->cover_placeholder = NULL;
  lv_anim_delete(ui, audio_lyric_anim_cb);
  ui->lyric_anim_running = false;
  ui->lyric_anim_mask    = 0;
  ui->lyric_viewport     = NULL;
  for (int i = 0; i < AUDIO_UI_LYRIC_POOL; i++) {
    ui->lyric_rows[i]      = NULL;
    ui->lyric_row_group[i] = AUDIO_UI_LYRIC_SENTINEL;
  }
  ui->lyric_group        = AUDIO_UI_LYRIC_SENTINEL;
  ui->lyric_count        = -1;
}

/* ---- setters ---- */

void audio_ui_set_title(audio_ui_t *ui, const char *text) {
  if (!ui || !text)
    return;
  ui_chrome_set_title(&ui->chrome, text);
  audio_ui_label_set(ui->tag_title_label, text);
}

void audio_ui_set_mode(audio_ui_t *ui, play_mode_t mode) {
  if (!ui)
    return;
  audio_ui_label_set(ui->mode_label, play_mode_text(mode));
}

void audio_ui_set_eq(audio_ui_t *ui, const char *name) {
  if (!ui || !name)
    return;
  audio_ui_label_set(ui->eq_label, name);
}
