#include "audio.h"
#include "eq.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"
#include "mp3_probe.h"

static const char *TAG = "audio";

#define AUDIO_TASK_STACK_BYTES   28672
#define AUDIO_TASK_PRIORITY      5
#define AUDIO_I2S_DMA_DESC_NUM   8u
#define AUDIO_I2S_DMA_FRAME_NUM  512u
#define AUDIO_I2S_FRAME_BYTES    4u
#define AUDIO_I2S_DMA_RING_BYTES \
  (AUDIO_I2S_DMA_DESC_NUM * AUDIO_I2S_DMA_FRAME_NUM * AUDIO_I2S_FRAME_BYTES)
#define AUDIO_EDGE_FADE_MS       10u
#define AUDIO_EDGE_FADE_MAX_FRAMES 1024u

#if CONFIG_AUDIO_AMP_GPIO >= 0
static void amp_gpio_configure(void) {
  gpio_config_t io = {
      .pin_bit_mask = 1ULL << (unsigned)CONFIG_AUDIO_AMP_GPIO,
      .mode = GPIO_MODE_OUTPUT,
      .pull_up_en = GPIO_PULLUP_DISABLE,
      .pull_down_en = GPIO_PULLDOWN_DISABLE,
      .intr_type = GPIO_INTR_DISABLE,
  };
  gpio_config(&io);
  gpio_set_level((gpio_num_t)CONFIG_AUDIO_AMP_GPIO, 0);
}

static void amp_enable(void) { gpio_set_level((gpio_num_t)CONFIG_AUDIO_AMP_GPIO, 1); }
static void amp_disable(void) { gpio_set_level((gpio_num_t)CONFIG_AUDIO_AMP_GPIO, 0); }
#else
static void amp_gpio_configure(void) {}
static void amp_enable(void) {}
static void amp_disable(void) {}
#endif

static i2s_chan_handle_t s_tx_chan;
static bool s_i2s_enabled;
static uint32_t s_i2s_sample_rate;
static uint32_t s_fade_in_total_frames;
static uint32_t s_fade_in_remaining_frames;
static int16_t s_last_output_left;
static int16_t s_last_output_right;
static int16_t s_edge_fade_buf[AUDIO_EDGE_FADE_MAX_FRAMES * 2];

static volatile bool s_stop_requested;
static volatile bool s_playing;
static volatile bool s_paused;
static volatile bool s_screen_off;
static volatile bool s_suspend_requested;
static volatile bool s_audio_suspended;
static volatile uint32_t s_pause_started_ms;
static uint32_t s_resume_position_ms;
static bool s_resume_after_suspend;
static volatile uint8_t s_volume = 50;
static volatile uint32_t s_gain_q15 = 8192;
static volatile int32_t s_seek_delta_sec;
static volatile bool s_seek_pending;
static volatile uint32_t s_seek_base_ms;
static volatile uint32_t s_seek_request_ms;
static portMUX_TYPE s_seek_mux = portMUX_INITIALIZER_UNLOCKED;
#define AUDIO_SEEK_COALESCE_MS 120u
static volatile uint32_t s_play_gen;
static uint32_t s_active_gen;
static TaskHandle_t s_audio_task;
static SemaphoreHandle_t s_req_mutex;
static char *s_pending_path;
static uint32_t s_pending_gen;


static bool audio_should_abort(void) {
  return s_stop_requested || s_play_gen != s_active_gen;
}

static int16_t s_stereo_expand[MINIMP3_MAX_SAMPLES_PER_FRAME * 2];
static int16_t s_silence_buf[2048];
static uint8_t s_wav_raw[4096];
static mp3dec_t *s_mp3_dec;
static uint8_t *s_mp3_buf;
static uint32_t s_mp3_preroll_frames_remaining;
static uint32_t s_mp3_preroll_samples_per_frame;

static uint32_t s_position_ms;
static uint32_t s_duration_ms;
static uint32_t s_sample_rate;
static bool s_track_is_mp3;
static volatile audio_track_type_t s_track_type;
static volatile uint16_t s_track_channels;
static volatile uint16_t s_track_bits_per_sample;
static volatile uint16_t s_track_bitrate_kbps;
static volatile bool s_track_is_float;
static volatile bool s_track_mp3_vbr;

typedef struct {
  uint16_t num_channels;
  uint16_t bits_per_sample;
  uint32_t sample_rate;
  uint32_t data_size;
  long data_offset;
  uint16_t audio_format;
  bool is_ieee_float;
} wav_pcm_info_t;

static wav_pcm_info_t s_active_wi;

static bool audio_wait_while_paused(void);
static void audio_output_fade_and_drain(void);
static uint32_t audio_now_ms(void);

