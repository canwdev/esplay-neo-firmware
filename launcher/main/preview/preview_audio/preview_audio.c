#include "preview_audio.h"
#include "preview_audio_lrc.h"
#include "preview_audio_playlist.h"
#include "preview_audio_tags.h"
#include "preview_audio_ui.h"
#include "preview_image_decode.h"
#include "text/text_encoding.h"

#include "ui_backlight.h"

#include "audio.h"
#include "eq.h"
#include "id3.h"
#include "file_manager.h"
#include "hal_settings.h"
#include "input_bridge.h"
#include "input_repeat.h"
#include "platform_log.h"
#include "platform_mem.h"
#include "platform_thread.h"
#include "platform_time.h"
#include "ui_home.h"
#include "ui_settings.h"

#ifdef TARGET_SIM
#include "sim_compat.h"
#else
#include "esp_random.h"
#endif

#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static const char *TAG = "preview_audio";

#define PREVIEW_AUDIO_LOGI(...) platform_log(PLATFORM_LOG_DEBUG, TAG, __VA_ARGS__)
#define PREVIEW_AUDIO_LOGW(...) platform_log(PLATFORM_LOG_WARN, TAG, __VA_ARGS__)
#define PREVIEW_AUDIO_LOGE(...) platform_log(PLATFORM_LOG_ERROR, TAG, __VA_ARGS__)

static void preview_audio_wait_ms(uint32_t ms) {
  platform_sleep_ms(ms);
}

#define AUDIO_SEEK_STEP_SECONDS   5
#define AUDIO_ADJUST_ACCEL_EVERY  4
#define AUDIO_ADJUST_MAX_SCALE    4

static audio_playlist_t   s_pl;
static audio_ui_t         s_ui;
static audio_tag_cache_t  s_tag_cache;
static char    s_current_path[AUDIO_PATH_MAX];
static bool    s_active;
static bool    s_session_active;
static bool    s_close_to_background;
static play_mode_t s_play_mode;
/* Set true once the current track is confirmed playing; cleared on track end
 * or when a new track is started, to gate auto-advance triggering. */
static bool s_track_confirmed_playing;
static input_repeat_state_t s_volume_repeat;
static input_repeat_state_t s_seek_repeat;

static audio_track_info_t s_last_ti;
static bool s_last_ti_valid;
static char s_tech_buf[128];
static image_document_t s_cover;
static bool s_cover_ready;
static bool s_cover_cache_valid;
static char s_cover_cache_dir[AUDIO_PATH_MAX];
static char s_cover_cache_path[AUDIO_PATH_MAX];
static uint32_t s_cover_cache_ms;

#define AUDIO_META_TASK_STACK 16384
#define AUDIO_META_TASK_PRIO  1

typedef struct {
  uint32_t generation;
  audio_tag_cache_t tag_cache;
  char lyrics[LRC_RAW_MAX];
  bool lyrics_vtt;
  image_document_t cover;
  bool has_cover;
} audio_meta_result_t;

static void *s_meta_mutex;
static void *s_meta_event;
static bool s_meta_worker_started;
static uint32_t s_meta_generation;
static char s_meta_request_path[AUDIO_PATH_MAX];
static uint32_t s_meta_request_gen;
static bool s_meta_request_valid;
static audio_meta_result_t *s_meta_pending;
static bool s_meta_pending_valid;
static bool s_meta_track_valid;
static bool s_meta_track_enabled;
static bool s_meta_track_loaded;
static bool s_meta_track_requested;
static bool s_persist_armed;
static bool s_persist_path_dirty;
static char s_persist_pending_path[AUDIO_PATH_MAX];
static uint32_t s_persist_path_changed_ms;

static const char *preview_audio_current_path(void);
static void preview_audio_reset_session_state(void);
static void preview_audio_stop_session_internal(void);
static void preview_audio_session_tick(bool force_ui);
static bool preview_audio_prepare_session(const char *path, char *shared_names,
                                          int shared_count, int shared_index,
                                          int shared_name_stride,
                                          const char *cwd_override);
static void preview_audio_persist_state(bool armed);
static bool preview_audio_path_exists(const char *path);
static void preview_audio_update_ui(bool force);

static const input_repeat_config_t s_audio_adjust_repeat = {
    .initial_delay_ms = 400,
    .repeat_delay_ms = 80,
    .accel_every = AUDIO_ADJUST_ACCEL_EVERY,
    .max_scale = AUDIO_ADJUST_MAX_SCALE,
};

/* Seek hold advances more slowly than volume so a long press does not jump
 * straight past the end of a normal song. */
static const input_repeat_config_t s_seek_repeat_config = {
    .initial_delay_ms = 350,
    .repeat_delay_ms = 160,
    .accel_every = 6,
    .max_scale = 2,
};

/* ------------------------------------------------------------------ helpers */

static bool preview_audio_path_exists(const char *path) {
  if (!path || path[0] == '\0')
    return false;
#ifdef TARGET_SIM
  bool is_dir = false;
  bool is_reg = false;
  unsigned long size = 0;
  unsigned long winerr = 0;
  return sim_path_get_info_utf8(path, &is_dir, &is_reg, &size, &winerr) && is_reg;
#else
  struct stat st;
  return stat(path, &st) == 0 && S_ISREG(st.st_mode);
#endif
}

static void preview_audio_persist_path(bool force) {
  if (!s_persist_path_dirty)
    return;
  if (!force && (ui_backlight_is_off() ||
                 (uint32_t)(platform_millis() - s_persist_path_changed_ms) <
                     5000u))
    return;
  hal_settings_save_str(SettingMusicSessionPath, s_persist_pending_path);
  s_persist_path_dirty = false;
}

