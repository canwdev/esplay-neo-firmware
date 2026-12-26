#ifndef PREVIEW_IMAGE_DECODE_H
#define PREVIEW_IMAGE_DECODE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define IMAGE_DECODE_MAX_WIDTH   640
#define IMAGE_DECODE_MAX_HEIGHT  480

typedef enum {
  IMAGE_KIND_NONE = 0,
  IMAGE_KIND_BMP,
  IMAGE_KIND_JPEG,
  IMAGE_KIND_PNG,
  IMAGE_KIND_GIF,
} image_kind_t;

typedef struct {
  uint16_t *pixels;
  int32_t width;
  int32_t height;
  int32_t source_width;
  int32_t source_height;
  image_kind_t kind;
  int32_t frame_delay_ms;
  void *gif;
  uint8_t *gif_buffer;
  uint8_t *gif_alloc;
} image_document_t;

image_kind_t image_kind_for_path(const char *path);

/** Initialize decode-time synchronization and LVGL draw-buffer handlers.
 * Call once on the UI thread before any image decode. */
void image_decode_init(void);

/* Decode a JPEG/PNG image into an RGB565 buffer, or open a GIF and decode its
 * first frame. The decoded buffer is capped to max_w x max_h while preserving
 * aspect ratio. GIF canvas dimensions are preserved (bounded by the decoder and
 * memory checks). On success doc owns all allocated memory and must be released
 * with image_document_release(). */
bool image_document_open(const char *path, image_kind_t kind, int32_t max_w,
                         int32_t max_h, image_document_t *doc);

/* Coalesce a PNG's IDAT chunks in-place into a single IDAT so that large
 * embedded covers can be streamed/decoded with minimal RAM. */
bool image_png_make_single_idat(uint8_t *data, size_t size, size_t *out_size);

/* Decode an in-memory JPEG/PNG image (e.g. ID3 APIC cover art). */
bool image_document_open_mem(const uint8_t *data, size_t size,
                             image_kind_t kind, int32_t max_w, int32_t max_h,
                             image_document_t *doc);

/* Decode the next GIF frame into doc->pixels and return its delay in ms. */
bool image_document_next_gif_frame(image_document_t *doc, int32_t *delay_ms);

void image_document_release(image_document_t *doc);

#endif