static uint16_t read_u16_le(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t read_u32_le(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

#define WAV_FORMAT_PCM 0x0001u
#define WAV_FORMAT_IEEE_FLOAT 0x0003u
#define WAV_FORMAT_EXTENSIBLE 0xFFFEu
#define WAV_SUBFORMAT_PCM_LE32 0x00000001u
#define WAV_SUBFORMAT_IEEE_FLOAT_LE32 0x00000003u

static inline int16_t apply_volume_gain(int16_t sample, uint32_t gain) {
  if (gain == 0)
    return 0;
  if (gain >= 32768u)
    return sample;
  int32_t scaled = ((int32_t)sample * (int32_t)gain + 16384) >> 15;
  if (scaled > 32767)
    scaled = 32767;
  else if (scaled < -32768)
    scaled = -32768;
  return (int16_t)scaled;
}

static void audio_update_gain(uint8_t pct) {
  if (pct > 100)
    pct = 100;
  s_volume = pct;
  if (pct == 100)
    s_gain_q15 = 32768u;
  else
    s_gain_q15 = ((uint32_t)pct * (uint32_t)pct * 32768u) / 10000u;
}

static int16_t float_sample_to_i16(float x, uint32_t gain) {
  if (!(x >= -1.0f && x <= 1.0f)) {
    if (x > 1.0f)
      x = 1.0f;
    else if (x < -1.0f)
      x = -1.0f;
    else
      x = 0.0f;
  }
  return apply_volume_gain((int16_t)(x * 32767.0f), gain);
}

static bool path_has_ext(const char *path, const char *ext) {
  const char *dot = strrchr(path, '.');
  return dot != NULL && strcasecmp(dot, ext) == 0;
}

static bool path_is_mp3(const char *path) { return path_has_ext(path, ".mp3"); }

static void i2s_teardown(void) {
  if (!s_tx_chan) {
    s_i2s_sample_rate = 0;
    return;
  }
  if (s_i2s_enabled) {
    i2s_channel_disable(s_tx_chan);
    s_i2s_enabled = false;
  }
  i2s_del_channel(s_tx_chan);
  s_tx_chan = NULL;
  s_i2s_sample_rate = 0;
}

static esp_err_t i2s_setup(uint32_t sample_rate_hz) {
  if (sample_rate_hz < 8000 || sample_rate_hz > 96000) {
    ESP_LOGW(TAG, "Invalid sample rate: %" PRIu32, sample_rate_hz);
    return ESP_ERR_INVALID_ARG;
  }
  ESP_LOGI(TAG, "I2S setup sample rate=%" PRIu32, sample_rate_hz);

  if (s_tx_chan && s_i2s_sample_rate == sample_rate_hz) {
    s_sample_rate = sample_rate_hz;
    eq_set_sample_rate(sample_rate_hz);
    return ESP_OK;
  }

  eq_set_sample_rate(sample_rate_hz);

  i2s_teardown();
  s_sample_rate = sample_rate_hz;

  i2s_chan_config_t chan_cfg =
      I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  chan_cfg.dma_desc_num = AUDIO_I2S_DMA_DESC_NUM;
  chan_cfg.dma_frame_num = AUDIO_I2S_DMA_FRAME_NUM;
  /* Never loop the last DMA buffer forever on an underrun; emit silence. */
  chan_cfg.auto_clear_after_cb = true;

  esp_err_t err = i2s_new_channel(&chan_cfg, &s_tx_chan, NULL);
  if (err != ESP_OK)
    return err;

  i2s_std_config_t std_cfg = {
      .clk_cfg =
          {
              .sample_rate_hz = sample_rate_hz,
              /* APLL has far lower jitter than the default APB divider for audio
               * frequencies (44100 / 48000 Hz), giving smoother playback. */
              .clk_src        = I2S_CLK_SRC_APLL,
              .mclk_multiple  = I2S_MCLK_MULTIPLE_256,
          },
      .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                      I2S_SLOT_MODE_STEREO),
      .gpio_cfg =
          {
              .mclk = I2S_GPIO_UNUSED,
              .bclk = (gpio_num_t)CONFIG_AUDIO_I2S_BCLK_GPIO,
              .ws = (gpio_num_t)CONFIG_AUDIO_I2S_WS_GPIO,
              .dout = (gpio_num_t)CONFIG_AUDIO_I2S_DOUT_GPIO,
              .din = I2S_GPIO_UNUSED,
              .invert_flags =
                  {
                      .mclk_inv = false,
                      .bclk_inv = false,
                      .ws_inv = false,
                  },
          },
  };

  err = i2s_channel_init_std_mode(s_tx_chan, &std_cfg);
  if (err != ESP_OK) {
    i2s_teardown();
    return err;
  }

  err = i2s_channel_enable(s_tx_chan);
  if (err != ESP_OK) {
    i2s_teardown();
    return err;
  }
  s_i2s_enabled = true;
  s_i2s_sample_rate = sample_rate_hz;

  return ESP_OK;
}

static esp_err_t i2s_write_pcm(int16_t *samples, size_t sample_count) {
  if (!s_tx_chan || sample_count == 0)
    return ESP_OK;

  /* Fade in after a track/seek restart so the first nonzero PCM sample does
   * not step abruptly from the prefilled DMA silence. */
  for (size_t i = 0; i + 1 < sample_count && s_fade_in_remaining_frames;
       i += 2) {
    uint32_t elapsed = s_fade_in_total_frames - s_fade_in_remaining_frames + 1;
    uint32_t gain = (elapsed * 32768u) / s_fade_in_total_frames;
    samples[i] = apply_volume_gain(samples[i], gain);
    samples[i + 1] = apply_volume_gain(samples[i + 1], gain);
    s_fade_in_remaining_frames--;
  }

  const uint8_t *ptr = (const uint8_t *)samples;
  size_t bytes = sample_count * sizeof(int16_t);
  size_t written_total = 0;

  while (written_total < bytes && !audio_should_abort()) {
    if (audio_wait_while_paused())
      return s_suspend_requested ? ESP_ERR_NOT_FINISHED : ESP_OK;

    size_t nwritten = 0;
    esp_err_t err =
        /* i2s_channel_write() takes milliseconds and converts to ticks
         * internally; passing pdMS_TO_TICKS() here double-converts and makes
         * the timeout far too short (~10 ms at 100 Hz), starving startup DMA. */
        i2s_channel_write(s_tx_chan, ptr + written_total, bytes - written_total,
                          &nwritten, 100);
    if (err != ESP_OK)
      return err;
    if (nwritten == 0)
      break;
    written_total += nwritten;
    size_t aligned_end = written_total & ~(size_t)(AUDIO_I2S_FRAME_BYTES - 1u);
    if (aligned_end >= AUDIO_I2S_FRAME_BYTES) {
      const int16_t *last = (const int16_t *)(ptr + aligned_end -
                                               AUDIO_I2S_FRAME_BYTES);
      s_last_output_left = last[0];
      s_last_output_right = last[1];
    }
  }

  return ESP_OK;
}

static esp_err_t i2s_write_stereo_from_mono(const int16_t *mono, size_t frames) {
  if (frames > MINIMP3_MAX_SAMPLES_PER_FRAME)
    frames = MINIMP3_MAX_SAMPLES_PER_FRAME;
  uint32_t gain = s_gain_q15;

  /* Expand mono → stereo in REVERSE order so that in-place use
   * (mono == s_stereo_expand) does not overwrite unread source samples.
   * Forward order: writing s_stereo_expand[2i+1] clobbers mono[i+1]. */
  for (size_t i = frames; i > 0; i--) {
    int16_t s = apply_volume_gain(mono[i - 1], gain);
    s_stereo_expand[(i - 1) * 2]     = s;
    s_stereo_expand[(i - 1) * 2 + 1] = s;
  }

  eq_process_block(s_stereo_expand, frames * 2);
  return i2s_write_pcm(s_stereo_expand, frames * 2);
}

static esp_err_t i2s_write_stereo_interleaved(int16_t *stereo, size_t samples) {
  if (samples > MINIMP3_MAX_SAMPLES_PER_FRAME * 2)
    samples = MINIMP3_MAX_SAMPLES_PER_FRAME * 2;
  uint32_t gain = s_gain_q15;

  for (size_t i = 0; i < samples; i++)
    stereo[i] = apply_volume_gain(stereo[i], gain);

  eq_process_block(stereo, samples);
  return i2s_write_pcm(stereo, samples);
}

typedef struct {
  uint32_t base_ms;
  int32_t  delta_sec;
} audio_seek_req_t;

static uint32_t audio_now_ms(void) {
  return (uint32_t)(esp_timer_get_time() / 1000);
}

static void audio_seek_clear(void) {
  portENTER_CRITICAL(&s_seek_mux);
  s_seek_pending = false;
  s_seek_delta_sec = 0;
  s_seek_base_ms = 0;
  s_seek_request_ms = 0;
  portEXIT_CRITICAL(&s_seek_mux);
}

static bool audio_take_seek(audio_seek_req_t *out) {
  if (!out || !s_seek_pending)
    return false;
  bool taken = false;
  portENTER_CRITICAL(&s_seek_mux);
  if (s_seek_pending) {
    out->base_ms = s_seek_base_ms;
    out->delta_sec = s_seek_delta_sec;
    s_seek_pending = false;
    s_seek_delta_sec = 0;
    taken = true;
  }
  portEXIT_CRITICAL(&s_seek_mux);
  return taken;
}

static bool audio_seek_quiet_elapsed(void) {
  uint32_t now = audio_now_ms();
  bool quiet = false;
  portENTER_CRITICAL(&s_seek_mux);
  quiet = !s_seek_pending &&
          (uint32_t)(now - s_seek_request_ms) >= AUDIO_SEEK_COALESCE_MS;
  portEXIT_CRITICAL(&s_seek_mux);
  return quiet;
}

static uint32_t audio_seek_target_ms(const audio_seek_req_t *seek,
                                     uint32_t duration_ms) {
  int64_t target = (int64_t)seek->base_ms + (int64_t)seek->delta_sec * 1000;
  uint32_t max_target = duration_ms > 1000u ? duration_ms - 1000u : 0u;
  if (target < 0)
    return 0;
  if ((uint32_t)target > max_target)
    return max_target;
  return (uint32_t)target;
}

static void audio_arm_fade_in(uint32_t sample_rate_hz) {
  s_fade_in_total_frames = sample_rate_hz * AUDIO_EDGE_FADE_MS / 1000u;
  if (s_fade_in_total_frames == 0)
    s_fade_in_total_frames = 1;
  if (s_fade_in_total_frames > AUDIO_EDGE_FADE_MAX_FRAMES)
    s_fade_in_total_frames = AUDIO_EDGE_FADE_MAX_FRAMES;
  s_fade_in_remaining_frames = s_fade_in_total_frames;
}

static esp_err_t audio_output_restart_after_seek(uint32_t sample_rate_hz) {
  if (sample_rate_hz == 0 || audio_should_abort())
    return ESP_OK;
  esp_err_t err = i2s_setup(sample_rate_hz);
  if (err != ESP_OK)
    return err;
  /* Pre-fill the fresh DMA ring with silence so coming out of seek is clean. */
  for (int sj = 0; sj < 4 && s_tx_chan && !audio_should_abort(); sj++) {
    size_t nw = 0;
    i2s_channel_write(s_tx_chan, s_silence_buf, sizeof(s_silence_buf), &nw,
                      50);
  }
  audio_arm_fade_in(sample_rate_hz);
  if (!s_paused)
    amp_enable();
  return ESP_OK;
}

static bool audio_wait_while_paused(void) {
  if (!s_paused || audio_should_abort())
    return false;

  while (s_paused && !audio_should_abort()) {
    if (s_seek_pending)
      return true;

    uint32_t suspend_after_ms = s_screen_off ? 15000u : 30000u;
    if ((uint32_t)(audio_now_ms() - s_pause_started_ms) >= suspend_after_ms) {
      s_suspend_requested = true;
      audio_output_fade_and_drain();
      amp_disable();
      i2s_teardown();
      s_audio_suspended = true;
      ESP_LOGI(TAG, "audio suspended at %" PRIu32 "ms", s_position_ms);
      return true;
    }

    /* Keep short pauses quiet; long pauses tear down I2S/APLL at this safe
     * point and the task reopens the file from the saved position. */
    if (s_tx_chan && s_i2s_enabled) {
      size_t nwritten = 0;
      i2s_channel_write(s_tx_chan, s_silence_buf, sizeof(s_silence_buf),
                        &nwritten, 10);
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }

  return false;
}

static esp_err_t wav_load_pcm_info(FILE *f, wav_pcm_info_t *out) {
  uint8_t riff[12];
  if (fread(riff, 1, 12, f) != 12)
    return ESP_FAIL;
  if (memcmp(riff, "RIFF", 4) != 0 || memcmp(riff + 8, "WAVE", 4) != 0)
    return ESP_ERR_NOT_SUPPORTED;

  memset(out, 0, sizeof(*out));

  for (;;) {
    uint8_t cid[4];
    uint8_t szraw[4];
    if (fread(cid, 1, 4, f) != 4 || fread(szraw, 1, 4, f) != 4)
      return ESP_FAIL;
    uint32_t chunk_size = read_u32_le(szraw);

    if (memcmp(cid, "fmt ", 4) == 0) {
      if (chunk_size < 16)
        return ESP_ERR_NOT_SUPPORTED;
      uint8_t fmt_hdr[40];
      size_t read_fmt =
          chunk_size > sizeof(fmt_hdr) ? sizeof(fmt_hdr) : chunk_size;
      if (fread(fmt_hdr, 1, read_fmt, f) != read_fmt)
        return ESP_FAIL;
      if (chunk_size > read_fmt &&
          fseek(f, (long)(chunk_size - read_fmt), SEEK_CUR) != 0)
        return ESP_FAIL;

      out->audio_format = read_u16_le(fmt_hdr);
      out->num_channels = read_u16_le(fmt_hdr + 2);
      out->sample_rate = read_u32_le(fmt_hdr + 4);
      out->bits_per_sample = read_u16_le(fmt_hdr + 14);

      bool ext_float = false;
      if (out->audio_format == WAV_FORMAT_EXTENSIBLE && chunk_size >= 40)
        ext_float = read_u32_le(fmt_hdr + 24) == WAV_SUBFORMAT_IEEE_FLOAT_LE32;

      out->is_ieee_float =
          (out->audio_format == WAV_FORMAT_IEEE_FLOAT) || ext_float;

      bool ok = (out->audio_format == WAV_FORMAT_PCM) || out->is_ieee_float ||
                (out->audio_format == WAV_FORMAT_EXTENSIBLE &&
                 out->bits_per_sample == 16);
      if (!ok)
        return ESP_ERR_NOT_SUPPORTED;
    } else if (memcmp(cid, "data", 4) == 0) {
      out->data_offset = ftell(f);
      out->data_size = chunk_size;
      if (fseek(f, (long)chunk_size, SEEK_CUR) != 0)
        return ESP_FAIL;
      break;
    } else {
      if (fseek(f, (long)chunk_size, SEEK_CUR) != 0)
        return ESP_FAIL;
    }
    if (chunk_size & 1 && fseek(f, 1, SEEK_CUR) != 0)
      return ESP_FAIL;
  }

  if (!out->data_offset || !out->sample_rate)
    return ESP_ERR_NOT_SUPPORTED;
  if (out->num_channels != 1 && out->num_channels != 2)
    return ESP_ERR_NOT_SUPPORTED;
  if (out->is_ieee_float) {
    if (out->bits_per_sample != 32)
      return ESP_ERR_NOT_SUPPORTED;
  } else if (out->bits_per_sample != 16) {
    return ESP_ERR_NOT_SUPPORTED;
  }

  return ESP_OK;
}

static size_t wav_frame_bytes(const wav_pcm_info_t *info) {
  return (size_t)info->num_channels * (info->is_ieee_float ? 4u : 2u);
}

static uint32_t wav_bytes_to_ms(const wav_pcm_info_t *info, uint32_t bytes) {
  size_t fb = wav_frame_bytes(info);
  if (!info->sample_rate || !fb)
    return 0;
  return (uint32_t)((bytes / fb) * 1000ULL / info->sample_rate);
}

static uint32_t s_wav_position_bytes;

static bool mp3_hz_supported(int hz) {
  return hz == 8000 || hz == 11025 || hz == 12000 || hz == 16000 ||
         hz == 22050 || hz == 24000 || hz == 32000 || hz == 44100 ||
         hz == 48000;
}

static bool mp3_frame_info_valid(const mp3dec_frame_info_t *info, int samples) {
  if (!info || samples <= 0)
    return false;
  if (info->frame_bytes <= 0)
    return false;
  if (info->channels != 1 && info->channels != 2)
    return false;
  if (!mp3_hz_supported(info->hz))
    return false;
  if (info->bitrate_kbps <= 0 || info->bitrate_kbps > 320)
    return false;
  return true;
}

static bool wav_apply_seek_ms(FILE *f, const wav_pcm_info_t *info,
                              uint32_t target_ms) {
  size_t fb = wav_frame_bytes(info);
  if (!fb)
    return false;
  uint64_t frames = (uint64_t)target_ms * info->sample_rate / 1000ULL;
  uint64_t new_pos = frames * fb;
  if (new_pos > info->data_size)
    new_pos = info->data_size;
  new_pos -= new_pos % fb;
  s_wav_position_bytes = (uint32_t)new_pos;
  s_position_ms = wav_bytes_to_ms(info, s_wav_position_bytes);
  return fseek(f, info->data_offset + (long)s_wav_position_bytes, SEEK_SET) == 0;
}

static esp_err_t stream_wav_body(FILE *f, const wav_pcm_info_t *info) {
  if (fseek(f, info->data_offset + (long)s_wav_position_bytes, SEEK_SET) != 0)
    return ESP_FAIL;

  uint32_t remaining = info->data_size - s_wav_position_bytes;
  /* Shared buffer keeps 4 KiB off the audio task stack. */
  uint8_t *raw = s_wav_raw;
  const size_t frame_bytes = wav_frame_bytes(info);

  while (remaining > 0 && !audio_should_abort()) {
    bool paused_wait = audio_wait_while_paused();
    if (s_suspend_requested)
      return ESP_ERR_NOT_FINISHED;
    audio_seek_req_t seek;
    if (audio_take_seek(&seek)) {
      /* Keep AMP and I2S running during scrub. Fade queued PCM to silence
       * instead of power-cycling the amplifier, which itself can click. */
      audio_output_fade_and_drain();
      uint32_t target = audio_seek_target_ms(&seek, s_duration_ms);
      ESP_LOGI(TAG, "seek target=%" PRIu32 "ms wav", target);
      wav_apply_seek_ms(f, info, target);
      remaining = info->data_size - s_wav_position_bytes;
      /* Scrub with output muted: keep applying seek updates so the UI
       * progress/lyrics track the key repeat, then rebuild I2S once. */
      while (!audio_should_abort() && !audio_seek_quiet_elapsed()) {
        if (audio_take_seek(&seek)) {
          target = audio_seek_target_ms(&seek, s_duration_ms);
          ESP_LOGI(TAG, "seek target=%" PRIu32 "ms wav", target);
          wav_apply_seek_ms(f, info, target);
          remaining = info->data_size - s_wav_position_bytes;
        } else {
          vTaskDelay(pdMS_TO_TICKS(5));
        }
      }
      if (audio_should_abort())
        break;
      audio_arm_fade_in(info->sample_rate);
      continue;
    }
    if (paused_wait)
      continue;

    size_t want = remaining > sizeof(s_wav_raw) ? sizeof(s_wav_raw) : remaining;
    size_t rd = fread(raw, 1, want, f);
    if (rd == 0)
      break;

    esp_err_t err = ESP_OK;

    if (info->is_ieee_float) {
      size_t frames = rd / frame_bytes;
      uint32_t gain = s_gain_q15;
      if (info->num_channels == 1) {
        for (size_t i = 0; i < frames; i++) {
          float fp;
          memcpy(&fp, raw + i * sizeof(float), sizeof(float));
          int16_t s = float_sample_to_i16(fp, gain);
          s_stereo_expand[i * 2] = s;
          s_stereo_expand[i * 2 + 1] = s;
        }
      } else {
        for (size_t i = 0; i < frames; i++) {
          float fl, fr;
          memcpy(&fl, raw + i * 8, sizeof(float));
          memcpy(&fr, raw + i * 8 + sizeof(float), sizeof(float));
          s_stereo_expand[i * 2] = float_sample_to_i16(fl, gain);
          s_stereo_expand[i * 2 + 1] = float_sample_to_i16(fr, gain);
        }
      }
      eq_process_block(s_stereo_expand, frames * 2);
      err = i2s_write_pcm(s_stereo_expand, frames * 2);
    } else if (info->num_channels == 1) {
      err = i2s_write_stereo_from_mono((const int16_t *)raw, rd / 2);
    } else {
      memcpy(s_stereo_expand, raw, rd);
      err = i2s_write_stereo_interleaved(s_stereo_expand, rd / sizeof(int16_t));
    }

    if (err != ESP_OK)
      return err;

    s_wav_position_bytes += (uint32_t)rd;
    s_position_ms = wav_bytes_to_ms(info, s_wav_position_bytes);
    remaining -= (uint32_t)rd;
  }

  return ESP_OK;
}

static uint32_t mp3_samples_to_ms(uint64_t samples, uint32_t hz) {
  if (!hz)
    return 0;
  return (uint32_t)(samples * 1000ULL / hz);
}

static esp_err_t mp3_skip_to_ms(FILE *f, mp3dec_t *dec, uint32_t target_ms,
                                uint8_t *buf, size_t buf_sz, size_t *buf_len,
                                uint64_t *decoded_samples, long start_offset) {
  if (fseek(f, start_offset, SEEK_SET) != 0)
    return ESP_FAIL;

  *buf_len = 0;
  *decoded_samples = 0;
  s_position_ms = 0;
  mp3dec_init(dec);

  mp3dec_frame_info_t info;
  while (!audio_should_abort() && s_position_ms < target_ms) {
    if (*buf_len < 1024) {
      size_t n = fread(buf + *buf_len, 1, buf_sz - *buf_len, f);
      if (n == 0) {
        if (*buf_len == 0)
          break;
      } else {
        *buf_len += n;
      }
    }
    if (*buf_len == 0)
      break;

    size_t consumed = 0;
    while (consumed < *buf_len) {
      int samples = mp3dec_decode_frame(dec, buf + consumed,
                                        (int)(*buf_len - consumed),
                                        s_stereo_expand, &info);
      if (info.frame_bytes <= 0) {
        consumed += 1;
        continue;
      }
      consumed += (size_t)info.frame_bytes;

      if (samples > 0) {
        if (info.hz)
          s_sample_rate = (uint32_t)info.hz;
        *decoded_samples += (uint64_t)samples;
        s_position_ms = mp3_samples_to_ms(*decoded_samples, s_sample_rate);
        if (s_position_ms >= target_ms)
          break;
      }
    }

    if (consumed > 0) {
      memmove(buf, buf + consumed, *buf_len - consumed);
      *buf_len -= consumed;
    } else {
      break;
    }
  }

  return ESP_OK;
}

/* Probe-based fast MP3 seek: uses the ID3-bounded media range and Xing/Info
 * TOC for VBR (linear byte interpolation for CBR Info), then scans up to
 * 16 KB for a validated Layer III frame header with a matching next frame.
 * Falls back to the old proportional estimate only if probing failed. */
static esp_err_t mp3_fast_seek(FILE *f, mp3dec_t *dec, uint32_t target_ms,
                               long file_size, size_t cur_buf_len,
                               size_t *out_buf_len, uint64_t *decoded_samples,
                               const mp3_probe_t *probe) {
  if (s_sample_rate == 0 || file_size <= 0)
    return ESP_ERR_NOT_SUPPORTED;

  long byte_pos = 0;
  long scan_limit = file_size;
  if (probe && probe->valid) {
    byte_pos = mp3_probe_offset_for_ms(probe, target_ms);
    scan_limit = probe->media_end;
  } else {
    /* Legacy fallback when probing failed. */
    uint32_t est_duration = s_duration_ms;
    if (est_duration == 0) {
      if (s_position_ms == 0)
        return ESP_ERR_NOT_SUPPORTED;
      long read_head = ftell(f);
      if (read_head < 0)
        return ESP_FAIL;
      long decoded_byte = read_head - (long)cur_buf_len;
      if (decoded_byte <= 0)
        return ESP_ERR_NOT_SUPPORTED;
      est_duration = (uint32_t)((uint64_t)(unsigned long)file_size *
                                (uint64_t)s_position_ms / (uint64_t)decoded_byte);
      if (est_duration == 0)
        return ESP_ERR_NOT_SUPPORTED;
    }
    byte_pos = (long)((uint64_t)target_ms * (uint64_t)(unsigned long)file_size /
                      (uint64_t)est_duration);
  }

  if (byte_pos < 0)
    byte_pos = 0;
  if (byte_pos > scan_limit - 4)
    byte_pos = scan_limit > 4 ? scan_limit - 4 : 0;
  long search_start = byte_pos;
  if (probe && probe->valid && byte_pos > probe->media_start + 2048)
    search_start = byte_pos - 2048;
  if (fseek(f, search_start, SEEK_SET) != 0)
    return ESP_FAIL;

  /* Scan for a validated Layer III frame header plus a matching next frame. */
  uint8_t scan[260];
  size_t  carry   = 0;
  size_t  scanned = 0;
  long    base    = search_start;
  while (scanned < 16384) {
    size_t n = fread(scan + carry, 1, 256, f);
    if (n == 0)
      break;
    size_t total = carry + n;
    for (size_t i = 0; i + 4 <= total; i++) {
      uint32_t fb = 0, smp = 0, rate = 0, kbps = 0;
      uint8_t ch = 0;
      if (!mp3_probe_header_valid(scan + i, &fb, &smp, &rate, &kbps, &ch))
        continue;
      long cand = base + (long)i;
      if (cand + (long)fb > scan_limit)
        continue;
      long resume = base + (long)total;
      bool next_ok = true;
      if (cand + (long)fb + 4 <= scan_limit) {
        uint8_t nh[4];
        uint32_t fb2 = 0, s2 = 0, r2 = 0, k2 = 0;
        uint8_t c2 = 0;
        if (fseek(f, cand + (long)fb, SEEK_SET) != 0 ||
            fread(nh, 1, 4, f) != 4 ||
            !mp3_probe_header_valid(nh, &fb2, &s2, &r2, &k2, &c2) ||
            r2 != rate || s2 != smp) {
          next_ok = false;
        }
      }
      if (next_ok) {
        uint32_t preroll_frames = 0;
        long media_start = (probe && probe->valid) ? probe->media_start : 0;
        long decode_start = mp3_probe_preroll_start(
            f, cand, media_start, rate, smp, &preroll_frames);
        if (fseek(f, decode_start, SEEK_SET) != 0)
          return ESP_FAIL;
        mp3dec_init(dec);
        *out_buf_len = 0;
        uint64_t target_samples = (uint64_t)target_ms * rate / 1000ULL;
        uint64_t preroll_samples = (uint64_t)preroll_frames * smp;
        *decoded_samples = target_samples > preroll_samples
                               ? target_samples - preroll_samples
                               : 0;
        s_mp3_preroll_frames_remaining = preroll_frames;
        s_mp3_preroll_samples_per_frame = smp;
        s_position_ms = target_ms;
        return ESP_OK;
      }
      if (fseek(f, resume, SEEK_SET) != 0)
        return ESP_FAIL;
    }
    scanned += n;
    size_t keep = total < 3 ? total : 3;
    memmove(scan, scan + total - keep, keep);
    carry = keep;
    base += (long)(total - keep);
    if (n < 256)
      break;
  }
  return ESP_ERR_NOT_FOUND;
}

#define MP3_IO_BUF_SZ 16384
#define MP3_LOW_WATER (MP3_IO_BUF_SZ / 2)

static void mp3_apply_seek_position(FILE *f, uint32_t target, long file_size,
                                    const mp3_probe_t *probe, size_t unread,
                                    size_t *out_fill,
                                    uint64_t *decoded_samples,
                                    bool *out_eof) {
  size_t skip_len = 0;
  *out_eof = false;
  s_mp3_preroll_frames_remaining = 0;
  s_mp3_preroll_samples_per_frame = 0;
  if (mp3_fast_seek(f, s_mp3_dec, target, file_size, unread, &skip_len,
                    decoded_samples, probe) != ESP_OK) {
    ESP_LOGW(TAG, "fast seek miss target=%" PRIu32 "ms", target);
    /* Avoid a multi-second full-file decode on ESP32 (which would starve
     * the UI): stop at end of stream instead of decoding the whole track. */
    if (target > 30000 && file_size > 524288) {
      skip_len = 0;
      *decoded_samples = 0;
      s_position_ms = s_duration_ms;
      *out_eof = true;
    } else {
      long fallback_start = (probe && probe->valid) ? probe->media_start : 0;
      s_position_ms = 0;
      mp3_skip_to_ms(f, s_mp3_dec, target, s_mp3_buf, MP3_IO_BUF_SZ,
                     &skip_len, decoded_samples, fallback_start);
    }
  }
  *out_fill = skip_len;
  if (!*out_eof)
    s_position_ms = target;
}

static esp_err_t stream_mp3_body(FILE *f, long file_size,
                                 const mp3_probe_t *probe) {
  bool resume = s_resume_after_suspend;
  uint32_t resume_ms = s_resume_position_ms;
  s_resume_after_suspend = false;
  mp3dec_init(s_mp3_dec);

  size_t   rd              = 0;
  size_t   fill            = 0;
  uint64_t decoded_samples = 0;
  bool     rate_set        = false;
  bool     got_audio_frame = false;
  bool     eof_reached     = false;
  s_mp3_preroll_frames_remaining = 0;
  s_mp3_preroll_samples_per_frame = 0;

  /* Decode from the first MPEG frame (including Info/Xing) so the decoder
   * starts with clean bit-reservoir state; seek offsets still use media_start. */
  long stream_start = (probe && probe->valid) ? probe->first_frame : 0;
  if (fseek(f, stream_start, SEEK_SET) != 0)
    return ESP_FAIL;
  if (resume && resume_ms > 0) {
    mp3_apply_seek_position(f, resume_ms, file_size, probe, 0, &fill,
                            &decoded_samples, &eof_reached);
    if (eof_reached)
      return ESP_OK;
  }

  while (!audio_should_abort()) {
    /* ---- pause / scrub seek ---- */
    bool paused_wait = audio_wait_while_paused();
    if (s_suspend_requested)
      return ESP_ERR_NOT_FINISHED;
    audio_seek_req_t seek;
    if (audio_take_seek(&seek)) {
      /* Keep AMP and I2S running during scrub. Fade queued PCM to silence
       * instead of power-cycling the amplifier, which itself can click. */
      audio_output_fade_and_drain();
      uint32_t target = audio_seek_target_ms(&seek, s_duration_ms);
      ESP_LOGI(TAG,
               "seek target=%" PRIu32 "ms probe=%d vbr=%d toc=%d",
               target, (probe && probe->valid) ? 1 : 0,
               (probe && probe->is_vbr) ? 1 : 0,
               (probe && probe->has_toc) ? 1 : 0);
      size_t skip_len = 0;
      mp3_apply_seek_position(f, target, file_size, probe, fill - rd,
                              &skip_len, &decoded_samples, &eof_reached);
      rd = 0;
      fill = skip_len;
      /* Scrub with output muted: keep applying key-repeat deltas so UI
       * progress/lyrics advance, then rebuild I2S once on release. */
      while (!audio_should_abort() && !audio_seek_quiet_elapsed()) {
        if (audio_take_seek(&seek)) {
          target = audio_seek_target_ms(&seek, s_duration_ms);
          ESP_LOGI(TAG,
                   "seek target=%" PRIu32 "ms probe=%d vbr=%d toc=%d",
                   target, (probe && probe->valid) ? 1 : 0,
                   (probe && probe->is_vbr) ? 1 : 0,
                   (probe && probe->has_toc) ? 1 : 0);
          mp3_apply_seek_position(f, target, file_size, probe, fill,
                                  &skip_len, &decoded_samples, &eof_reached);
          rd = 0;
          fill = skip_len;
        } else {
          vTaskDelay(pdMS_TO_TICKS(5));
        }
      }
      if (audio_should_abort())
        break;
      if (!eof_reached)
        audio_arm_fade_in(s_sample_rate);
      continue;
    }
    if (paused_wait)
      continue;

    /* ---- low-water batch refill (no per-frame memmove) ---- */
    if (!eof_reached && (fill - rd) < MP3_LOW_WATER) {
      if (rd > 0) {
        size_t unread = fill - rd;
        if (unread > 0)
          memmove(s_mp3_buf, s_mp3_buf + rd, unread);
        fill = unread;
        rd = 0;
      }
      if (fill < MP3_IO_BUF_SZ) {
        size_t n = fread(s_mp3_buf + fill, 1, MP3_IO_BUF_SZ - fill, f);
        if (n == 0)
          eof_reached = true;
        else
          fill += n;
      }
    }
    if (rd >= fill) {
      if (eof_reached)
        break;
      continue;
    }

    /* ---- decode ONE frame ---- */
    mp3dec_frame_info_t info;
    int samples = mp3dec_decode_frame(s_mp3_dec, s_mp3_buf + rd,
                                      (int)(fill - rd), s_stereo_expand,
                                      &info);

    if (info.frame_bytes <= 0) {
      /* No valid frame header in current data. */
      if ((fill - rd) >= 1024) {
        rd += 1; /* Skip one byte (sync recovery for corrupt data). */
      } else if (eof_reached) {
        break; /* nothing left to decode */
      }
      continue;
    }

    rd += (size_t)info.frame_bytes;

    /* Decode (but do not play) frames before the target to rebuild Layer III
     * reservoir/filter history. Count frames even if PCM is not ready yet. */
    if (s_mp3_preroll_frames_remaining != 0) {
      if (s_mp3_preroll_samples_per_frame != 0)
        decoded_samples += s_mp3_preroll_samples_per_frame;
      s_mp3_preroll_frames_remaining--;
      continue;
    }

    if (!mp3_frame_info_valid(&info, samples))
      continue;
    got_audio_frame = true;
    if (s_track_channels == 0)
      s_track_channels = (uint16_t)info.channels;
    if (info.bitrate_kbps > 0) {
      if (s_track_bitrate_kbps == 0)
        s_track_bitrate_kbps = (uint16_t)info.bitrate_kbps;
      else if (s_track_bitrate_kbps != (uint16_t)info.bitrate_kbps)
        s_track_mp3_vbr = true;
    }

    /* ---- I2S setup on first valid frame ---- */
    if (!rate_set) {
      esp_err_t err = audio_output_restart_after_seek((uint32_t)info.hz);
      ESP_LOGD(TAG, "i2s_setup hz=%d result=%s", info.hz, esp_err_to_name(err));
      if (err != ESP_OK)
        return err;
      s_sample_rate = (uint32_t)info.hz;
      rate_set      = true;
      /* CBR duration estimate only when probing did not provide one. */
      if (s_duration_ms == 0 && file_size > 0 && info.bitrate_kbps > 0) {
        long media_bytes = (probe && probe->valid)
                               ? (long)probe->media_bytes
                               : file_size;
        s_duration_ms =
            (uint32_t)((uint64_t)(unsigned long)media_bytes * 8ULL /
                       (uint64_t)info.bitrate_kbps);
      }
    } else if ((uint32_t)info.hz != s_sample_rate) {
      /* Drop frames with a different sample rate to avoid speed artifacts. */
      continue;
    }

    /* ---- write to I2S (blocks ≤ ~26 ms waiting for DMA room) ---- */
    esp_err_t err;
    if (info.channels == 1)
      err = i2s_write_stereo_from_mono(s_stereo_expand, (size_t)samples);
    else
      err = i2s_write_stereo_interleaved(s_stereo_expand, (size_t)samples * 2);
    if (err != ESP_OK)
      return err;

    decoded_samples += (uint64_t)samples;
    s_position_ms    = mp3_samples_to_ms(decoded_samples, s_sample_rate);
  }

  if (!got_audio_frame) {
    ESP_LOGW(TAG, "Invalid MP3 stream");
    return ESP_ERR_NOT_SUPPORTED;
  }

  return ESP_OK;
}

static esp_err_t play_wav_file(FILE *f) {
  wav_pcm_info_t wi;
  esp_err_t err = wav_load_pcm_info(f, &wi);
  if (err != ESP_OK)
    return err;

  s_active_wi = wi;
  s_track_is_mp3 = false;
  s_track_type = AUDIO_TRACK_TYPE_WAV;
  s_track_channels = wi.num_channels;
  s_track_bits_per_sample = wi.bits_per_sample;
  s_track_bitrate_kbps = 0;
  s_track_is_float = wi.is_ieee_float;
  s_track_mp3_vbr = false;
  s_wav_position_bytes = 0;
  s_duration_ms = wav_bytes_to_ms(&wi, wi.data_size);
  s_position_ms = 0;
  if (s_resume_after_suspend) {
    if (!wav_apply_seek_ms(f, &wi, s_resume_position_ms))
      return ESP_FAIL;
    s_resume_after_suspend = false;
  }

  /* Set up fresh I2S and pre-fill silence before enabling the amplifier, so
   * track changes start cleanly instead of popping/noisy output. */
  err = audio_output_restart_after_seek(wi.sample_rate);
  if (err != ESP_OK)
    return err;

  err = stream_wav_body(f, &wi);
  return err;
}

static esp_err_t play_mp3_file(FILE *f) {
  if (fseek(f, 0, SEEK_END) != 0)
    return ESP_FAIL;
  long file_size = ftell(f);
  if (file_size <= 0)
    return ESP_FAIL;
  if (fseek(f, 0, SEEK_SET) != 0)
    return ESP_FAIL;

  s_track_is_mp3 = true;
  s_track_type = AUDIO_TRACK_TYPE_MP3;
  s_track_channels = 0;
  s_track_bits_per_sample = 16;
  s_track_bitrate_kbps = 0;
  s_track_is_float = false;
  s_track_mp3_vbr = false;
  s_sample_rate = 0;
  s_duration_ms = 0;
  s_position_ms = 0;

  mp3_probe_t probe;
  bool probe_ok = mp3_probe_file(f, file_size, &probe);
  if (probe_ok) {
    s_sample_rate = probe.sample_rate;
    s_duration_ms = probe.duration_ms;
    s_track_channels = probe.channels;
    s_track_bitrate_kbps = probe.bitrate_kbps;
    s_track_mp3_vbr = probe.is_vbr;
  }

  /* amp_enable is deferred to stream_mp3_body after i2s_setup to avoid
   * amplifier noise during I2S initialization (mirrors the WAV path). */
  esp_err_t err = stream_mp3_body(f, file_size, probe_ok ? &probe : NULL);
  if (err != ESP_OK)
    return err;

  if (s_sample_rate > 0)
    ESP_LOGI(TAG, "MP3 streaming sample rate=%" PRIu32, s_sample_rate);

  /* Duration fallback if even the first valid frame did not yield one. */
  if (s_duration_ms == 0 && file_size > 0 && s_position_ms > 0)
    s_duration_ms = s_position_ms;

  return ESP_OK;
}

static uint8_t *audio_alloc_mp3_buf(void) {
#if CONFIG_SPIRAM
  void *p = heap_caps_malloc(MP3_IO_BUF_SZ, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (p)
    return (uint8_t *)p;
#endif
  return (uint8_t *)malloc(MP3_IO_BUF_SZ);
}

static void *audio_alloc_mp3_dec(void) {
#if CONFIG_SPIRAM
  void *p = heap_caps_malloc(sizeof(mp3dec_t),
                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (p) {
    memset(p, 0, sizeof(mp3dec_t));
    return p;
  }
#endif
  return calloc(1, sizeof(mp3dec_t));
}

static char *audio_take_pending(uint32_t *out_gen) {
  char *path = NULL;
  if (!s_req_mutex)
    return NULL;
  xSemaphoreTake(s_req_mutex, portMAX_DELAY);
  if (s_pending_path) {
    path = s_pending_path;
    s_pending_path = NULL;
    *out_gen = s_pending_gen;
  }
  xSemaphoreGive(s_req_mutex);
  return path;
}

static bool audio_has_pending_track(void) {
  if (!s_req_mutex)
    return false;
  xSemaphoreTake(s_req_mutex, portMAX_DELAY);
  bool pending = s_pending_path != NULL;
  xSemaphoreGive(s_req_mutex);
  return pending;
}

static bool audio_wait_for_pending_track(uint32_t wait_ms) {
  uint32_t elapsed = 0;
  while (elapsed < wait_ms) {
    if (audio_has_pending_track())
      return true;
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10));
    elapsed += 10;
  }
  return audio_has_pending_track();
}

static bool audio_i2s_write_all_uninterruptible(const void *data, size_t bytes) {
  const uint8_t *ptr = (const uint8_t *)data;
  size_t written = 0;
  while (written < bytes && s_tx_chan && s_i2s_enabled) {
    size_t nwritten = 0;
    esp_err_t err = i2s_channel_write(s_tx_chan, ptr + written, bytes - written,
                                      &nwritten, 100);
    if (err != ESP_OK || nwritten == 0) {
      ESP_LOGW(TAG, "transition drain write failed: %s (%u/%u bytes)",
               esp_err_to_name(err), (unsigned)written, (unsigned)bytes);
      return false;
    }
    written += nwritten;
  }
  return written == bytes;
}

static void audio_output_fade_and_drain(void) {
  if (!s_tx_chan || !s_i2s_enabled)
    return;

  /* The current DMA queue may still contain nonzero PCM when a track is
   * stopped. Append a short ramp from its last submitted stereo sample. */
  uint32_t frames = s_sample_rate * AUDIO_EDGE_FADE_MS / 1000u;
  if (frames == 0)
    frames = 1;
  if (frames > AUDIO_EDGE_FADE_MAX_FRAMES)
    frames = AUDIO_EDGE_FADE_MAX_FRAMES;
  for (uint32_t i = 0; i < frames; i++) {
    uint32_t gain = frames > 1
                        ? ((frames - 1u - i) * 32768u) / (frames - 1u)
                        : 0;
    s_edge_fade_buf[i * 2] = apply_volume_gain(s_last_output_left, gain);
    s_edge_fade_buf[i * 2 + 1] = apply_volume_gain(s_last_output_right, gain);
  }
  (void)audio_i2s_write_all_uninterruptible(s_edge_fade_buf,
                                             frames * AUDIO_I2S_FRAME_BYTES);

  /* Append a complete DMA-ring worth of silence. Writes block for freed DMA
   * descriptors, so old audio and the fade are consumed before output resumes
   * or the channel is eventually powered down. */
  size_t remaining = AUDIO_I2S_DMA_RING_BYTES;
  while (remaining > 0 && s_tx_chan && s_i2s_enabled) {
    size_t chunk = remaining < sizeof(s_silence_buf)
                       ? remaining
                       : sizeof(s_silence_buf);
    if (!audio_i2s_write_all_uninterruptible(s_silence_buf, chunk))
      break;
    remaining -= chunk;
  }
  s_last_output_left = 0;
  s_last_output_right = 0;
}

static void audio_task_main(void *arg) {
  (void)arg;
  for (;;) {
    uint32_t gen = 0;
    char *path = audio_take_pending(&gen);
    if (!path) {
      ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
      continue;
    }

    s_active_gen = gen;
    s_stop_requested = false;
    s_suspend_requested = false;
    s_audio_suspended = false;
    s_resume_after_suspend = false;
    s_resume_position_ms = 0;
    s_playing = true;
    s_paused = false;
    s_pause_started_ms = 0;
    s_position_ms = 0;
    s_duration_ms = 0;
    audio_seek_clear();

    ESP_LOGD(TAG, "start path=%s", path);
    bool is_mp3 = path_is_mp3(path);
    if (is_mp3 && (!s_mp3_dec || !s_mp3_buf)) {
      ESP_LOGE(TAG, "MP3 buffers not initialized");
      free(path);
      amp_disable();
      i2s_teardown();
      s_playing = false;
      s_paused = false;
      continue;
    }

    esp_err_t err = ESP_OK;
    for (;;) {
      FILE *f = fopen(path, "rb");
      if (!f) {
        ESP_LOGE(TAG, "fopen failed: %s errno=%d", path, errno);
        err = ESP_FAIL;
        break;
      }

      err = is_mp3 ? play_mp3_file(f) : play_wav_file(f);
      fclose(f);

      if (err != ESP_ERR_NOT_FINISHED || !s_suspend_requested)
        break;

      s_resume_position_ms = s_position_ms;
      s_audio_suspended = true;
      while (!audio_should_abort() && s_paused)
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
      if (audio_should_abort())
        break;

      s_suspend_requested = false;
      s_audio_suspended = false;
      s_resume_after_suspend = true;
      ESP_LOGI(TAG, "audio resume from %" PRIu32 "ms", s_resume_position_ms);
    }

    free(path);
    if (err == ESP_ERR_NOT_SUPPORTED)
      ESP_LOGE(TAG, "Unsupported audio format");
    else if (err != ESP_OK && err != ESP_ERR_NOT_FINISHED &&
             !audio_should_abort())
      ESP_LOGE(TAG, "Playback failed: %s", esp_err_to_name(err));

    audio_output_fade_and_drain();

    bool natural_end = !audio_should_abort();
    s_playing = false;
    s_paused = false;
    s_suspend_requested = false;
    s_audio_suspended = false;
    s_resume_after_suspend = false;

    /* Keep the powered, silent output alive across a manual/automatic track
     * change. Natural end detection runs from the UI poll; give it a brief
     * window to enqueue the next track before powering the AMP down. */
    bool switching = audio_has_pending_track();
    if (!switching && natural_end)
      switching = audio_wait_for_pending_track(200);
    if (!switching) {
      amp_disable();
      i2s_teardown();
    }
  }
}

void audio_init(void) {
  amp_gpio_configure();
  audio_update_gain(50);
  memset(s_silence_buf, 0, sizeof(s_silence_buf));

  if (!s_mp3_dec)
    s_mp3_dec = (mp3dec_t *)audio_alloc_mp3_dec();
  if (!s_mp3_buf)
    s_mp3_buf = audio_alloc_mp3_buf();
  if (!s_req_mutex)
    s_req_mutex = xSemaphoreCreateMutex();
  if (!s_audio_task) {
    if (xTaskCreate(audio_task_main, "audio_task", AUDIO_TASK_STACK_BYTES,
                    NULL, AUDIO_TASK_PRIORITY, &s_audio_task) != pdPASS) {
      ESP_LOGE(TAG, "xTaskCreate(audio_task) failed");
      s_audio_task = NULL;
    }
  }
}

void audio_stop_playback(void) {
  s_stop_requested = true;
  if (s_req_mutex) {
    xSemaphoreTake(s_req_mutex, portMAX_DELAY);
    free(s_pending_path);
    s_pending_path = NULL;
    s_play_gen++;
    xSemaphoreGive(s_req_mutex);
  }
  if (s_audio_task)
    xTaskNotifyGive(s_audio_task);
}

bool audio_is_playing(void) { return s_playing; }

void audio_set_volume(uint8_t pct) { audio_update_gain(pct); }

uint8_t audio_get_volume(void) { return s_volume; }

void audio_set_eq_preset(int preset) { eq_set_preset((eq_preset_t)preset); }

int audio_get_eq_preset(void) { return (int)eq_get_preset(); }

void audio_pause(void) {
  if (s_playing && !s_paused) {
    s_pause_started_ms = audio_now_ms();
    s_paused = true;
    amp_disable();
  }
}

void audio_resume(void) {
  if (s_playing && s_paused) {
    s_paused = false;
    s_pause_started_ms = 0;
    if (!s_suspend_requested && !s_audio_suspended)
      amp_enable();
    if (s_audio_task)
      xTaskNotifyGive(s_audio_task);
  }
}

void audio_toggle_pause(void) {
  if (!s_playing)
    return;
  if (s_paused)
    audio_resume();
  else
    audio_pause();
}

bool audio_is_paused(void) { return s_paused; }

void audio_set_screen_off(bool screen_off) { s_screen_off = screen_off; }

void audio_seek_seconds(int delta) {
  if (!s_playing || delta == 0)
    return;
  uint32_t now = audio_now_ms();
  portENTER_CRITICAL(&s_seek_mux);
  if (s_seek_pending) {
    s_seek_delta_sec += delta;
  } else {
    s_seek_delta_sec = delta;
    s_seek_base_ms = s_position_ms;
    s_seek_pending = true;
  }
  s_seek_request_ms = now;
  portEXIT_CRITICAL(&s_seek_mux);
}

uint32_t audio_get_position_ms(void) { return s_position_ms; }

uint32_t audio_get_duration_ms(void) { return s_duration_ms; }

bool audio_get_track_info(audio_track_info_t *out) {
  if (!out)
    return false;

  audio_track_info_t ti = { 0 };
  ti.type = s_track_type;
  if (ti.type == AUDIO_TRACK_TYPE_NONE)
    ti.type = s_track_is_mp3 ? AUDIO_TRACK_TYPE_MP3 : AUDIO_TRACK_TYPE_WAV;

  ti.sample_rate_hz   = s_sample_rate;
  ti.channels         = s_track_channels;
  ti.bits_per_sample  = s_track_bits_per_sample;
  ti.bitrate_kbps     = s_track_bitrate_kbps;
  ti.is_float         = s_track_is_float;
  ti.mp3_vbr          = s_track_mp3_vbr;
  *out = ti;
  return true;
}

void audio_play_file_async(const char *path) {
  if (!path)
    return;

  size_t len = strlen(path) + 1;
  char *copy = (char *)malloc(len);
  if (!copy)
    return;
  memcpy(copy, path, len);

  /* Abort current playback first, then publish the new track. */
  s_stop_requested = true;
  if (!s_req_mutex) {
    free(copy);
    return;
  }
  xSemaphoreTake(s_req_mutex, portMAX_DELAY);
  free(s_pending_path);
  s_pending_path = copy;
  s_play_gen++;
  s_pending_gen = s_play_gen;
  xSemaphoreGive(s_req_mutex);

  if (s_audio_task)
    xTaskNotifyGive(s_audio_task);
}

void audio_play_wav_async(const char *path) { audio_play_file_async(path); }