static void preview_audio_persist_state(bool armed) {
  if (armed) {
    if (!s_persist_armed)
      hal_settings_save(SettingMusicSessionArmed, 1);
    s_persist_armed = true;
    if (s_current_path[0] != '\0') {
      strlcpy(s_persist_pending_path, s_current_path,
              sizeof(s_persist_pending_path));
      s_persist_path_dirty = true;
      s_persist_path_changed_ms = platform_millis();
    }
    return;
  }

  preview_audio_persist_path(true);
  hal_settings_save(SettingMusicSessionArmed, 0);
  if (s_current_path[0] != '\0')
    hal_settings_save_str(SettingMusicSessionPath, s_current_path);
  s_persist_armed = false;
}

static void preview_audio_sync_file_manager_cwd(void) {
  if (s_pl.cwd[0] != '\0')
    fm_set_cwd(s_pl.cwd);
}

static bool preview_audio_cover_join(char *out, size_t out_sz,
                                     const char *dir, const char *name) {
  strlcpy(out, dir, out_sz);
  if (strlcat(out, "/", out_sz) >= out_sz)
    return false;
  if (strlcat(out, name, out_sz) >= out_sz)
    return false;
  return true;
}

static bool preview_audio_try_cover_path(const char *path,
                                         image_document_t *out) {
  image_kind_t kind = image_kind_for_path(path);
  if (kind != IMAGE_KIND_JPEG && kind != IMAGE_KIND_PNG)
    return false;
  if (!preview_audio_path_exists(path))
    return false;
  return image_document_open(path, kind, AUDIO_UI_COVER_MAX_DIM,
                             AUDIO_UI_COVER_MAX_DIM, out);
}

static bool preview_audio_load_cover(const char *audio_path,
                                     const mp3_tags_t *tags,
                                     image_document_t *out) {
  if (tags && tags->picture && tags->picture_size > 0 &&
      tags->picture_type != MP3_PICTURE_NONE) {
    image_kind_t kind = (tags->picture_type == MP3_PICTURE_PNG)
                            ? IMAGE_KIND_PNG
                            : IMAGE_KIND_JPEG;
    size_t picture_size = tags->picture_size;
    if (kind == IMAGE_KIND_PNG) {
      size_t compact = 0;
      if (image_png_make_single_idat(tags->picture, picture_size, &compact))
        picture_size = compact;
    }
    if (image_document_open_mem(tags->picture, picture_size, kind,
                                AUDIO_UI_COVER_MAX_DIM,
                                AUDIO_UI_COVER_MAX_DIM, out))
      return true;
  }

  if (!audio_path)
    return false;
  char dir[AUDIO_PATH_MAX];
  const char *slash = strrchr(audio_path, '/');
  if (!slash) {
    strlcpy(dir, ".", sizeof(dir));
  } else {
    size_t len = (size_t)(slash - audio_path);
    if (len == 0)
      len = 1;
    if (len >= sizeof(dir))
      return false;
    memcpy(dir, audio_path, len);
    dir[len] = '\0';
  }

  uint32_t now = platform_millis();
  if (s_cover_cache_valid && strcmp(dir, s_cover_cache_dir) == 0 &&
      (uint32_t)(now - s_cover_cache_ms) < 60000u) {
    if (s_cover_cache_path[0] == '\0')
      return false;
    if (preview_audio_try_cover_path(s_cover_cache_path, out))
      return true;
    s_cover_cache_valid = false;
  }

  char candidate[AUDIO_PATH_MAX];
  static const char *const names[] = {"cover.jpg", "cover.png"};
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    if (!preview_audio_cover_join(candidate, sizeof(candidate), dir, names[i]))
      continue;
    if (preview_audio_try_cover_path(candidate, out)) {
      strlcpy(s_cover_cache_dir, dir, sizeof(s_cover_cache_dir));
      strlcpy(s_cover_cache_path, candidate, sizeof(s_cover_cache_path));
      s_cover_cache_ms = now;
      s_cover_cache_valid = true;
      return true;
    }
  }
  strlcpy(s_cover_cache_dir, dir, sizeof(s_cover_cache_dir));
  s_cover_cache_path[0] = '\0';
  s_cover_cache_ms = now;
  s_cover_cache_valid = true;
  return false;
}

static void preview_audio_release_cover(void) {
  audio_ui_clear_cover(&s_ui);
  image_document_release(&s_cover);
  s_cover_ready = false;
}

/* ------------------------------------------------------------------ metadata worker */

static void *preview_audio_meta_mutex(void) {
  if (!s_meta_mutex)
    s_meta_mutex = platform_mutex_create();
  return s_meta_mutex;
}

static void preview_audio_meta_result_free(audio_meta_result_t *res) {
  if (!res)
    return;
  image_document_release(&res->cover);
  platform_free(res);
}

static void preview_audio_meta_clear_pending_locked(void) {
  if (s_meta_pending) {
    preview_audio_meta_result_free(s_meta_pending);
    s_meta_pending = NULL;
  }
  s_meta_pending_valid = false;
}

static int preview_audio_lyric_suffix_rank(const char *suffix, size_t len) {
  static const char *const preferred[] = {
      "zh-cn", "zh-hans", "zh.hans", "zh", "chs", "sc", "chi",
      "简体中文", "简中", "简体", "简体字", "zh-tw", "zh-hant",
      "zh.hant", "cht", "tc", "繁体中文", "繁體中文", "繁中",
      "繁体", "繁体字", "en", "eng", "english", "英文", "英语",
      "ja", "jpn", "japanese", "日文", "日语", "ko", "kor",
      "korean", "韩文", "韩语", "特效版", "特效", "中英", "双语",
      "中英双语",
  };
  for (size_t i = 0; i < sizeof(preferred) / sizeof(preferred[0]); i++) {
    if (strlen(preferred[i]) == len && strncasecmp(suffix, preferred[i], len) == 0)
      return (int)i;
  }
  return (int)(sizeof(preferred) / sizeof(preferred[0]));
}

