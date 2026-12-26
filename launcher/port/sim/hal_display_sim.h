#pragma once

#include <stdbool.h>
#include <stdint.h>

/** Save an RGB565 framebuffer as a 24-bit BMP. */
bool sim_save_bmp_rgb565(const char *path, const uint16_t *fb, int w, int h);
