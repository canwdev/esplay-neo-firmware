#include "hal_display.h"

#include <stdbool.h>

#include "hal_display_color.h"
#include "lcd.h"
#include "lvgl.h"

static esp_lcd_panel_handle_t s_panel;
static bool s_inited = false;
static hal_rgb565_contrast_t s_contrast;

void hal_display_init(void) {
  if (s_inited)
    return;
  hal_contrast_lut_build(&s_contrast, 100);
  lcd_init(&s_panel);
  s_inited = true;
}

void hal_display_flush(int x1, int y1, int x2, int y2, uint8_t *rgb565) {
  if (!s_inited)
    return;
  uint32_t count = (uint32_t)((x2 - x1 + 1) * (y2 - y1 + 1));
  if (s_contrast.identity) {
    lv_draw_sw_rgb565_swap(rgb565, count);
  } else {
    uint16_t *px = (uint16_t *)rgb565;
    for (uint32_t i = 0; i < count; i++) {
      uint16_t out = hal_contrast_lut_apply(&s_contrast, px[i]);
      /* The ILI9341 expects big-endian RGB565 bytes over SPI. */
      px[i] = (uint16_t)((out >> 8) | (out << 8));
    }
  }
  lcd_draw(s_panel, x1, y1, x2 + 1, y2 + 1, rgb565);
}

void hal_display_set_brightness(uint8_t pct) {
  lcd_set_brightness(pct);
}

void hal_display_set_contrast(uint8_t pct) {
  hal_contrast_lut_build(&s_contrast, pct);
}

void hal_display_set_power(bool on) {
  lcd_set_power(on);
}
