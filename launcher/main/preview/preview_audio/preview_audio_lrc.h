#ifndef PREVIEW_AUDIO_LRC_H
#define PREVIEW_AUDIO_LRC_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Maximum number of timestamped lyric lines. */
#define LRC_MAX_LINES 128

/** Maximum raw LRC text size (UTF-8 bytes). */
#define LRC_RAW_MAX 8192

/** Initialise / reset all LRC state. */
void preview_audio_lrc_init(void);

/** Parse LRC lyrics text; pass NULL or "" to clear. */
void preview_audio_lrc_parse(const char *lyrics);

/** Parse WebVTT cue timestamps and text into the same playback lyric groups. */
void preview_audio_lrc_parse_vtt(const char *vtt);

/** True when at least one lyric line/group was parsed. */
bool preview_audio_lrc_has_data(void);

/** Number of display groups (same-timestamp lines are merged into one group). */
int preview_audio_lrc_group_count(void);

/** Current group for @a pos_ms, or -1 before the first timestamp / unsynced. */
int preview_audio_lrc_current_group(uint32_t pos_ms);

/** Merged text for @a group. Returned pointer is valid until the next call. */
const char *preview_audio_lrc_group_text(int group);

/** Signal that a seek happened so the next lookup rescans from the start. */
void preview_audio_lrc_seek_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* PREVIEW_AUDIO_LRC_H */
