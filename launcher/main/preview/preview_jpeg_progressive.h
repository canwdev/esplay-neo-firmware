#ifndef PREVIEW_JPEG_PROGRESSIVE_H
#define PREVIEW_JPEG_PROGRESSIVE_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

/* Low-memory preview decoder for progressive (SOF2) JPEG files.
 *
 * Progressive JPEG normally requires buffering all DCT coefficients for the
 * whole image, which is far beyond the ESP32's mapped PSRAM for phone/4K
 * photos. This fallback decodes only the DC scans (one value per 8x8 block)
 * and skips AC scans, producing a 1/8-resolution color preview:
 * e.g. 4096x3072 -> 512x384, then scaled to fit the display.
 *
 * The decoder is intentionally limited to what is needed for preview:
 * baseline SOF0 files are handled by TJPGD in preview_image_decode.c.
 */
bool preview_jpeg_progressive_decode(FILE *file, int32_t max_w, int32_t max_h,
                                     uint16_t **out_pixels, int32_t *out_w,
                                     int32_t *out_h, int32_t *out_src_w,
                                     int32_t *out_src_h);

/* Same low-memory fallback for an in-memory JPEG (also supports unusual
 * baseline SOF0 sampling layouts rejected by TJPGD). */
bool preview_jpeg_progressive_decode_mem(const uint8_t *data, size_t size,
                                         int32_t max_w, int32_t max_h,
                                         uint16_t **out_pixels, int32_t *out_w,
                                         int32_t *out_h, int32_t *out_src_w,
                                         int32_t *out_src_h);

#endif
