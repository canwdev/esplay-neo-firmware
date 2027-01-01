#include "preview_image_decode.h"
#include "preview_jpeg_progressive.h"

#include "platform_log.h"
#include "platform_mem.h"
#include "platform_thread.h"

#ifdef TARGET_SIM
#include "sim_compat.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "libs/tjpgd/tjpgd.h"
#include "libs/gif/AnimatedGIF/src/AnimatedGIF.h"

#ifdef ESP_PLATFORM
#include "esp_pm.h"
#include "miniz.h"
#endif

/* Decode-only lodepng compiled into this translation unit with PSRAM-friendly
 * allocators. This avoids modifying the managed LVGL component and keeps the
 * decoder's large RGBA buffers out of internal RAM. */
#define LODEPNG_NO_COMPILE_ALLOCATORS
#define LODEPNG_NO_COMPILE_ENCODER
#define LODEPNG_NO_COMPILE_DISK
#define LODEPNG_NO_COMPILE_CPP
/* LVGL's vendored lodepng.h is wrapped in LV_USE_LODEPNG. This translation
 * unit compiles the decoder directly with custom PSRAM allocators, without
 * enabling LVGL's own lodepng decoder (which uses lv_malloc). */
#undef LV_USE_LODEPNG
#define LV_USE_LODEPNG 1
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "../../managed_components/lvgl__lvgl/src/libs/lodepng/lodepng.c"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

void *lodepng_malloc(size_t size) {
  return platform_malloc_prefer_psram(size);
}

void *lodepng_realloc(void *ptr, size_t new_size) {
  return realloc(ptr, new_size);
}

void lodepng_free(void *ptr) {
  platform_free(ptr);
}

static const char *TAG = "preview_image";

#define IMAGE_JPEG_WORK_POOL_BYTES 4096u
#define IMAGE_PNG_MAX_FILE_BYTES   (4u * 1024u * 1024u)
#define IMAGE_PNG_MAX_SOURCE_PIXELS 500000u
#define IMAGE_GIF_MAX_FILE_BYTES   (2u * 1024u * 1024u)
#define IMAGE_GIF_MAX_PIXELS       320000u
#define IMAGE_DECODE_MEM_RESERVE   (256u * 1024u)
#define IMAGE_GIF_DEFAULT_DELAY_MS 100

typedef struct {
  FILE *file;
  const uint8_t *mem;
  size_t mem_len;
  size_t mem_pos;
  uint16_t *dst;
  int32_t src_w;
  int32_t src_h;
  int32_t dst_w;
  int32_t dst_h;
} jpeg_decode_ctx_t;

image_kind_t image_kind_for_path(const char *path) {
  if (!path)
    return IMAGE_KIND_NONE;
  const char *dot = strrchr(path, '.');
  if (!dot)
    return IMAGE_KIND_NONE;
  if (strcasecmp(dot, ".bmp") == 0)
    return IMAGE_KIND_BMP;
  if (strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0)
    return IMAGE_KIND_JPEG;
  if (strcasecmp(dot, ".png") == 0)
    return IMAGE_KIND_PNG;
  if (strcasecmp(dot, ".gif") == 0)
    return IMAGE_KIND_GIF;
  return IMAGE_KIND_NONE;
}

static FILE *image_fopen(const char *path, const char *mode) {
#ifdef TARGET_SIM
  unsigned long winerr = 0;
  FILE *f = sim_fopen_utf8(path, mode, &winerr);
  if (!f) {
    platform_log(PLATFORM_LOG_ERROR, TAG, "fopen failed: %s (winerr=%lu)",
                 path, winerr);
  }
  return f;
#else
  FILE *f = fopen(path, mode);
  if (!f)
    platform_log(PLATFORM_LOG_ERROR, TAG, "fopen failed: %s", path);
  return f;
#endif
}

static uint64_t image_measure_file_size(FILE *f) {
  if (!f)
    return 0;
  long cur = ftell(f);
  if (cur < 0)
    cur = 0;
  if (fseek(f, 0, SEEK_END) != 0)
    return 0;
  long end = ftell(f);
  if (end < 0)
    end = 0;
  if (fseek(f, cur, SEEK_SET) != 0)
    return 0;
  return (uint64_t)end;
}

static bool image_read_file_all(FILE *f, uint8_t *buf, size_t size) {
  if (size == 0)
    return true;
  if (fseek(f, 0, SEEK_SET) != 0)
    return false;
  size_t got = 0;
  while (got < size) {
    size_t n = fread(buf + got, 1, size - got, f);
    if (n == 0)
      break;
    got += n;
  }
  return got == size;
}

static bool image_memory_ok(uint64_t total_need, uint64_t largest_alloc) {
#ifdef TARGET_SIM
  (void)total_need;
  (void)largest_alloc;
  return true;
#else
  /* Allocations prefer PSRAM, so check the combined 8-bit heap rather than
   * only the default (internal DRAM) heap returned by platform_free_heap(). */
  return (uint64_t)platform_free_heap_all() >= total_need &&
         (uint64_t)platform_largest_free_block() >= largest_alloc;
#endif
}

static void *image_draw_buf_malloc(size_t size, lv_color_format_t color_format) {
  (void)color_format;
  return platform_malloc_prefer_psram(size);
}

static void image_draw_buf_free(void *buf) {
  platform_free(buf);
}

static void image_ensure_image_cache_handlers(void) {
  static bool inited;
  if (inited)
    return;
  /* lodepng returns an LVGL draw buffer for the decoded ARGB8888 image.
   * Route that large buffer to PSRAM instead of LVGL's default heap. */
  lv_draw_buf_handlers_init(lv_draw_buf_get_image_handlers(),
                            image_draw_buf_malloc, image_draw_buf_free, NULL,
                            NULL, NULL, NULL, NULL);
  inited = true;
}

static void *s_decode_mutex;
#ifdef ESP_PLATFORM
static esp_pm_lock_handle_t s_decode_pm_lock;
#endif

static bool image_perf_lock_acquire(void) {
#ifdef ESP_PLATFORM
  return s_decode_pm_lock &&
         esp_pm_lock_acquire(s_decode_pm_lock) == ESP_OK;
#else
  return false;
#endif
}

static void image_perf_lock_release(bool acquired) {
#ifdef ESP_PLATFORM
  if (acquired)
    (void)esp_pm_lock_release(s_decode_pm_lock);
#else
  (void)acquired;
#endif
}

void image_decode_init(void) {
  if (!s_decode_mutex)
    s_decode_mutex = platform_mutex_create();
#ifdef ESP_PLATFORM
  if (!s_decode_pm_lock) {
    esp_err_t err = esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "image_decode",
                                       &s_decode_pm_lock);
    if (err != ESP_OK)
      platform_log(PLATFORM_LOG_WARN, TAG, "CPU frequency lock unavailable: %s",
                   esp_err_to_name(err));
  }
