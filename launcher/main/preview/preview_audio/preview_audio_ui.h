#ifndef PREVIEW_AUDIO_UI_H
#define PREVIEW_AUDIO_UI_H

#include "preview_audio_playlist.h" /* for play_mode_t */
#include "ui_chrome.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AUDIO_UI_META_TOP 20
#define AUDIO_UI_META_COVER_H 160
#define AUDIO_UI_PROGRESS_TOP 192
#define AUDIO_UI_META_NO_COVER_H (AUDIO_UI_PROGRESS_TOP - AUDIO_UI_META_TOP)
#define AUDIO_UI_LYRIC_TOP 45
#define AUDIO_UI_LYRIC_ROW_H 17
#define AUDIO_UI_LYRIC_VIEW_H_COVER (AUDIO_UI_META_COVER_H - AUDIO_UI_LYRIC_TOP)
#define AUDIO_UI_LYRIC_VIEW_H_NO_COVER (AUDIO_UI_META_NO_COVER_H - AUDIO_UI_LYRIC_TOP)
#define AUDIO_UI_LYRIC_ROWS_COVER (AUDIO_UI_LYRIC_VIEW_H_COVER / AUDIO_UI_LYRIC_ROW_H)
#define AUDIO_UI_LYRIC_ROWS_NO_COVER (AUDIO_UI_LYRIC_VIEW_H_NO_COVER / AUDIO_UI_LYRIC_ROW_H)
#define AUDIO_UI_LYRIC_POOL (AUDIO_UI_LYRIC_ROWS_NO_COVER + 1)
#define AUDIO_UI_COVER_BOX_SIZE 160
#define AUDIO_UI_COVER_MAX_DIM  160

/* ------------------------------------------------------------------ state */

typedef struct {
  ui_chrome_t chrome;
  lv_obj_t *tag_title_label;
  lv_obj_t *tag_artist_label;
  lv_obj_t *track_label;
  lv_obj_t *time_pos_label;
  lv_obj_t *time_dur_label;
  lv_obj_t *status_label;
  lv_obj_t *progress_bar;
  lv_obj_t *vol_pct_label;
  lv_obj_t *eq_label;
  lv_obj_t *mode_label;
  lv_obj_t *cover_box;
  lv_obj_t *cover_img;
  lv_obj_t *meta_col;
  lv_image_dsc_t cover_dsc;
  bool     cover_has;
  lv_obj_t *lyric_viewport;
  lv_obj_t *lyric_rows[AUDIO_UI_LYRIC_POOL];

  /* dedup caches */
  uint32_t last_ui_ms;
  uint8_t  last_vol;
  int      last_progress;
  uint32_t last_pos_sec;
  uint32_t last_dur_sec;
  bool     last_paused;
  bool     last_playing;
  bool     last_status_valid;
  int      last_track_index;
  int      last_track_count;
  char     last_tech_text[128];
  uint32_t state_message_until_ms;
  bool     state_message_active;

  /* multi-line lyric window state */
  int      lyric_group;
  int      lyric_count;
  int      lyric_row_group[AUDIO_UI_LYRIC_POOL];
  int32_t  lyric_anim_y0[AUDIO_UI_LYRIC_POOL];
  int32_t  lyric_anim_y1[AUDIO_UI_LYRIC_POOL];
  int32_t  lyric_anim_h0[AUDIO_UI_LYRIC_POOL];
  int32_t  lyric_anim_h1[AUDIO_UI_LYRIC_POOL];
  uint32_t lyric_anim_mask;
  bool     lyric_anim_running;
  bool     marquee_enabled;
} audio_ui_t;

/* Snapshot of playback state passed to audio_ui_update. */
typedef struct {
  int         progress;     /* 0..100 */
  uint8_t     volume;       /* 0..100 */
  uint32_t    pos_sec;
  uint32_t    dur_sec;
  bool        paused;
  bool        playing;
  int         track_index;  /* 0-based */
  int         track_count;
  const char *tech_text;    /* formatted by tags module, NULL to skip */
} audio_ui_snap_t;

/* ------------------------------------------------------------------ API */

void audio_ui_init(audio_ui_t *ui);

/**
 * Build the full music player UI on @a screen.
 *
 * @param title   Initial title text (file base name or cached tag title).
 * @param artist  Initial artist text (tag artist/album or "").
 */
bool audio_ui_build(audio_ui_t *ui, lv_obj_t *screen,
                    const char *title, const char *artist,
                    play_mode_t play_mode, const char *eq_name);

/** Refresh all dynamic widgets (throttling is handled by the caller). */
void audio_ui_update(audio_ui_t *ui, bool force, const audio_ui_snap_t *snap);

/** Reset per-track dedup caches after switching tracks. */
void audio_ui_reset_track(audio_ui_t *ui);

/** Update only the volume label if it changed. */
void audio_ui_set_volume(audio_ui_t *ui, uint8_t volume);

/** Show an RGB565 cover image in the large cover frame. */
void audio_ui_set_cover(audio_ui_t *ui, const void *pixels, int32_t width,
                        int32_t height);

/** Clear the cover; hides the cover frame and expands the text column. */
void audio_ui_clear_cover(audio_ui_t *ui);

/** Update the scrolling multi-line lyric window for @a current_group. */
void audio_ui_update_lyrics(audio_ui_t *ui, int current_group, bool force);

/** Enable/disable title, artist and top-bar marquee scrolling. */
void audio_ui_set_marquee_enabled(audio_ui_t *ui, bool enabled);

/** Detach chrome and null-out all widget pointers. */
void audio_ui_close(audio_ui_t *ui);

/** Update the track title label. */
void audio_ui_set_title(audio_ui_t *ui, const char *text);

/** Update the mode label when the play mode changes. */
void audio_ui_set_mode(audio_ui_t *ui, play_mode_t mode);

/** Update the EQ label when the preset changes. */
void audio_ui_set_eq(audio_ui_t *ui, const char *name);

/** Show/hide the top-bar metadata loading marker. */
void audio_ui_set_loading(audio_ui_t *ui, bool loading);

#ifdef __cplusplus
}
#endif

#endif /* PREVIEW_AUDIO_UI_H */