static bool preview_audio_sidecar_is_regular(const char *dir,
                                              const char *name) {
  char full[AUDIO_PATH_MAX];
  strlcpy(full, dir, sizeof(full));
  if (full[0] && full[strlen(full) - 1] != '/' &&
      strlcat(full, "/", sizeof(full)) >= sizeof(full))
    return false;
  if (strlcat(full, name, sizeof(full)) >= sizeof(full))
    return false;
#ifdef TARGET_SIM
  bool is_dir = false;
  bool is_reg = false;
  unsigned long size = 0;
  unsigned long winerr = 0;
  return sim_path_get_info_utf8(full, &is_dir, &is_reg, &size, &winerr) && is_reg;
#else
  struct stat st;
  return stat(full, &st) == 0 && S_ISREG(st.st_mode);
#endif
}

/** Find one same-directory lyric sidecar: exact basename first, then suffixes. */
static bool preview_audio_find_lyric_sidecar(const char *audio_path,
                                              char *out_path,
                                              size_t out_path_size,
                                              bool *out_vtt) {
  if (!audio_path || !out_path || out_path_size == 0)
    return false;
  const char *slash = strrchr(audio_path, '/');
  const char *base = slash ? slash + 1 : audio_path;
  const char *dot = strrchr(base, '.');
  size_t stem_len = dot ? (size_t)(dot - base) : strlen(base);
  if (stem_len == 0 || stem_len >= AUDIO_PATH_MAX)
    return false;

  char stem[AUDIO_PATH_MAX];
  memcpy(stem, base, stem_len);
  stem[stem_len] = '\0';

  char dir[AUDIO_PATH_MAX];
  if (!slash) {
    strlcpy(dir, ".", sizeof(dir));
  } else {
    size_t dir_len = (size_t)(slash - audio_path);
    if (dir_len == 0)
      dir_len = 1;
    if (dir_len >= sizeof(dir))
      return false;
    memcpy(dir, audio_path, dir_len);
    dir[dir_len] = '\0';
  }

  DIR *directory = opendir(dir);
  if (!directory)
    return false;

  char chosen[AUDIO_PATH_MAX] = "";
  int chosen_ext_rank = 99;
  int chosen_suffix_rank = 0x7fffffff;
  bool chosen_exact = false;
  struct dirent *entry;
  while ((entry = readdir(directory)) != NULL) {
    const char *name = entry->d_name;
    if (!name || entry->d_type == DT_DIR)
      continue;

    size_t name_len = strlen(name);
    int ext_rank = -1;
    size_t ext_len = 0;
    if (name_len >= 4 && strcasecmp(name + name_len - 4, ".lrc") == 0) {
      ext_rank = 0;
      ext_len = 4;
    } else if (name_len >= 4 && strcasecmp(name + name_len - 4, ".vtt") == 0) {
      ext_rank = 1;
      ext_len = 4;
    }
    if (ext_rank < 0 || !preview_audio_sidecar_is_regular(dir, name))
      continue;

    bool exact = name_len == stem_len + ext_len &&
                 strncasecmp(name, stem, stem_len) == 0;
    int suffix_rank = 0x7fffffff;
    if (!exact) {
      if (name_len <= stem_len + 1 + ext_len || name[stem_len] != '.' ||
          strncasecmp(name, stem, stem_len) != 0)
        continue;
      const char *suffix = name + stem_len + 1;
      size_t suffix_len = name_len - stem_len - 1 - ext_len;
      suffix_rank = preview_audio_lyric_suffix_rank(suffix, suffix_len);
    }

    bool better = false;
    if (exact != chosen_exact)
      better = exact;
    else if (exact && ext_rank != chosen_ext_rank)
      better = ext_rank < chosen_ext_rank;
    else if (!exact && suffix_rank != chosen_suffix_rank)
      better = suffix_rank < chosen_suffix_rank;
    else if (ext_rank != chosen_ext_rank)
      better = ext_rank < chosen_ext_rank;
    else if (chosen[0] == '\0' || strcasecmp(name, chosen) < 0)
      better = true;
    if (better && strlen(name) < sizeof(chosen)) {
      strlcpy(chosen, name, sizeof(chosen));
      chosen_ext_rank = ext_rank;
      chosen_suffix_rank = suffix_rank;
      chosen_exact = exact;
    }
  }
  closedir(directory);
  if (!chosen[0])
    return false;

  strlcpy(out_path, dir, out_path_size);
  if (out_path[0] && out_path[strlen(out_path) - 1] != '/' &&
      strlcat(out_path, "/", out_path_size) >= out_path_size)
    return false;
  if (strlcat(out_path, chosen, out_path_size) >= out_path_size)
    return false;
  if (out_vtt)
    *out_vtt = chosen_ext_rank == 1;
  return true;
}

static FILE *preview_audio_lyrics_fopen(const char *path) {
#ifdef TARGET_SIM
  unsigned long winerr = 0;
  return sim_fopen_utf8(path, "rb", &winerr);
#else
  return fopen(path, "rb");
#endif
}

static bool preview_audio_read_sidecar(const char *audio_path,
                                        audio_meta_result_t *res) {
  char path[AUDIO_PATH_MAX];
  bool is_vtt = false;
  if (!preview_audio_find_lyric_sidecar(audio_path, path, sizeof(path), &is_vtt))
    return false;
  FILE *file = preview_audio_lyrics_fopen(path);
  if (!file)
    return false;
  uint8_t *raw = (uint8_t *)platform_malloc_prefer_psram(LRC_RAW_MAX);
  if (!raw) {
    fclose(file);
    return false;
  }
  size_t count = fread(raw, 1, LRC_RAW_MAX - 1, file);
  bool truncated = count == LRC_RAW_MAX - 1 && fgetc(file) != EOF;
  bool read_error = ferror(file) != 0;
  fclose(file);
  if (read_error || count == 0) {
    platform_free(raw);
    return false;
  }
  if (truncated) {
    size_t complete = 0;
    for (size_t i = 0; i < count; i++) {
      if (raw[i] == '\r' || raw[i] == '\n')
        complete = i + 1;
    }
    if (complete > 0)
      count = complete;
    PREVIEW_AUDIO_LOGW("lyrics sidecar truncated at %u bytes: %s",
                       (unsigned)count, path);
  }

  size_t bom_skip = 0;
  size_t sample_len = count < TEXT_ENCODING_DETECT_SAMPLE
                          ? count
                          : TEXT_ENCODING_DETECT_SAMPLE;
  text_encoding_t encoding =
      text_encoding_detect(raw, sample_len, &bom_skip);
  if (bom_skip > count)
    bom_skip = count;
  size_t decoded = text_encoding_decode_to_utf8(
      encoding, raw + bom_skip, count - bom_skip, res->lyrics,
      sizeof(res->lyrics));
  platform_free(raw);
  if (decoded == 0)
    return false;
  res->lyrics_vtt = is_vtt;
  return true;
}