#endif
  image_ensure_image_cache_handlers();
}

static void image_fit_dimensions(int32_t src_w, int32_t src_h, int32_t max_w,
                                 int32_t max_h, int32_t *dst_w,
                                 int32_t *dst_h) {
  int32_t w = src_w;
  int32_t h = src_h;
  if (src_w > max_w || src_h > max_h) {
    if ((int64_t)src_w * (int64_t)max_h >=
        (int64_t)src_h * (int64_t)max_w) {
      w = max_w;
      h = (int32_t)(((int64_t)src_h * (int64_t)max_w + src_w / 2) / src_w);
    } else {
      h = max_h;
      w = (int32_t)(((int64_t)src_w * (int64_t)max_h + src_h / 2) / src_h);
    }
  }
  if (w < 1)
    w = 1;
  if (h < 1)
    h = 1;
  if (w > max_w)
    w = max_w;
  if (h > max_h)
    h = max_h;
  *dst_w = w;
  *dst_h = h;
}

static inline uint16_t image_rgb565(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((uint16_t)(r & 0xF8) << 8) |
                    ((uint16_t)(g & 0xFC) << 3) | (uint16_t)(b >> 3));
}

/* ------------------------------------------------------------------- JPEG */

static size_t jpeg_input_cb(JDEC *jd, uint8_t *buff, size_t ndata) {
  jpeg_decode_ctx_t *ctx = (jpeg_decode_ctx_t *)jd->device;
  if (!ctx)
    return 0;
  if (ctx->mem) {
    size_t remain = ctx->mem_len > ctx->mem_pos ? ctx->mem_len - ctx->mem_pos : 0;
    if (ndata > remain)
      ndata = remain;
    if (ndata == 0)
      return 0;
    if (buff)
      memcpy(buff, ctx->mem + ctx->mem_pos, ndata);
    ctx->mem_pos += ndata;
    return ndata;
  }
  if (!ctx->file)
    return 0;
  if (buff)
    return fread(buff, 1, ndata, ctx->file);
  if (fseek(ctx->file, (long)ndata, SEEK_CUR) != 0)
    return 0;
  return ndata;
}

static int jpeg_output_cb(JDEC *jd, void *bitmap, JRECT *rect) {
  jpeg_decode_ctx_t *ctx = (jpeg_decode_ctx_t *)jd->device;
  if (!ctx || !ctx->dst || !bitmap)
    return 0;

  int32_t rw = (int32_t)rect->right - (int32_t)rect->left + 1;
  int32_t rh = (int32_t)rect->bottom - (int32_t)rect->top + 1;
  if (rw <= 0 || rh <= 0)
    return 1;

  /* Target pixels whose nearest source sample falls in this MCU rectangle. */
  int32_t dx0 = (int32_t)(((int64_t)rect->left * ctx->dst_w +
                           ctx->src_w - 1) / ctx->src_w);
  int32_t dx1 = (int32_t)(((int64_t)(rect->right + 1) * ctx->dst_w +
                           ctx->src_w - 1) / ctx->src_w);
  int32_t dy0 = (int32_t)(((int64_t)rect->top * ctx->dst_h +
                           ctx->src_h - 1) / ctx->src_h);
  int32_t dy1 = (int32_t)(((int64_t)(rect->bottom + 1) * ctx->dst_h +
                           ctx->src_h - 1) / ctx->src_h);
  if (dx0 < 0)
    dx0 = 0;
  if (dy0 < 0)
    dy0 = 0;
  if (dx1 > ctx->dst_w)
    dx1 = ctx->dst_w;
  if (dy1 > ctx->dst_h)
    dy1 = ctx->dst_h;
  if (dx0 >= dx1 || dy0 >= dy1)
    return 1;

  const uint8_t *src = (const uint8_t *)bitmap;
  for (int32_t dy = dy0; dy < dy1; ++dy) {
    int32_t sy = (int32_t)(((int64_t)dy * ctx->src_h) / ctx->dst_h) -
                 (int32_t)rect->top;
    if (sy < 0)
      sy = 0;
    else if (sy >= rh)
      sy = rh - 1;
    const uint8_t *srow = src + (size_t)sy * (size_t)rw * 3u;
    uint16_t *drow = ctx->dst + (size_t)dy * (size_t)ctx->dst_w;
    for (int32_t dx = dx0; dx < dx1; ++dx) {
      int32_t sx = (int32_t)(((int64_t)dx * ctx->src_w) / ctx->dst_w) -
                   (int32_t)rect->left;
      if (sx < 0)
        sx = 0;
      else if (sx >= rw)
        sx = rw - 1;
      const uint8_t *p = srow + (size_t)sx * 3u;
      /* TJPGD outputs BGR888 here (JD_FORMAT 0). */
      drow[dx] = image_rgb565(p[2], p[1], p[0]);
    }
  }
  return 1;
}

static bool image_decode_jpeg_prepared(JDEC *jd, jpeg_decode_ctx_t *ctx,
                                       int32_t max_w, int32_t max_h,
                                       image_document_t *doc,
                                       const char *label) {
  ctx->src_w = (int32_t)jd->width;
  ctx->src_h = (int32_t)jd->height;
  if (ctx->src_w <= 0 || ctx->src_h <= 0) {
    platform_log(PLATFORM_LOG_WARN, TAG, "invalid jpeg size: %s", label);
    return false;
  }
  image_fit_dimensions(ctx->src_w, ctx->src_h, max_w, max_h, &ctx->dst_w,
                       &ctx->dst_h);
  size_t pixels_count = (size_t)ctx->dst_w * (size_t)ctx->dst_h;
  ctx->dst = (uint16_t *)platform_malloc_prefer_psram(
      pixels_count * sizeof(uint16_t));
  if (!ctx->dst) {
    platform_log(PLATFORM_LOG_ERROR, TAG,
                 "jpeg target alloc failed %dx%d -> %dx%d free=%lu",
                 (int)ctx->src_w, (int)ctx->src_h, (int)ctx->dst_w,
                 (int)ctx->dst_h, (unsigned long)platform_free_heap());
    return false;
  }
  JRESULT rc = jd_decomp(jd, jpeg_output_cb, 0);
  if (rc != JDR_OK) {
    platform_log(PLATFORM_LOG_WARN, TAG, "jpeg decode failed rc=%d: %s",
                 (int)rc, label);
    platform_free(ctx->dst);
    return false;
  }
  memset(doc, 0, sizeof(*doc));
  doc->pixels = ctx->dst;
  doc->width = ctx->dst_w;
  doc->height = ctx->dst_h;
  doc->source_width = ctx->src_w;
  doc->source_height = ctx->src_h;
  doc->kind = IMAGE_KIND_JPEG;
  doc->frame_delay_ms = 0;
  platform_log(PLATFORM_LOG_INFO, TAG,
               "jpeg %dx%d -> %dx%d: %s", (int)ctx->src_w, (int)ctx->src_h,
               (int)ctx->dst_w, (int)ctx->dst_h, label);
  return true;
}

