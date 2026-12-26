#include "ui_font.h"

LV_FONT_DECLARE(ui_font_esplayfont);
LV_FONT_DECLARE(lv_font_montserrat_14);
LV_FONT_DECLARE(lv_font_montserrat_28);

/* Pixel font metrics: line_height=15, base_line=4 (baseline at 11px).
 * Montserrat 14: line_height=16, base_line=3 (baseline at 13px).
 * When a symbol falls back to Montserrat inside pixel-font text, it is drawn
 * ~2px too high; icon-only labels using Montserrat directly sit ~1px high.
 * Wrap Montserrat with adjusted glyph offsets for both cases. */
static lv_font_t s_default_font;
static lv_font_t s_symbol_font;
static lv_font_t s_fallback_font;
static bool s_fonts_ready;

static bool ui_font_glyph_shift(const lv_font_t *base, lv_font_glyph_dsc_t *dsc,
                                uint32_t letter, uint32_t letter_next,
                                int16_t down_px) {
  if (!base->get_glyph_dsc)
    return false;
  if (!base->get_glyph_dsc(base, dsc, letter, letter_next))
    return false;
  /* Drawing uses y = baseline - box_h - ofs_y; decreasing ofs_y moves down. */
  dsc->ofs_y = (int16_t)(dsc->ofs_y - down_px);
  return true;
}

static bool ui_font_glyph_down1(const lv_font_t *font, lv_font_glyph_dsc_t *dsc,
                                uint32_t letter, uint32_t letter_next) {
  (void)font;
  return ui_font_glyph_shift(&lv_font_montserrat_14, dsc, letter, letter_next, 1);
}

static bool ui_font_glyph_down2(const lv_font_t *font, lv_font_glyph_dsc_t *dsc,
                                uint32_t letter, uint32_t letter_next) {
  (void)font;
  return ui_font_glyph_shift(&lv_font_montserrat_14, dsc, letter, letter_next, 2);
}

static void ui_fonts_ensure(void) {
  if (s_fonts_ready)
    return;
  s_default_font = ui_font_esplayfont;
  s_fallback_font = lv_font_montserrat_14;
  s_fallback_font.get_glyph_dsc = ui_font_glyph_down2;
  s_default_font.fallback = &s_fallback_font;
  s_symbol_font = lv_font_montserrat_14;
  s_symbol_font.get_glyph_dsc = ui_font_glyph_down1;
  s_fonts_ready = true;
}

const lv_font_t *ui_font_default(void) {
  ui_fonts_ensure();
  return &s_default_font;
}

const lv_font_t *ui_font_builtin(void) {
  ui_fonts_ensure();
  return &s_symbol_font;
}

const lv_font_t *ui_font_icon(void) { return &lv_font_montserrat_28; }

void ui_font_apply_display(lv_display_t *disp) {
#if LV_USE_THEME_DEFAULT
  if (lv_theme_default_is_inited())
    lv_theme_default_deinit();
  lv_display_set_theme(
      disp, lv_theme_default_init(disp, lv_palette_main(LV_PALETTE_BLUE),
                                  lv_palette_main(LV_PALETTE_RED),
                                  LV_THEME_DEFAULT_DARK, ui_font_default()));
#endif
}