static audio_meta_result_t *preview_audio_meta_parse(const char *path) {
  audio_meta_result_t *res =
      (audio_meta_result_t *)platform_malloc_prefer_psram(sizeof(*res));
  if (!res)
    return NULL;
  memset(res, 0, sizeof(*res));

  const char *base = strrchr(path, '/');
  base = base ? base + 1 : path;

  mp3_tags_t *tags = NULL;
  bool has_tags = false;
  if (fm_is_mp3_filename(base)) {
    tags = (mp3_tags_t *)platform_malloc_prefer_psram(sizeof(*tags));
    if (tags)
      has_tags = mp3_read_tags(path, tags);
  }

  audio_tag_cache_t cache;
  audio_tag_cache_init(&cache);
  audio_tag_cache_from_id3(&cache, base, has_tags ? tags : NULL);
  res->tag_cache = cache;

  if (has_tags && tags && tags->lyrics[0]) {
    strlcpy(res->lyrics, tags->lyrics, sizeof(res->lyrics));
  } else {
    preview_audio_read_sidecar(path, res);
  }

  res->has_cover =
      preview_audio_load_cover(path, has_tags ? tags : NULL, &res->cover);

  if (tags) {
    mp3_tags_release(tags);
    platform_free(tags);
  }
  return res;
}

static void preview_audio_meta_worker(void *arg) {
  (void)arg;
  for (;;) {
    char path[AUDIO_PATH_MAX];
    uint32_t gen = 0;
    bool have_request = false;

    void *mutex = preview_audio_meta_mutex();
    platform_mutex_lock(mutex);
    if (s_meta_request_valid) {
      strlcpy(path, s_meta_request_path, sizeof(path));
      gen = s_meta_request_gen;
      s_meta_request_valid = false;
      have_request = true;
    }
    platform_mutex_unlock(mutex);

    if (!have_request) {
      platform_event_wait(s_meta_event, UINT32_MAX);
      continue;
    }

    /* Give the audio task a moment to open the file and start playback
     * before the worker starts reading ID3 data / decoding cover art. */
    platform_sleep_ms(60);
    bool still_current = false;
    platform_mutex_lock(mutex);
    still_current = (gen == s_meta_generation);
    platform_mutex_unlock(mutex);
    if (!still_current)
      continue;

    /* True screen-off mode defers metadata/cover loading until the display
     * is lit again. Re-queue the request so a wake racing with the main loop
     * still picks it up, while a screen-off cancel invalidates the generation. */
    if (ui_backlight_is_off()) {
      platform_mutex_lock(mutex);
      if (gen == s_meta_generation && gen == s_meta_request_gen &&
          !s_meta_request_valid) {
        strlcpy(s_meta_request_path, path, sizeof(s_meta_request_path));
        s_meta_request_valid = true;
      }
      platform_mutex_unlock(mutex);
      platform_event_wait(s_meta_event, UINT32_MAX);
      continue;
    }

    audio_meta_result_t *res = preview_audio_meta_parse(path);
    if (!res)
      continue;
    res->generation = gen;

    bool published = false;
    platform_mutex_lock(mutex);
    if (gen == s_meta_generation) {
      preview_audio_meta_clear_pending_locked();
      s_meta_pending = res;
      s_meta_pending_valid = true;
      published = true;
    }
    platform_mutex_unlock(mutex);

    if (!published)
      preview_audio_meta_result_free(res);
  }
}

static void preview_audio_meta_ensure_worker(void) {
  if (s_meta_worker_started)
    return;
  if (!preview_audio_meta_mutex()) {
    PREVIEW_AUDIO_LOGW("metadata mutex alloc failed");
    return;
  }
  if (!s_meta_event)
    s_meta_event = platform_event_create();
  if (!s_meta_event) {
    PREVIEW_AUDIO_LOGW("metadata event alloc failed");
    return;
  }
  if (platform_thread_start("audio_meta", preview_audio_meta_worker, NULL,
                            AUDIO_META_TASK_STACK, AUDIO_META_TASK_PRIO)) {
    s_meta_worker_started = true;
  } else {
    PREVIEW_AUDIO_LOGW("metadata worker start failed");
  }
}

static void preview_audio_meta_cancel(void) {
  void *mutex = preview_audio_meta_mutex();
  platform_mutex_lock(mutex);
  s_meta_generation++;
  s_meta_request_valid = false;
  preview_audio_meta_clear_pending_locked();
  platform_mutex_unlock(mutex);
}

static void preview_audio_meta_set_loading(bool loading) {
  if (s_active)
    audio_ui_set_loading(&s_ui, loading);
}

static void preview_audio_meta_request(const char *path) {
  if (!path || path[0] == '\0') {
    preview_audio_meta_cancel();
    return;
  }
  void *mutex = preview_audio_meta_mutex();
  platform_mutex_lock(mutex);
  s_meta_generation++;
  uint32_t gen = s_meta_generation;
  s_meta_request_valid = false;
  preview_audio_meta_clear_pending_locked();
  strlcpy(s_meta_request_path, path, sizeof(s_meta_request_path));
  s_meta_request_gen = gen;
  s_meta_request_valid = true;
  platform_mutex_unlock(mutex);
  preview_audio_meta_ensure_worker();
  platform_event_signal(s_meta_event);
}