static bool image_open_jpeg(const char *path, int32_t max_w, int32_t max_h,
                            image_document_t *doc) {
  FILE *file = image_fopen(path, "rb");
  if (!file)
    return false;

  uint8_t *pool = (uint8_t *)platform_malloc(IMAGE_JPEG_WORK_POOL_BYTES);
  if (!pool) {
    platform_log(PLATFORM_LOG_ERROR, TAG, "jpeg work pool alloc failed");
    fclose(file);
    return false;
  }

  jpeg_decode_ctx_t ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.file = file;

  JDEC jd;
  JRESULT rc = jd_prepare(&jd, jpeg_input_cb, pool,
                          IMAGE_JPEG_WORK_POOL_BYTES, &ctx);
  if (rc != JDR_OK) {
    platform_free(pool);
    if (rc == JDR_FMT3) {
      /* Progressive JPEG (SOF2) or unsupported sampling: try the low-memory
       * DC-only progressive preview fallback (1/8 resolution). */
      uint16_t *pixels = NULL;
      int32_t dst_w = 0, dst_h = 0, src_w = 0, src_h = 0;
      if (preview_jpeg_progressive_decode(file, max_w, max_h, &pixels,
                                          &dst_w, &dst_h, &src_w, &src_h)) {
        fclose(file);
        memset(doc, 0, sizeof(*doc));
        doc->pixels = pixels;
        doc->width = dst_w;
        doc->height = dst_h;
        doc->source_width = src_w;
        doc->source_height = src_h;
        doc->kind = IMAGE_KIND_JPEG;
        doc->frame_delay_ms = 0;
        platform_log(PLATFORM_LOG_INFO, TAG,
                     "jpeg progressive (DC preview) %dx%d -> %dx%d: %s",
                     (int)src_w, (int)src_h, (int)dst_w, (int)dst_h, path);
        return true;
      }
    }
    platform_log(PLATFORM_LOG_WARN, TAG,
                 "jpeg prepare failed rc=%d (progressive/corrupt?): %s",
                 (int)rc, path);
    fclose(file);
    return false;
  }

  bool ok = image_decode_jpeg_prepared(&jd, &ctx, max_w, max_h, doc, path);
  platform_free(pool);
  fclose(file);
  return ok;
}

static bool image_open_jpeg_mem(const uint8_t *data, size_t len, int32_t max_w,
                                int32_t max_h, image_document_t *doc) {
  if (!data || len == 0)
    return false;
  uint8_t *pool = (uint8_t *)platform_malloc(IMAGE_JPEG_WORK_POOL_BYTES);
  if (!pool) {
    platform_log(PLATFORM_LOG_ERROR, TAG, "jpeg work pool alloc failed");
    return false;
  }
  jpeg_decode_ctx_t ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.mem = data;
  ctx.mem_len = len;
  JDEC jd;
  JRESULT rc = jd_prepare(&jd, jpeg_input_cb, pool,
                          IMAGE_JPEG_WORK_POOL_BYTES, &ctx);
  if (rc != JDR_OK) {
    platform_free(pool);
    if (rc == JDR_FMT3) {
      uint16_t *pixels = NULL;
      int32_t dst_w = 0, dst_h = 0, src_w = 0, src_h = 0;
      if (preview_jpeg_progressive_decode_mem(data, len, max_w, max_h,
                                              &pixels, &dst_w, &dst_h, &src_w,
                                              &src_h)) {
        memset(doc, 0, sizeof(*doc));
        doc->pixels = pixels;
        doc->width = dst_w;
        doc->height = dst_h;
        doc->source_width = src_w;
        doc->source_height = src_h;
        doc->kind = IMAGE_KIND_JPEG;
        platform_log(PLATFORM_LOG_INFO, TAG,
                     "embedded jpeg fallback %dx%d -> %dx%d", (int)src_w,
                     (int)src_h, (int)dst_w, (int)dst_h);
        return true;
      }
    }
    platform_log(PLATFORM_LOG_WARN, TAG,
                 "embedded jpeg prepare failed rc=%d", (int)rc);
    return false;
  }
  bool ok = image_decode_jpeg_prepared(&jd, &ctx, max_w, max_h, doc,
                                       "embedded jpeg");
  platform_free(pool);
  return ok;
}

/* -------------------------------------------------------------------- PNG */

