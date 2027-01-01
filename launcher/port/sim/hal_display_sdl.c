#include "hal_display.h"
#include "hal_display_color.h"
#include "hal_display_sim.h"

#include <SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static SDL_Window *s_window;
static SDL_Renderer *s_renderer;
static SDL_Texture *s_texture;
static uint16_t *s_fb;
static bool s_inited;
static uint8_t s_brightness = 100;
static hal_rgb565_contrast_t s_contrast;

void hal_display_init(void) {
  if (s_inited)
    return;
  hal_contrast_lut_build(&s_contrast, 100);

  int win_w = HAL_DISPLAY_WIDTH * 2;
  int win_h = HAL_DISPLAY_HEIGHT * 2;
  s_window =
      SDL_CreateWindow("ESPlay Launcher", SDL_WINDOWPOS_CENTERED,
                       SDL_WINDOWPOS_CENTERED, win_w, win_h, SDL_WINDOW_SHOWN);
  if (!s_window)
    return;

  s_renderer = SDL_CreateRenderer(s_window, -1, SDL_RENDERER_ACCELERATED);
  if (!s_renderer)
    return;

  SDL_RenderSetLogicalSize(s_renderer, HAL_DISPLAY_WIDTH, HAL_DISPLAY_HEIGHT);

  s_texture =
      SDL_CreateTexture(s_renderer, SDL_PIXELFORMAT_RGB565,
                        SDL_TEXTUREACCESS_STREAMING, HAL_DISPLAY_WIDTH,
                        HAL_DISPLAY_HEIGHT);
  if (!s_texture)
    return;

  s_fb = (uint16_t *)SDL_malloc(HAL_DISPLAY_WIDTH * HAL_DISPLAY_HEIGHT * 2);
  if (!s_fb)
    return;
  memset(s_fb, 0, HAL_DISPLAY_WIDTH * HAL_DISPLAY_HEIGHT * 2);

  s_inited = true;
}

void hal_display_flush(int x1, int y1, int x2, int y2, uint8_t *rgb565) {
  if (!s_inited || !rgb565 || !s_fb)
    return;

  if (x1 < 0)
    x1 = 0;
  if (y1 < 0)
    y1 = 0;
  if (x2 >= HAL_DISPLAY_WIDTH)
    x2 = HAL_DISPLAY_WIDTH - 1;
  if (y2 >= HAL_DISPLAY_HEIGHT)
    y2 = HAL_DISPLAY_HEIGHT - 1;
  if (x2 < x1 || y2 < y1)
    return;

  int w = x2 - x1 + 1;
  const uint16_t *src = (const uint16_t *)rgb565;
  for (int y = y1; y <= y2; y++) {
    uint16_t *dst = &s_fb[y * HAL_DISPLAY_WIDTH + x1];
    if (s_contrast.identity) {
      memcpy(dst, src, (size_t)w * 2);
    } else {
      for (int x = 0; x < w; x++)
        dst[x] = hal_contrast_lut_apply(&s_contrast, src[x]);
    }
    src += w;
  }

  SDL_UpdateTexture(s_texture, NULL, s_fb, HAL_DISPLAY_WIDTH * 2);
  uint8_t c = (uint8_t)((uint16_t)s_brightness * 255U / 100U);
  SDL_SetTextureColorMod(s_texture, c, c, c);
  SDL_RenderClear(s_renderer);
  SDL_RenderCopy(s_renderer, s_texture, NULL, NULL);
  SDL_RenderPresent(s_renderer);
}

void hal_display_set_brightness(uint8_t pct) {
  if (pct > 100)
    pct = 100;
  s_brightness = pct;
}

void hal_display_set_contrast(uint8_t pct) {
  hal_contrast_lut_build(&s_contrast, pct);
}

void hal_display_set_power(bool on) {
  (void)on;
}

bool sim_save_bmp_rgb565(const char *path, const uint16_t *fb, int w, int h) {
  if (!path || !fb || w <= 0 || h <= 0)
    return false;
  FILE *f = fopen(path, "wb");
  if (!f)
    return false;

  const int row_bytes = w * 3;
  const int row_pad = (4 - (row_bytes & 3)) & 3;
  const uint32_t pixel_bytes = (uint32_t)(row_bytes + row_pad) * (uint32_t)h;
  uint8_t hdr[54] = {0};
  hdr[0] = 'B';
  hdr[1] = 'M';
  hdr[2] = (uint8_t)(54 + pixel_bytes);
  hdr[3] = (uint8_t)((54 + pixel_bytes) >> 8);
  hdr[4] = (uint8_t)((54 + pixel_bytes) >> 16);
  hdr[5] = (uint8_t)((54 + pixel_bytes) >> 24);
  hdr[10] = 54;
  hdr[14] = 40;
  hdr[18] = (uint8_t)w;
  hdr[19] = (uint8_t)(w >> 8);
  hdr[20] = (uint8_t)(w >> 16);
  hdr[21] = (uint8_t)(w >> 24);
  hdr[22] = (uint8_t)h;
  hdr[23] = (uint8_t)(h >> 8);
  hdr[24] = (uint8_t)(h >> 16);
  hdr[25] = (uint8_t)(h >> 24);
  hdr[26] = 1;
  hdr[28] = 24;
  hdr[34] = (uint8_t)pixel_bytes;
  hdr[35] = (uint8_t)(pixel_bytes >> 8);
  hdr[36] = (uint8_t)(pixel_bytes >> 16);
  hdr[37] = (uint8_t)(pixel_bytes >> 24);
  if (fwrite(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
    fclose(f);
    return false;
  }

  uint8_t *row = (uint8_t *)malloc((size_t)row_bytes + (size_t)row_pad);
  if (!row) {
    fclose(f);
    return false;
  }
  for (int y = h - 1; y >= 0; --y) {
    const uint16_t *src = fb + (size_t)y * (size_t)w;
    for (int x = 0; x < w; ++x) {
      uint16_t v = src[x];
      uint8_t r = (uint8_t)(((v >> 11) & 0x1F) * 255 / 31);
      uint8_t g = (uint8_t)(((v >> 5) & 0x3F) * 255 / 63);
      uint8_t b = (uint8_t)((v & 0x1F) * 255 / 31);
      row[x * 3 + 0] = b;
      row[x * 3 + 1] = g;
      row[x * 3 + 2] = r;
    }
    memset(row + row_bytes, 0, (size_t)row_pad);
    if (fwrite(row, 1, (size_t)(row_bytes + row_pad), f) !=
        (size_t)(row_bytes + row_pad)) {
      free(row);
      fclose(f);
      return false;
    }
  }
  free(row);
  fclose(f);
  return true;
}