static void preview_audio_meta_maybe_request(void) {
  if (!s_meta_track_valid || !s_meta_track_enabled)
    return;
  if (!ui_settings_music_metadata_enabled())
    return;
  if (s_meta_track_loaded || s_meta_track_requested)
    return;
  if (ui_backlight_is_off()) {
    PREVIEW_AUDIO_LOGI("metadata deferred (screen off): %s", s_current_path);
    return;
  }
  s_meta_track_requested = true;
  preview_audio_meta_set_loading(true);
  PREVIEW_AUDIO_LOGI("metadata request: %s", s_current_path);
  preview_audio_meta_request(s_current_path);
  if (!s_meta_worker_started) {
    s_meta_track_requested = false;
    preview_audio_meta_set_loading(false);
  }
}

static void preview_audio_meta_screen_gate(void) {
  if (!s_meta_track_valid)
    return;
  if (ui_backlight_is_off()) {
    if (s_meta_track_requested) {
      preview_audio_meta_cancel();
      s_meta_track_requested = false;
      preview_audio_meta_set_loading(false);
      PREVIEW_AUDIO_LOGI("metadata deferred (screen off): %s", s_current_path);
    }
    return;
  }
  if (s_meta_track_enabled)
    preview_audio_meta_maybe_request();
}

static void preview_audio_meta_set_fallback(const char *path) {
  const char *base = path ? fm_base_name(path) : "";
  audio_tag_cache_init(&s_tag_cache);
  audio_tag_cache_from_id3(&s_tag_cache, base, NULL);
  preview_audio_lrc_parse(NULL);
  preview_audio_lrc_seek_reset();
  if (s_ui.tag_title_label && lv_obj_is_valid(s_ui.tag_title_label))
    lv_label_set_text(s_ui.tag_title_label, s_tag_cache.title);
  if (s_ui.tag_artist_label && lv_obj_is_valid(s_ui.tag_artist_label))
    lv_label_set_text(s_ui.tag_artist_label, "");
  preview_audio_release_cover();
}

static void preview_audio_meta_consume_result(void) {
  audio_meta_result_t *res = NULL;
  void *mutex = preview_audio_meta_mutex();
  platform_mutex_lock(mutex);
  if (s_meta_pending_valid && s_meta_pending) {
    if (s_meta_pending->generation == s_meta_generation)
      res = s_meta_pending;
    else
      preview_audio_meta_result_free(s_meta_pending);
    s_meta_pending = NULL;
    s_meta_pending_valid = false;
  }
  platform_mutex_unlock(mutex);

  if (!res)
    return;
  if (!ui_settings_music_metadata_enabled() || ui_backlight_is_off()) {
    preview_audio_meta_result_free(res);
    s_meta_track_requested = false;
    preview_audio_meta_set_loading(false);
    return;
  }

  s_tag_cache = res->tag_cache;
  if (s_ui.tag_title_label && lv_obj_is_valid(s_ui.tag_title_label))
    lv_label_set_text(s_ui.tag_title_label, s_tag_cache.title);
  if (s_ui.tag_artist_label && lv_obj_is_valid(s_ui.tag_artist_label))
    lv_label_set_text(s_ui.tag_artist_label, s_tag_cache.artist);

  if (res->lyrics[0] && res->lyrics_vtt)
    preview_audio_lrc_parse_vtt(res->lyrics);
  else
    preview_audio_lrc_parse(res->lyrics[0] ? res->lyrics : NULL);
  preview_audio_lrc_seek_reset();

  if (res->has_cover && res->cover.pixels) {
    if (s_active)
      audio_ui_set_cover(&s_ui, res->cover.pixels, res->cover.width,
                         res->cover.height);
    image_document_release(&s_cover);
    memset(&s_cover, 0, sizeof(s_cover));
    s_cover = res->cover;
    memset(&res->cover, 0, sizeof(res->cover));
    s_cover_ready = true;
  } else {
    preview_audio_release_cover();
  }

  s_last_ti_valid = false;
  s_meta_track_loaded = true;
  s_meta_track_requested = false;
  preview_audio_meta_set_loading(false);
  if (s_active)
    preview_audio_update_ui(true);
  preview_audio_meta_result_free(res);
}

static void preview_audio_meta_apply_setting(void) {
  if (!s_meta_track_valid)
    return;
  bool enabled = ui_settings_music_metadata_enabled();
  if (enabled == s_meta_track_enabled)
    return;
  s_meta_track_enabled = enabled;

  s_last_ti_valid = false;
  s_meta_track_loaded = false;
  s_meta_track_requested = false;
  preview_audio_meta_set_loading(false);
  if (!enabled)
    preview_audio_meta_cancel();
  preview_audio_meta_set_fallback(s_current_path);
  if (enabled)
    preview_audio_meta_maybe_request();
  if (s_active)
    preview_audio_update_ui(true);
}

/* ------------------------------------------------------------------ can_open */

static bool preview_audio_can_open(const char *path) {
  return fm_is_playable_audio_filename(fm_base_name(path));
}

/* ------------------------------------------------------------------ UI update (glue: collects state → ui module) */

static void preview_audio_update_ui(bool force) {
  if (!s_active)
    return;
  bool fully_off = ui_backlight_is_off();
  audio_ui_set_marquee_enabled(&s_ui, !fully_off);
  if (fully_off)
    return;

  /* Lyrics need tight timing; update them on every poll tick (20 ms) instead
   * of waiting for the 250 ms throttle used by progress/time/tech widgets. */
  uint32_t pos = audio_get_position_ms();
  audio_ui_update_lyrics(&s_ui, preview_audio_lrc_current_group(pos), force);

  uint32_t now = lv_tick_get();
  if (!force && (uint32_t)(now - s_ui.last_ui_ms) < 250)
    return;
  s_ui.last_ui_ms = now;

  uint32_t dur = audio_get_duration_ms();
  if (dur == 0)
    dur = 1;
  int progress = (int32_t)(pos * 100 / dur);

  audio_track_info_t ti = {0};
  bool have_ti = audio_get_track_info(&ti);
  if (!s_last_ti_valid || have_ti != s_last_ti_valid ||
      memcmp(&ti, &s_last_ti, sizeof(ti)) != 0) {
    audio_tag_format_tech(s_tech_buf, sizeof(s_tech_buf),
                          have_ti ? &ti : NULL);
    s_last_ti = ti;
    s_last_ti_valid = have_ti;
  }

  audio_ui_snap_t snap = {
    .progress    = progress,
    .volume      = audio_get_volume(),
    .pos_sec     = pos / 1000,
    .dur_sec     = dur / 1000,
    .paused      = audio_is_paused(),
    .playing     = audio_is_playing(),
    .track_index = s_pl.current_index,
    .track_count = s_pl.count,
    .tech_text   = s_tech_buf,
  };

  audio_ui_update(&s_ui, force, &snap);
}