static uint32_t image_be32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static bool image_open_png(const char *path, int32_t max_w, int32_t max_h,
                           image_document_t *doc) {
  FILE *file = image_fopen(path, "rb");
  if (!file)
    return false;

  uint64_t file_size = image_measure_file_size(file);
  if (file_size < 29 || file_size > IMAGE_PNG_MAX_FILE_BYTES) {
    platform_log(PLATFORM_LOG_WARN, TAG, "png bad file size=%llu: %s",
                 (unsigned long long)file_size, path);
    fclose(file);
    return false;
  }

  uint8_t header[29];
  if (!image_read_file_all(file, header, sizeof(header))) {
    platform_log(PLATFORM_LOG_WARN, TAG, "png short header: %s", path);
    fclose(file);
    return false;
  }
  static const uint8_t png_sig[8] = {0x89, 0x50, 0x4e, 0x47,
                                     0x0d, 0x0a, 0x1a, 0x0a};
  if (memcmp(header, png_sig, sizeof(png_sig)) != 0 ||
      memcmp(header + 12, "IHDR", 4) != 0) {
    platform_log(PLATFORM_LOG_WARN, TAG, "not a png file: %s", path);
    fclose(file);
    return false;
  }

  uint32_t src_w = image_be32(header + 16);
  uint32_t src_h = image_be32(header + 20);
  uint32_t color_type = header[25];
  uint64_t src_pixels = (uint64_t)src_w * (uint64_t)src_h;
  if (src_w == 0 || src_h == 0 ||
      src_w > 65535u || src_h > 65535u ||
      src_pixels > IMAGE_PNG_MAX_SOURCE_PIXELS) {
    platform_log(PLATFORM_LOG_WARN, TAG,
                 "png too large %ux%u (max %u px): %s", (unsigned)src_w,
                 (unsigned)src_h, (unsigned)IMAGE_PNG_MAX_SOURCE_PIXELS,
                 path);
    fclose(file);
    return false;
  }

  int32_t dst_w = 0;
  int32_t dst_h = 0;
  image_fit_dimensions((int32_t)src_w, (int32_t)src_h, max_w, max_h, &dst_w,
                       &dst_h);
  uint64_t dst_pixels = (uint64_t)dst_w * (uint64_t)dst_h;
  uint64_t rgba_bytes = src_pixels * 4u;
  uint64_t dst_bytes = dst_pixels * 2u;
  /* Peak decode memory includes our file copy, lodepng's IDAT copy,
   * decompressed scanlines and the ARGB8888/ZLIB work buffers. */
  uint64_t decode_peak = rgba_bytes * ((color_type == 6u) ? 2u : 3u);
  uint64_t total_need = file_size * 2u + decode_peak + dst_bytes +
                        IMAGE_DECODE_MEM_RESERVE;
  uint64_t largest_need = file_size;
  if (rgba_bytes > largest_need)
    largest_need = rgba_bytes;
  if (dst_bytes > largest_need)
    largest_need = dst_bytes;
  if (!image_memory_ok(total_need, largest_need)) {
    platform_log(PLATFORM_LOG_WARN, TAG,
                 "png rejected by memory need=%llu free=%lu %ux%u file=%llu: %s",
                 (unsigned long long)total_need,
                 (unsigned long)platform_free_heap(), (unsigned)src_w,
                 (unsigned)src_h, (unsigned long long)file_size, path);
    fclose(file);
    return false;
  }

  uint8_t *file_buf =
      (uint8_t *)platform_malloc_prefer_psram((size_t)file_size);
  if (!file_buf) {
    platform_log(PLATFORM_LOG_ERROR, TAG, "png file alloc failed: %s", path);
    fclose(file);
    return false;
  }
  if (!image_read_file_all(file, file_buf, (size_t)file_size)) {
    platform_log(PLATFORM_LOG_WARN, TAG, "png read failed: %s", path);
    platform_free(file_buf);
    fclose(file);
    return false;
  }
  fclose(file);

  image_ensure_image_cache_handlers();
  unsigned out_w = 0;
  unsigned out_h = 0;
  lv_draw_buf_t *decoded = NULL;
  unsigned err = lodepng_decode32((unsigned char **)&decoded, &out_w, &out_h,
                                  file_buf, (size_t)file_size);
  platform_free(file_buf);
  if (err != 0 || !decoded) {
    platform_log(PLATFORM_LOG_WARN, TAG, "png decode failed err=%u (%s): %s",
                 err, lodepng_error_text(err), path);
    if (decoded)
      lv_draw_buf_destroy(decoded);
    return false;
  }
  if ((uint32_t)out_w != src_w || (uint32_t)out_h != src_h ||
      decoded->header.w != src_w || decoded->header.h != src_h ||
      decoded->data_size < rgba_bytes || !decoded->data) {
    platform_log(PLATFORM_LOG_WARN, TAG, "png size mismatch: %s", path);
    lv_draw_buf_destroy(decoded);
    return false;
  }

  uint16_t *dst = (uint16_t *)platform_malloc_prefer_psram(
      (size_t)dst_pixels * sizeof(uint16_t));
  if (!dst) {
    platform_log(PLATFORM_LOG_ERROR, TAG, "png target alloc failed: %s", path);
    lv_draw_buf_destroy(decoded);
    return false;
  }

  /* lodepng_decode32 returns RGBA8888 bytes in decoded->data. */
  const uint8_t *rgba = decoded->data;
  for (int32_t dy = 0; dy < dst_h; ++dy) {
    int32_t sy = (int32_t)(((int64_t)dy * (int64_t)src_h) / dst_h);
    const uint8_t *srow = rgba + (size_t)sy * (size_t)src_w * 4u;
    uint16_t *drow = dst + (size_t)dy * (size_t)dst_w;
    for (int32_t dx = 0; dx < dst_w; ++dx) {
      int32_t sx = (int32_t)(((int64_t)dx * (int64_t)src_w) / dst_w);
      const uint8_t *p = srow + (size_t)sx * 4u;
      uint8_t a = p[3];
      uint8_t r = p[0];
      uint8_t g = p[1];
      uint8_t b = p[2];
      if (a != 255) {
        /* Composite alpha over black, matching the viewer background. */
        r = (uint8_t)(((unsigned)r * (unsigned)a) / 255u);
        g = (uint8_t)(((unsigned)g * (unsigned)a) / 255u);
        b = (uint8_t)(((unsigned)b * (unsigned)a) / 255u);
      }
      drow[dx] = image_rgb565(r, g, b);
    }
  }
  lv_draw_buf_destroy(decoded);

  memset(doc, 0, sizeof(*doc));
  doc->pixels = dst;
  doc->width = dst_w;
  doc->height = dst_h;
  doc->source_width = (int32_t)src_w;
  doc->source_height = (int32_t)src_h;
  doc->kind = IMAGE_KIND_PNG;
  doc->frame_delay_ms = 0;
  platform_log(PLATFORM_LOG_INFO, TAG,
               "png %ux%u -> %dx%d: %s", (unsigned)src_w, (unsigned)src_h,
               dst_w, dst_h, path);
  return true;
}


static uint32_t image_png_crc32(uint32_t crc, const uint8_t *data, size_t len) {
  static uint32_t table[256];
  static bool table_ready = false;
  if (!table_ready) {
    for (uint32_t n = 0; n < 256; n++) {
      uint32_t c = n;
      for (int k = 0; k < 8; k++)
        c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
      table[n] = c;
    }
    table_ready = true;
  }
  for (size_t i = 0; i < len; i++)
    crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
  return crc;
}

