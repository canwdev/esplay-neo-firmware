#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Pre-shifted RGB565 channel lookup tables for software contrast. */
typedef struct {
  uint16_t r[32];
  uint16_t g[64];
  uint16_t b[32];
  bool identity;
} hal_rgb565_contrast_t;

static inline int hal_contrast_clamp8(int v) {
  if (v < 0)
    return 0;
  if (v > 255)
    return 255;
  return v;
}

static inline int hal_contrast_scale(uint16_t value, int bits, uint8_t pct) {
  int max = (1 << bits) - 1;
  int v8 = (int)(((uint32_t)value * 255u + (uint32_t)(max / 2)) /
                 (uint32_t)max);
  int delta = (v8 - 128) * (int)pct;
  int rounded = delta >= 0 ? (delta + 50) / 100 : (delta - 50) / 100;
  int out8 = hal_contrast_clamp8(128 + rounded);
  return (out8 * max + 127) / 255;
}

static inline void hal_contrast_lut_build(hal_rgb565_contrast_t *lut,
                                          uint8_t pct) {
  if (pct < 50)
    pct = 50;
  if (pct > 200)
    pct = 200;
  lut->identity = (pct == 100);
  if (lut->identity)
    return;

  for (int i = 0; i < 32; i++) {
    int out = hal_contrast_scale((uint16_t)i, 5, pct);
    lut->r[i] = (uint16_t)(out << 11);
    lut->b[i] = (uint16_t)out;
  }
  for (int i = 0; i < 64; i++) {
    int out = hal_contrast_scale((uint16_t)i, 6, pct);
    lut->g[i] = (uint16_t)(out << 5);
  }
}

static inline uint16_t hal_contrast_lut_apply(const hal_rgb565_contrast_t *lut,
                                              uint16_t px) {
  return (uint16_t)(lut->r[(px >> 11) & 0x1F] |
                    lut->g[(px >> 5) & 0x3F] |
                    lut->b[px & 0x1F]);
}