/* ------------------------------------------------------------------ volume / seek */

static void preview_audio_apply_volume_delta(int delta) {
  if (delta == 0)
    return;
  int v = (int)audio_get_volume() + delta;
  if (v < 0)
    v = 0;
  if (v > 100)
    v = 100;
  audio_set_volume((uint8_t)v);
  ui_settings_sync_volume((uint8_t)v);
  audio_ui_set_volume(&s_ui, (uint8_t)v);
}

static void preview_audio_apply_seek_delta(int delta_seconds) {
  if (delta_seconds == 0)
    return;

  uint32_t pos_ms = audio_get_position_ms();
  uint32_t dur_ms = audio_get_duration_ms();
  int clamped_delta = delta_seconds;

  if (delta_seconds > 0 && dur_ms > 0) {
    if (pos_ms >= dur_ms)
      return;
    uint32_t remaining_ms = dur_ms - pos_ms;
    int max_forward_sec = (int)((remaining_ms - 1) / 1000);
    if (max_forward_sec <= 0)
      return;
    if (clamped_delta > max_forward_sec)
      clamped_delta = max_forward_sec;
  } else if (delta_seconds < 0) {
    int max_backward_sec = (int)(pos_ms / 1000);
    if (max_backward_sec <= 0)
      return;
    if (-clamped_delta > max_backward_sec)
      clamped_delta = -max_backward_sec;
  }

  if (clamped_delta == 0)
    return;

  audio_seek_seconds(clamped_delta);
  preview_audio_lrc_seek_reset();
  preview_audio_update_ui(true);
}

static void preview_audio_reset_adjust_repeats(void) {
  input_repeat_reset(&s_volume_repeat);
  input_repeat_reset(&s_seek_repeat);
}

static void preview_audio_volume_hold_tick(const input_gamepad_state *gp) {
  bool up   = gp->values[GAMEPAD_INPUT_UP] == 1;
  bool down = gp->values[GAMEPAD_INPUT_DOWN] == 1;

  int held_count = (up ? 1 : 0) + (down ? 1 : 0);
  if (held_count != 1) {
    input_repeat_reset(&s_volume_repeat);
    return;
  }

  uint32_t now = lv_tick_get();
  uint32_t dir = up ? GAMEPAD_INPUT_UP : GAMEPAD_INPUT_DOWN;
  uint16_t repeat_count = 0;
  if (!input_repeat_tick(&s_volume_repeat, true, dir, now,
                         &s_audio_adjust_repeat, &repeat_count))
    return;
  int scale = input_repeat_scale_for_count(&s_audio_adjust_repeat, repeat_count);
  preview_audio_apply_volume_delta((up ? 1 : -1) * scale);
}

static void preview_audio_seek_hold_tick(const input_gamepad_state *gp) {
  bool left = gp->values[GAMEPAD_INPUT_LEFT] == 1;
  bool right = gp->values[GAMEPAD_INPUT_RIGHT] == 1;

  int held_count = (left ? 1 : 0) + (right ? 1 : 0);
  if (held_count != 1) {
    input_repeat_reset(&s_seek_repeat);
    return;
  }

  uint32_t now = lv_tick_get();
  uint32_t dir = right ? GAMEPAD_INPUT_RIGHT : GAMEPAD_INPUT_LEFT;
  uint16_t repeat_count = 0;
  if (!input_repeat_tick(&s_seek_repeat, true, dir, now,
                         &s_seek_repeat_config, &repeat_count))
    return;

  int scale = input_repeat_scale_for_count(&s_seek_repeat_config, repeat_count);
  int delta = AUDIO_SEEK_STEP_SECONDS * scale;
  preview_audio_apply_seek_delta((right ? 1 : -1) * delta);
}

/* ------------------------------------------------------------------ playback */

static void preview_audio_start_track(const char *path) {
  PREVIEW_AUDIO_LOGI("start_track: %s", path);
  strlcpy(s_current_path, path, sizeof(s_current_path));
  s_track_confirmed_playing = false;

  /* Start audio first; metadata parsing and cover decoding happen on a
   * background worker so track switches never delay or interrupt playback. */
  preview_audio_persist_state(true);
  audio_play_file_async(path);

  bool meta_enabled = ui_settings_music_metadata_enabled();
  s_meta_track_valid = true;
  s_meta_track_enabled = meta_enabled;
  s_meta_track_loaded = false;
  s_meta_track_requested = false;
  preview_audio_meta_set_loading(false);

  audio_ui_set_title(&s_ui, fm_base_name(path));
  preview_audio_meta_set_fallback(path);
  preview_audio_lrc_parse(NULL);
  preview_audio_lrc_seek_reset();

  s_last_ti_valid = false;
  audio_ui_reset_track(&s_ui);

  if (meta_enabled)
    preview_audio_meta_maybe_request();
  else
    preview_audio_meta_cancel();

  preview_audio_update_ui(true);
}

static void preview_audio_play_index(int idx) {
  if (s_pl.count == 0)
    return;
  while (idx < 0)
    idx += s_pl.count;
  idx %= s_pl.count;
  s_pl.current_index = idx;

  char full[AUDIO_PATH_MAX];
  if (!audio_playlist_build_path(&s_pl, full, sizeof(full),
                                  s_pl.items[s_pl.current_index]))
    return;

  PREVIEW_AUDIO_LOGI("play_index idx=%d playlist=%s count=%d full=%s",
                     idx, s_pl.items[idx], s_pl.count, full);
  preview_audio_start_track(full);
}