bool image_png_make_single_idat(uint8_t *data, size_t size, size_t *out_size) {
  if (!data || size < 33 || !out_size)
    return false;
  static const uint8_t png_sig[8] = {0x89, 0x50, 0x4e, 0x47,
                                     0x0d, 0x0a, 0x1a, 0x0a};
  if (memcmp(data, png_sig, 8) != 0 || memcmp(data + 12, "IHDR", 4) != 0)
    return false;

  /* Count IDAT chunks first: if there is only one, keep the file untouched. */
  size_t pos = 33;
  int idat_count = 0;
  uint64_t total_payload = 0;
  while (pos + 12 <= size) {
    uint32_t len = image_be32(data + pos);
    if (len > size - pos - 12)
      return false;
    if (memcmp(data + pos + 4, "IDAT", 4) == 0) {
      idat_count++;
      total_payload += len;
    } else if (memcmp(data + pos + 4, "IEND", 4) == 0) {
      break;
    }
    pos += 12 + (size_t)len;
  }
  if (idat_count == 0)
    return false;
  if (idat_count == 1) {
    *out_size = size;
    return true;
  }
  if (total_payload > (uint64_t)size)
    return false;

  /* Compact all IDAT chunks in-place after IHDR. Destination stays behind
   * source, so sequential memmove is safe. */
  pos = 33;
  size_t dst = 41; /* 8 sig + 25 IHDR + 8 IDAT header */
  uint32_t crc = 0xFFFFFFFFu;
  const uint8_t idat_type[4] = {'I', 'D', 'A', 'T'};
  crc = image_png_crc32(crc, idat_type, 4);
  while (pos + 12 <= size) {
    uint32_t len = image_be32(data + pos);
    if (len > size - pos - 12)
      return false;
    const uint8_t *type = data + pos + 4;
    if (memcmp(type, "IDAT", 4) == 0) {
      const uint8_t *src = data + pos + 8;
      memmove(data + dst, src, len);
      crc = image_png_crc32(crc, data + dst, len);
      dst += len;
    } else if (memcmp(type, "IEND", 4) == 0) {
      break;
    }
    pos += 12 + (size_t)len;
  }
  if (dst + 16 > size)
    return false;
  uint32_t plen = (uint32_t)(dst - 41);
  data[33] = (uint8_t)(plen >> 24);
  data[34] = (uint8_t)(plen >> 16);
  data[35] = (uint8_t)(plen >> 8);
  data[36] = (uint8_t)plen;
  memcpy(data + 37, "IDAT", 4);
  crc = ~crc;
  data[dst + 0] = (uint8_t)(crc >> 24);
  data[dst + 1] = (uint8_t)(crc >> 16);
  data[dst + 2] = (uint8_t)(crc >> 8);
  data[dst + 3] = (uint8_t)crc;
  dst += 4;
  static const uint8_t iend[12] = {0, 0, 0, 0, 'I', 'E', 'N', 'D',
                                   0xAE, 0x42, 0x60, 0x82};
  memcpy(data + dst, iend, sizeof(iend));
  dst += sizeof(iend);
  *out_size = dst;
  return true;
}

typedef struct {
  const uint8_t *row_prev;
  uint8_t *prev_buf;
  uint8_t *cur_buf;
  uint8_t *dst;
  int32_t src_w;
  int32_t src_h;
  int32_t dst_w;
  int32_t dst_h;
  int32_t channels;
  uint8_t color_type;
  size_t row_bytes;
  size_t row_fill;
  int32_t y;
  int32_t next_dy;
} png_thumb_ctx_t;

static inline uint8_t png_paeth(uint8_t a, uint8_t b, uint8_t c) {
  int p = (int)a + (int)b - (int)c;
  int pa = p >= a ? p - a : a - p;
  int pb = p >= b ? p - b : b - p;
  int pc = p >= c ? p - c : c - p;
  if (pa <= pb && pa <= pc)
    return a;
  if (pb <= pc)
    return b;
  return c;
}

static bool png_thumb_process_row(png_thumb_ctx_t *c) {
  uint8_t filter = c->cur_buf[0];
  uint8_t *cur = c->cur_buf + 1;
  const uint8_t *prev = c->prev_buf + 1;
  size_t bpp = (size_t)c->channels;
  size_t n = c->row_bytes;
  if (filter == 1) {
    for (size_t i = bpp; i < n; i++)
      cur[i] = (uint8_t)(cur[i] + cur[i - bpp]);
  } else if (filter == 2) {
    for (size_t i = 0; i < n; i++)
      cur[i] = (uint8_t)(cur[i] + prev[i]);
  } else if (filter == 3) {
    for (size_t i = 0; i < n; i++) {
      uint8_t left = (i >= bpp) ? cur[i - bpp] : 0;
      cur[i] = (uint8_t)(cur[i] + (((unsigned)left + prev[i]) >> 1));
    }
  } else if (filter == 4) {
    for (size_t i = 0; i < n; i++) {
      uint8_t left = (i >= bpp) ? cur[i - bpp] : 0;
      uint8_t up_left = (i >= bpp) ? prev[i - bpp] : 0;
      cur[i] = (uint8_t)(cur[i] + png_paeth(left, prev[i], up_left));
    }
  } else if (filter != 0) {
    return false;
  }

  while (c->next_dy < c->dst_h &&
         (int64_t)c->y * c->dst_h / c->src_h == c->next_dy) {
    uint16_t *drow = (uint16_t *)(c->dst + (size_t)c->next_dy *
                                              (size_t)c->dst_w * 2u);
    for (int32_t dx = 0; dx < c->dst_w; dx++) {
      int32_t sx = (int32_t)(((int64_t)dx * c->src_w) / c->dst_w);
      const uint8_t *p = cur + (size_t)sx * (size_t)c->channels;
      uint8_t r, g, b, a = 255;
      if (c->color_type == 6) {
        r = p[0]; g = p[1]; b = p[2]; a = p[3];
      } else if (c->color_type == 2) {
        r = p[0]; g = p[1]; b = p[2];
      } else if (c->color_type == 4) {
        r = g = b = p[0]; a = p[1];
      } else {
        r = g = b = p[0];
      }
      if (a != 255) {
        r = (uint8_t)(((unsigned)r * (unsigned)a) / 255u);
        g = (uint8_t)(((unsigned)g * (unsigned)a) / 255u);
        b = (uint8_t)(((unsigned)b * (unsigned)a) / 255u);
      }
      drow[dx] = image_rgb565(r, g, b);
    }
    c->next_dy++;
  }
  return true;
}

static bool png_thumb_feed(png_thumb_ctx_t *c, const uint8_t *buf, size_t len) {
  while (len > 0) {
    if (c->y >= c->src_h)
      return true;
    size_t need = c->row_bytes + 1 - c->row_fill;
    size_t take = len < need ? len : need;
    memcpy(c->cur_buf + c->row_fill, buf, take);
    c->row_fill += take;
    buf += take;
    len -= take;
    if (c->row_fill == c->row_bytes + 1) {
      if (!png_thumb_process_row(c))
        return false;
      uint8_t *tmp = c->prev_buf;
      c->prev_buf = c->cur_buf;
      c->cur_buf = tmp;
      c->row_fill = 0;
      c->y++;
    }
  }
  return true;
}

#ifdef ESP_PLATFORM
static bool png_thumb_inflate_tinfl(const uint8_t *idat, size_t idat_len,
                                    png_thumb_ctx_t *ctx) {
  /* Use the low-level tinfl API with a heap-allocated (PSRAM) decompressor
   * and 32KB dictionary. tinfl_decompress_mem_to_callback() puts a large
   * decompressor on the stack and mallocs its dictionary from internal RAM,
   * which is unreliable on the 8KB main task stack. */
  tinfl_decompressor *decomp =
      (tinfl_decompressor *)platform_malloc_prefer_psram(sizeof(*decomp));
  uint8_t *dict =
      (uint8_t *)platform_malloc_prefer_psram(TINFL_LZ_DICT_SIZE);
  if (!decomp || !dict) {
    platform_free(dict);
    platform_free(decomp);
    return false;
  }
  tinfl_init(decomp);
  size_t in_ofs = 0;
  size_t dict_ofs = 0;
  bool ok = false;
  for (;;) {
    size_t in_size = idat_len - in_ofs;
    size_t out_size = TINFL_LZ_DICT_SIZE - dict_ofs;
    tinfl_status status = tinfl_decompress(
        decomp, idat + in_ofs, &in_size, dict, dict + dict_ofs, &out_size,
        TINFL_FLAG_PARSE_ZLIB_HEADER);
    in_ofs += in_size;
    if (out_size > 0 &&
        !png_thumb_feed(ctx, dict + dict_ofs, out_size)) {
      ok = false;
      break;
    }
    if (status != TINFL_STATUS_HAS_MORE_OUTPUT) {
      ok = (status == TINFL_STATUS_DONE);
      break;
    }
    if (out_size == 0) {
      ok = false;
      break;
    }
    dict_ofs = (dict_ofs + out_size) & (TINFL_LZ_DICT_SIZE - 1);
  }
  platform_free(dict);
  platform_free(decomp);
  return ok;
}
#endif

static bool image_open_png_mem_stream(const uint8_t *data, size_t file_size,
                                      uint32_t src_w, uint32_t src_h,
                                      uint32_t color_type, int32_t max_w,
                                      int32_t max_h, image_document_t *doc) {
  uint32_t channels = 0;
  if (color_type == 0)
    channels = 1;
  else if (color_type == 2)
    channels = 3;
  else if (color_type == 4)
    channels = 2;
  else if (color_type == 6)
    channels = 4;
  else
    return false;
  if (data[24] != 8 || data[26] != 0 || data[27] != 0 || data[28] != 0)
    return false;
  if (src_w == 0 || src_h == 0 || src_w > 8192 || src_h > 8192)
    return false;

  /* Locate IDAT payload (image_png_make_single_idat must have coalesced). */
  const uint8_t *idat = NULL;
  size_t idat_len = 0;
  size_t pos = 33;
  while (pos + 12 <= file_size) {
    uint32_t len = image_be32(data + pos);
    if (len > file_size - pos - 12)
      return false;
    if (memcmp(data + pos + 4, "IDAT", 4) == 0) {
      if (idat)
        return false; /* uncoalesced multi-IDAT not supported */
      idat = data + pos + 8;
      idat_len = len;
    } else if (memcmp(data + pos + 4, "IEND", 4) == 0) {
      break;
    }
    pos += 12 + (size_t)len;
  }
  if (!idat || idat_len == 0)
    return false;

  int32_t dst_w = 0, dst_h = 0;
  image_fit_dimensions((int32_t)src_w, (int32_t)src_h, max_w, max_h, &dst_w,
                       &dst_h);
  size_t row_bytes = (size_t)src_w * (size_t)channels;
  if (row_bytes > 131072u)
    return false;
  uint64_t dst_bytes = (uint64_t)dst_w * (uint64_t)dst_h * 2u;
  uint64_t total_need = dst_bytes + 2u * (row_bytes + 1u) + 64u * 1024u +
                        IMAGE_DECODE_MEM_RESERVE;
  uint64_t largest_need = row_bytes + 1u;
  if (!image_memory_ok(total_need, largest_need))
    return false;

  uint8_t *dst = (uint8_t *)platform_malloc_prefer_psram((size_t)dst_bytes);
  if (!dst)
    return false;
  uint8_t *buf1 = (uint8_t *)platform_malloc_prefer_psram(row_bytes + 1);
  uint8_t *buf2 = (uint8_t *)platform_malloc_prefer_psram(row_bytes + 1);
  if (!buf1 || !buf2) {
    platform_free(buf1);
    platform_free(buf2);
    platform_free(dst);
    return false;
  }
  memset(buf1, 0, row_bytes + 1);
  memset(buf2, 0, row_bytes + 1);

  png_thumb_ctx_t ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.prev_buf = buf1;
  ctx.cur_buf = buf2;
  ctx.dst = dst;
  ctx.src_w = (int32_t)src_w;
  ctx.src_h = (int32_t)src_h;
  ctx.dst_w = dst_w;
  ctx.dst_h = dst_h;
  ctx.channels = (int32_t)channels;
  ctx.color_type = (uint8_t)color_type;
  ctx.row_bytes = row_bytes;

  bool ok = false;
#ifdef ESP_PLATFORM
  ok = png_thumb_inflate_tinfl(idat, idat_len, &ctx) &&
       ctx.y == ctx.src_h && ctx.next_dy == ctx.dst_h;
#else
  (void)png_thumb_feed;
  unsigned char *raw = NULL;
  size_t raw_size = 0;
  LodePNGDecompressSettings settings;
  lodepng_decompress_settings_init(&settings);
  unsigned err = lodepng_zlib_decompress(&raw, &raw_size, idat, idat_len,
                                         &settings);
  if (err == 0 && raw) {
    ok = png_thumb_feed(&ctx, raw, raw_size) &&
         ctx.y == ctx.src_h && ctx.next_dy == ctx.dst_h;
  }
  free(raw);
#endif
  platform_free(buf1);
  platform_free(buf2);
  if (!ok) {
    platform_free(dst);
    return false;
  }
  memset(doc, 0, sizeof(*doc));
  doc->pixels = (uint16_t *)dst;
  doc->width = dst_w;
  doc->height = dst_h;
  doc->source_width = (int32_t)src_w;
  doc->source_height = (int32_t)src_h;
  doc->kind = IMAGE_KIND_PNG;
  doc->frame_delay_ms = 0;
  platform_log(PLATFORM_LOG_INFO, TAG,
               "embedded png streamed %ux%u -> %dx%d", (unsigned)src_w,
               (unsigned)src_h, dst_w, dst_h);
  return true;
}