/* ------------------------------------------------------------------ session lifecycle */

static bool preview_audio_prepare_session(const char *path, char *shared_names,
                                          int shared_count, int shared_index,
                                          int shared_name_stride,
                                          const char *cwd_override) {
  if (!path || path[0] == '\0') {
    platform_free(shared_names);
    return false;
  }

  audio_playlist_free(&s_pl);
  audio_playlist_init(&s_pl);
  s_close_to_background = false;
  strlcpy(s_current_path, path, sizeof(s_current_path));

  if (!audio_playlist_build(&s_pl, cwd_override, path,
                            shared_names, shared_count,
                            shared_index, shared_name_stride)) {
    return false;
  }
  s_session_active = true;
  s_track_confirmed_playing = false;
  ui_chrome_set_music_active(true);
  return true;
}

static bool preview_audio_open(const char *path, preview_open_args_t *args) {
  if (!path || !args || !args->screen)
    return false;

  if (s_session_active)
    preview_audio_stop_session_internal();

  char *shared = (char *)args->shared_names;
  args->shared_names = NULL;
  if (!preview_audio_prepare_session(path, shared,
                                     args->shared_count, args->shared_index,
                                     args->shared_name_stride, args->cwd))
    return false;

  const char *title  = fm_base_name(path);
  const char *artist = "";

  if (!audio_ui_build(&s_ui, args->screen, title, artist,
                       s_play_mode, eq_preset_name(eq_get_preset()))) {
    preview_audio_reset_session_state();
    return false;
  }
  s_active = true;
  preview_audio_reset_adjust_repeats();
  preview_audio_start_track(path);

  return true;
}

static void preview_audio_reset_session_state(void) {
  preview_audio_meta_cancel();
  s_meta_track_valid = false;
  s_meta_track_enabled = false;
  s_meta_track_loaded = false;
  s_meta_track_requested = false;
  preview_audio_meta_set_loading(false);
  audio_playlist_free(&s_pl);
  audio_ui_close(&s_ui);
  preview_audio_release_cover();
  audio_tag_cache_init(&s_tag_cache);
  s_current_path[0] = '\0';
  s_active = false;
  s_session_active = false;
  s_close_to_background = false;
  s_track_confirmed_playing = false;
  ui_chrome_set_music_active(false);
}

static void preview_audio_stop_session_internal(void) {
  audio_stop_playback();
  uint32_t start = platform_millis();
  while (audio_is_playing() && (platform_millis() - start) < 500)
    preview_audio_wait_ms(10);
  preview_audio_persist_state(false);
  preview_audio_reset_session_state();
}

static void preview_audio_close(void) {
  if (s_close_to_background) {
    audio_ui_close(&s_ui);
    s_active = false;
    preview_audio_reset_adjust_repeats();
    s_close_to_background = false;
    return;
  }
  preview_audio_stop_session_internal();
}

/* ------------------------------------------------------------------ key handler */

static bool preview_audio_on_key(const input_gamepad_state *gp,
                                 const bool edge[]) {
  if (!s_active)
    return false;

  if ((edge[GAMEPAD_INPUT_A] && gp->values[GAMEPAD_INPUT_B] == 1) ||
      (edge[GAMEPAD_INPUT_B] && gp->values[GAMEPAD_INPUT_A] == 1)) {
    s_close_to_background = false;
    preview_audio_sync_file_manager_cwd();
    fm_handle_back();
    return true;
  }
  if (edge[GAMEPAD_INPUT_B]) {
    s_close_to_background = true;
    preview_audio_sync_file_manager_cwd();
    fm_handle_back();
    return true;
  }

  if (edge[GAMEPAD_INPUT_UP]) {
    preview_audio_apply_volume_delta(1);
    input_repeat_arm(&s_volume_repeat, GAMEPAD_INPUT_UP, lv_tick_get(),
                     &s_audio_adjust_repeat);
    return true;
  }
  if (edge[GAMEPAD_INPUT_DOWN]) {
    preview_audio_apply_volume_delta(-1);
    input_repeat_arm(&s_volume_repeat, GAMEPAD_INPUT_DOWN, lv_tick_get(),
                     &s_audio_adjust_repeat);
    return true;
  }
  if (edge[GAMEPAD_INPUT_LEFT]) {
    preview_audio_apply_seek_delta(-AUDIO_SEEK_STEP_SECONDS);
    input_repeat_arm(&s_seek_repeat, GAMEPAD_INPUT_LEFT, lv_tick_get(),
                     &s_seek_repeat_config);
    return true;
  }
  if (edge[GAMEPAD_INPUT_RIGHT]) {
    preview_audio_apply_seek_delta(AUDIO_SEEK_STEP_SECONDS);
    input_repeat_arm(&s_seek_repeat, GAMEPAD_INPUT_RIGHT, lv_tick_get(),
                     &s_seek_repeat_config);
    return true;
  }
  if (edge[GAMEPAD_INPUT_L]) {
    if (s_play_mode == PLAY_MODE_SHUFFLE)
      preview_audio_play_index(audio_playlist_shuffle_step(&s_pl, -1, false));
    else
      preview_audio_play_index(s_pl.current_index - 1);
    return true;
  }
  if (edge[GAMEPAD_INPUT_R]) {
    if (s_play_mode == PLAY_MODE_SHUFFLE)
      preview_audio_play_index(audio_playlist_shuffle_step(&s_pl, 1, false));
    else
      preview_audio_play_index(s_pl.current_index + 1);
    return true;
  }
  if (edge[GAMEPAD_INPUT_START]) {
    eq_next_preset();
    hal_settings_save(SettingEqPreset, (int32_t)eq_get_preset());
    audio_ui_set_eq(&s_ui, eq_preset_name(eq_get_preset()));
    return true;
  }
  if (edge[GAMEPAD_INPUT_A]) {
    bool p = audio_is_paused(), pl = audio_is_playing();
    PREVIEW_AUDIO_LOGI("key: A toggle pause p=%d playing=%d", p, pl);
    if (!pl && !p)
      preview_audio_play_index(s_pl.current_index);
    else
      audio_toggle_pause();
    preview_audio_update_ui(true);
    return true;
  }
  if (edge[GAMEPAD_INPUT_SELECT]) {
    s_play_mode = (play_mode_t)((s_play_mode + 1) % PLAY_MODE_COUNT);
    if (s_play_mode == PLAY_MODE_SHUFFLE)
      audio_playlist_shuffle_reset(&s_pl, s_pl.current_index);
    audio_ui_set_mode(&s_ui, s_play_mode);
    return true;
  }
  if (edge[GAMEPAD_INPUT_MENU]) {
    s_close_to_background = true;
    preview_audio_sync_file_manager_cwd();
    preview_close();
    ui_home_create();
    return true;
  }

  preview_audio_volume_hold_tick(gp);
  preview_audio_seek_hold_tick(gp);
  (void)gp;
  return false;
}