static bool image_open_png_mem(const uint8_t *data, size_t file_size,
                               int32_t max_w, int32_t max_h,
                               image_document_t *doc) {
  if (!data)
    return false;
  if (file_size < 29 || file_size > IMAGE_PNG_MAX_FILE_BYTES) {
    platform_log(PLATFORM_LOG_WARN, TAG, "embedded png bad size=%llu",
                 (unsigned long long)file_size);
    return false;
  }
  const uint8_t *header = data;
  static const uint8_t png_sig[8] = {0x89, 0x50, 0x4e, 0x47,
                                     0x0d, 0x0a, 0x1a, 0x0a};
  if (memcmp(header, png_sig, sizeof(png_sig)) != 0 ||
      memcmp(header + 12, "IHDR", 4) != 0) {
    platform_log(PLATFORM_LOG_WARN, TAG, "embedded png invalid header");
    return false;
  }
  uint32_t src_w = image_be32(header + 16);
  uint32_t src_h = image_be32(header + 20);
  uint32_t color_type = header[25];
  uint64_t src_pixels = (uint64_t)src_w * (uint64_t)src_h;
  if (src_w == 0 || src_h == 0 || src_w > 65535u || src_h > 65535u) {
    return false;
  }
  if (src_pixels > IMAGE_PNG_MAX_SOURCE_PIXELS) {
    return image_open_png_mem_stream(data, file_size, src_w, src_h,
                                     color_type, max_w, max_h, doc);
  }
  int32_t dst_w = 0, dst_h = 0;
  image_fit_dimensions((int32_t)src_w, (int32_t)src_h, max_w, max_h, &dst_w,
                       &dst_h);
  uint64_t dst_pixels = (uint64_t)dst_w * (uint64_t)dst_h;
  uint64_t rgba_bytes = src_pixels * 4u;
  uint64_t dst_bytes = dst_pixels * 2u;
  uint64_t decode_peak = rgba_bytes * ((color_type == 6u) ? 2u : 3u);
  uint64_t total_need = file_size + decode_peak + dst_bytes +
                        IMAGE_DECODE_MEM_RESERVE;
  uint64_t largest_need = rgba_bytes;
  if (dst_bytes > largest_need)
    largest_need = dst_bytes;
  if (!image_memory_ok(total_need, largest_need)) {
    platform_log(PLATFORM_LOG_WARN, TAG,
                 "embedded png rejected by memory need=%llu free=%lu %ux%u",
                 (unsigned long long)total_need,
                 (unsigned long)platform_free_heap(), (unsigned)src_w,
                 (unsigned)src_h);
    return false;
  }

  image_ensure_image_cache_handlers();
  unsigned out_w = 0, out_h = 0;
  lv_draw_buf_t *decoded = NULL;
  unsigned err = lodepng_decode32((unsigned char **)&decoded, &out_w, &out_h,
                                  data, file_size);
  if (err != 0 || !decoded) {
    platform_log(PLATFORM_LOG_WARN, TAG,
                 "embedded png decode failed err=%u (%s)", err,
                 lodepng_error_text(err));
    if (decoded)
      lv_draw_buf_destroy(decoded);
    return false;
  }
  if ((uint32_t)out_w != src_w || (uint32_t)out_h != src_h ||
      decoded->header.w != src_w || decoded->header.h != src_h ||
      decoded->data_size < rgba_bytes || !decoded->data) {
    platform_log(PLATFORM_LOG_WARN, TAG, "embedded png size mismatch");
    lv_draw_buf_destroy(decoded);
    return false;
  }

  uint16_t *dst = (uint16_t *)platform_malloc_prefer_psram(
      (size_t)dst_pixels * sizeof(uint16_t));
  if (!dst) {
    platform_log(PLATFORM_LOG_ERROR, TAG, "embedded png target alloc failed");
    lv_draw_buf_destroy(decoded);
    return false;
  }
  const uint8_t *rgba = decoded->data;
  for (int32_t dy = 0; dy < dst_h; ++dy) {
    int32_t sy = (int32_t)(((int64_t)dy * (int64_t)src_h) / dst_h);
    const uint8_t *srow = rgba + (size_t)sy * (size_t)src_w * 4u;
    uint16_t *drow = dst + (size_t)dy * (size_t)dst_w;
    for (int32_t dx = 0; dx < dst_w; ++dx) {
      int32_t sx = (int32_t)(((int64_t)dx * (int64_t)src_w) / dst_w);
      const uint8_t *p = srow + (size_t)sx * 4u;
      uint8_t a = p[3];
      uint8_t r = p[0], g = p[1], b = p[2];
      if (a != 255) {
        r = (uint8_t)(((unsigned)r * (unsigned)a) / 255u);
        g = (uint8_t)(((unsigned)g * (unsigned)a) / 255u);
        b = (uint8_t)(((unsigned)b * (unsigned)a) / 255u);
      }
      drow[dx] = image_rgb565(r, g, b);
    }
  }
  lv_draw_buf_destroy(decoded);

  memset(doc, 0, sizeof(*doc));
  doc->pixels = dst;
  doc->width = dst_w;
  doc->height = dst_h;
  doc->source_width = (int32_t)src_w;
  doc->source_height = (int32_t)src_h;
  doc->kind = IMAGE_KIND_PNG;
  doc->frame_delay_ms = 0;
  platform_log(PLATFORM_LOG_INFO, TAG, "embedded png %ux%u -> %dx%d: %s",
               (unsigned)src_w, (unsigned)src_h, dst_w, dst_h, "cover");
  return true;
}

/* -------------------------------------------------------------------- GIF */

static bool image_open_gif(const char *path, image_document_t *doc) {
  FILE *file = image_fopen(path, "rb");
  if (!file)
    return false;

  uint64_t file_size = image_measure_file_size(file);
  if (file_size < 13 || file_size > IMAGE_GIF_MAX_FILE_BYTES) {
    platform_log(PLATFORM_LOG_WARN, TAG, "gif bad file size=%llu: %s",
                 (unsigned long long)file_size, path);
    fclose(file);
    return false;
  }

  uint8_t header[13];
  if (!image_read_file_all(file, header, sizeof(header))) {
    platform_log(PLATFORM_LOG_WARN, TAG, "gif short header: %s", path);
    fclose(file);
    return false;
  }
  if (memcmp(header, "GIF87a", 6) != 0 &&
      memcmp(header, "GIF89a", 6) != 0) {
    platform_log(PLATFORM_LOG_WARN, TAG, "not a gif file: %s", path);
    fclose(file);
    return false;
  }
  uint32_t src_w = (uint32_t)header[6] | ((uint32_t)header[7] << 8);
  uint32_t src_h = (uint32_t)header[8] | ((uint32_t)header[9] << 8);
  uint64_t pixels_count = (uint64_t)src_w * (uint64_t)src_h;
  if (src_w == 0 || src_h == 0 || src_w > MAX_WIDTH ||
      pixels_count > IMAGE_GIF_MAX_PIXELS) {
    platform_log(PLATFORM_LOG_WARN, TAG,
                 "gif too large %ux%u (max width %d, %u px): %s",
                 (unsigned)src_w, (unsigned)src_h, (int)MAX_WIDTH,
                 (unsigned)IMAGE_GIF_MAX_PIXELS, path);
    fclose(file);
    return false;
  }

  uint64_t frame_bytes = pixels_count * 3u;
  uint64_t total_need = file_size + frame_bytes + IMAGE_DECODE_MEM_RESERVE;
  uint64_t largest_need = file_size;
  if (frame_bytes > largest_need)
    largest_need = frame_bytes;
  if (!image_memory_ok(total_need, largest_need)) {
    platform_log(PLATFORM_LOG_WARN, TAG,
                 "gif rejected by memory need=%llu free=%lu: %s",
                 (unsigned long long)total_need,
                 (unsigned long)platform_free_heap(), path);
    fclose(file);
    return false;
  }

  uint8_t *file_buf =
      (uint8_t *)platform_malloc_prefer_psram((size_t)file_size);
  if (!file_buf) {
    platform_log(PLATFORM_LOG_ERROR, TAG, "gif file alloc failed: %s", path);
    fclose(file);
    return false;
  }
  if (!image_read_file_all(file, file_buf, (size_t)file_size)) {
    platform_log(PLATFORM_LOG_WARN, TAG, "gif read failed: %s", path);
    platform_free(file_buf);
    fclose(file);
    return false;
  }
  fclose(file);

  GIFIMAGE *gif =
      (GIFIMAGE *)platform_malloc_prefer_psram(sizeof(GIFIMAGE));
  if (!gif) {
    platform_log(PLATFORM_LOG_ERROR, TAG, "gif state alloc failed: %s", path);
    platform_free(file_buf);
    return false;
  }
  GIF_begin(gif, GIF_PALETTE_RGB565_LE);
  if (!GIF_openRAM(gif, file_buf, (int)file_size, NULL)) {
    platform_log(PLATFORM_LOG_WARN, TAG, "gif open failed err=%d: %s",
                 GIF_getLastError(gif), path);
    platform_free(gif);
    platform_free(file_buf);
    return false;
  }

  int cw = GIF_getCanvasWidth(gif);
  int ch = GIF_getCanvasHeight(gif);
  if (cw <= 0 || ch <= 0 || cw > MAX_WIDTH ||
      (uint64_t)cw * (uint64_t)ch > IMAGE_GIF_MAX_PIXELS) {
    platform_log(PLATFORM_LOG_WARN, TAG, "gif canvas invalid %dx%d: %s", cw,
                 ch, path);
    platform_free(gif);
    platform_free(file_buf);
    return false;
  }

  size_t plane = (size_t)cw * (size_t)ch;
  size_t raw_size = plane * 3u + 1u;
  uint8_t *raw = (uint8_t *)platform_malloc_prefer_psram(raw_size);
  if (!raw) {
    platform_log(PLATFORM_LOG_ERROR, TAG,
                 "gif framebuffer alloc failed %dx%d: %s", cw, ch, path);
    platform_free(gif);
    platform_free(file_buf);
    return false;
  }
  /* The indexed canvas plane is followed immediately by cooked RGB565
   * pixels. Shift the base by one byte when needed so the cooked pixels
   * start at a 2-byte aligned address. */
  uint8_t *frame_buffer = raw + (plane & 1u);
  gif->pFrameBuffer = frame_buffer;
  gif->ucDrawType = GIF_DRAW_COOKED;

  int delay = 0;
  (void)GIF_playFrame(gif, &delay, NULL);
  if (GIF_getLastError(gif) != GIF_SUCCESS) {
    platform_log(PLATFORM_LOG_WARN, TAG, "gif first frame failed err=%d: %s",
                 GIF_getLastError(gif), path);
    platform_free(raw);
    platform_free(gif);
    platform_free(file_buf);
    return false;
  }
  if (delay <= 0)
    delay = IMAGE_GIF_DEFAULT_DELAY_MS;

  memset(doc, 0, sizeof(*doc));
  doc->pixels = (uint16_t *)(frame_buffer + plane);
  doc->width = cw;
  doc->height = ch;
  doc->source_width = cw;
  doc->source_height = ch;
  doc->kind = IMAGE_KIND_GIF;
  doc->frame_delay_ms = delay;
  doc->gif = gif;
  doc->gif_buffer = file_buf;
  doc->gif_alloc = raw;
  platform_log(PLATFORM_LOG_INFO, TAG,
               "gif %dx%d size=%llu delay=%dms: %s", cw, ch,
               (unsigned long long)file_size, delay, path);
  return true;
}

bool image_document_open(const char *path, image_kind_t kind, int32_t max_w,
                         int32_t max_h, image_document_t *doc) {
  if (!path || !doc || max_w <= 0 || max_h <= 0)
    return false;
  memset(doc, 0, sizeof(*doc));
  bool perf_locked = image_perf_lock_acquire();
  if (s_decode_mutex)
    platform_mutex_lock(s_decode_mutex);
  bool ok = false;
  switch (kind) {
  case IMAGE_KIND_JPEG:
    ok = image_open_jpeg(path, max_w, max_h, doc);
    break;
  case IMAGE_KIND_PNG:
    ok = image_open_png(path, max_w, max_h, doc);
    break;
  case IMAGE_KIND_GIF:
    ok = image_open_gif(path, doc);
    break;
  default:
    break;
  }
  if (s_decode_mutex)
    platform_mutex_unlock(s_decode_mutex);
  image_perf_lock_release(perf_locked);
  return ok;
}

bool image_document_open_mem(const uint8_t *data, size_t size,
                             image_kind_t kind, int32_t max_w, int32_t max_h,
                             image_document_t *doc) {
  if (!data || size == 0 || !doc || max_w <= 0 || max_h <= 0)
    return false;
  memset(doc, 0, sizeof(*doc));
  bool perf_locked = image_perf_lock_acquire();
  if (s_decode_mutex)
    platform_mutex_lock(s_decode_mutex);
  bool ok = false;
  switch (kind) {
  case IMAGE_KIND_JPEG:
    ok = image_open_jpeg_mem(data, size, max_w, max_h, doc);
    break;
  case IMAGE_KIND_PNG:
    ok = image_open_png_mem(data, size, max_w, max_h, doc);
    break;
  default:
    break;
  }
  if (s_decode_mutex)
    platform_mutex_unlock(s_decode_mutex);
  image_perf_lock_release(perf_locked);
  return ok;
}

bool image_document_next_gif_frame(image_document_t *doc, int32_t *delay_ms) {
  if (!doc || !doc->gif || doc->kind != IMAGE_KIND_GIF)
    return false;
  bool perf_locked = image_perf_lock_acquire();
  GIFIMAGE *gif = (GIFIMAGE *)doc->gif;
  int delay = 0;
  (void)GIF_playFrame(gif, &delay, NULL);
  if (GIF_getLastError(gif) != GIF_SUCCESS) {
    image_perf_lock_release(perf_locked);
    return false;
  }
  if (delay <= 0)
    delay = IMAGE_GIF_DEFAULT_DELAY_MS;
  doc->frame_delay_ms = delay;
  if (delay_ms)
    *delay_ms = delay;
  image_perf_lock_release(perf_locked);
  return true;
}

void image_document_release(image_document_t *doc) {
  if (!doc)
    return;
  if (doc->gif) {
    platform_free(doc->gif_alloc);
    platform_free(doc->gif_buffer);
    platform_free(doc->gif);
  } else if (doc->pixels) {
    platform_free(doc->pixels);
  }
  memset(doc, 0, sizeof(*doc));
}