/* ------------------------------------------------------------------ timer */

static void preview_audio_session_tick(bool force_ui) {
  if (!s_session_active)
    return;

  preview_audio_meta_apply_setting();
  preview_audio_meta_screen_gate();
  preview_audio_meta_consume_result();

  bool playing = audio_is_playing();
  bool paused  = audio_is_paused();
  preview_audio_persist_path(paused);

  if (!s_track_confirmed_playing && playing)
    s_track_confirmed_playing = true;

  if (s_track_confirmed_playing && !playing && !paused) {
    PREVIEW_AUDIO_LOGI("timer: track-end detected, mode=%d idx=%d cnt=%d",
                       s_play_mode, s_pl.current_index, s_pl.count);
    s_track_confirmed_playing = false;
    switch (s_play_mode) {
      case PLAY_MODE_LIST_LOOP:
        preview_audio_play_index((s_pl.current_index + 1) % s_pl.count);
        return;
      case PLAY_MODE_SHUFFLE:
        preview_audio_play_index(audio_playlist_shuffle_step(&s_pl, 1, true));
        return;
      case PLAY_MODE_SINGLE_LOOP:
        preview_audio_play_index(s_pl.current_index);
        return;
      case PLAY_MODE_LIST_PLAY:
        if (s_pl.current_index < s_pl.count - 1) {
          preview_audio_play_index(s_pl.current_index + 1);
          return;
        }
        /* Last track finished — fall through to update UI (shows Stop). */
        break;
      default:
        break;
    }
  }

  if (s_active)
    preview_audio_update_ui(force_ui);
}

void preview_audio_session_poll(void) {
  if (s_session_active && !s_active)
    preview_audio_session_tick(false);
}

static void preview_audio_on_timer(void) {
  preview_audio_session_tick(false);
}

/* ------------------------------------------------------------------ public API */

static const char *preview_audio_current_path(void) {
  return s_session_active ? s_current_path : NULL;
}

bool preview_audio_session_is_active(void) { return s_session_active; }

bool preview_audio_session_is_playback_live(void) {
  return s_session_active && !s_active && (audio_is_playing() || audio_is_paused());
}

const char *preview_audio_session_current_path(void) {
  return s_session_active ? s_current_path : NULL;
}

bool preview_audio_session_switch_track(int delta) {
  if (!preview_audio_session_is_playback_live() || delta == 0)
    return false;
  if (s_play_mode == PLAY_MODE_SHUFFLE)
    preview_audio_play_index(audio_playlist_shuffle_step(&s_pl, (delta > 0) ? 1 : -1, false));
  else
    preview_audio_play_index(s_pl.current_index + ((delta > 0) ? 1 : -1));
  return true;
}

void preview_audio_restore_persisted_session(void) {
  int32_t armed = 0;
  if (s_session_active || hal_settings_load(SettingMusicSessionArmed, &armed) != 0 ||
      armed == 0)
    return;

  char *saved_path = hal_settings_load_str(SettingMusicSessionPath);
  if (!saved_path || saved_path[0] == '\0') {
    free(saved_path);
    return;
  }
  if (!preview_audio_path_exists(saved_path)) {
    free(saved_path);
    return;
  }

  if (!preview_audio_prepare_session(saved_path, NULL, 0, 0, FM_NAME_LEN, NULL))
    preview_audio_reset_session_state();
  free(saved_path);
}

bool preview_audio_restore_foreground(lv_obj_t *screen, lv_group_t *input_group) {
  (void)input_group;
  if (!s_session_active || s_active)
    return false;

  const char *title  = s_tag_cache.has_tags ? s_tag_cache.title
                                            : fm_base_name(s_current_path);
  const char *artist = s_tag_cache.has_tags ? s_tag_cache.artist : "";

  if (!audio_ui_build(&s_ui, screen, title, artist,
                       s_play_mode, eq_preset_name(eq_get_preset())))
    return false;
  if (s_cover_ready && s_cover.pixels)
    audio_ui_set_cover(&s_ui, s_cover.pixels, s_cover.width, s_cover.height);
  else
    audio_ui_clear_cover(&s_ui);
  s_active = true;
  preview_audio_reset_adjust_repeats();
  preview_audio_lrc_seek_reset();
  preview_set_active(&preview_audio_app);
  preview_audio_session_tick(true);
  return true;
}

void preview_audio_stop_session(void) {
  if (s_active) {
    s_close_to_background = false;
    preview_close();
    return;
  }
  preview_audio_stop_session_internal();
}

/* ------------------------------------------------------------------ export */

const preview_app_t preview_audio_app = {
    .id           = "audio",
    .can_open     = preview_audio_can_open,
    .open         = preview_audio_open,
    .close        = preview_audio_close,
    .on_key       = preview_audio_on_key,
    .on_timer     = preview_audio_on_timer,
    .current_path = preview_audio_current_path,
};
