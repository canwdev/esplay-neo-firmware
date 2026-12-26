#include "preview_audio_lrc.h"

#include "platform_log.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "LRC";

#define LRC_LOGI(...) platform_log(PLATFORM_LOG_INFO, TAG, __VA_ARGS__)
#define LRC_LOGW(...) platform_log(PLATFORM_LOG_WARN, TAG, __VA_ARGS__)

/* ---- internal state ---- */

static int       s_count;
static uint32_t  s_times[LRC_MAX_LINES];
static uint16_t  s_text_off[LRC_MAX_LINES];
static uint16_t  s_text_len[LRC_MAX_LINES];
static char      s_raw[LRC_RAW_MAX];

/* Grouped display lines: consecutive entries sharing a timestamp (bilingual
 * lyrics) are merged into one group; unsynchronized lyrics use one group per
 * raw line. */
static int       s_group_count;
static int       s_group_start[LRC_MAX_LINES];
static int       s_group_end[LRC_MAX_LINES];
static uint32_t  s_group_times[LRC_MAX_LINES];
static bool      s_unsynced;

static int       s_last_group;
static int       s_last_built_group = -1;

/** Buffer for the merged display text returned by group_text(). */
static char s_display_buf[512];

/* ---- word-level timestamp stripping ---- */

/** Strip <mm:ss.xx> or <mm:ss> word-level timestamps in-place.
 *  Returns the new (possibly shorter) string length. */
static size_t strip_word_timestamps(char *s) {
  char *src = s, *dst = s;
  while (*src) {
    if (*src == '<' && src[1] >= '0' && src[1] <= '9') {
      char *p   = src + 1;
      int  d    = 0; /* digit count */
      int  c    = 0; /* colon count */
      while (*p && ((*p >= '0' && *p <= '9') || *p == ':' || *p == '.')) {
        if (*p >= '0' && *p <= '9') d++;
        if (*p == ':') c++;
        p++;
      }
      if (*p == '>' && c >= 1 && d >= 2) {
        src = p + 1; /* skip entire <timestamp> tag */
        continue;
      }
    }
    *dst++ = *src++;
  }
  *dst = '\0';
  return (size_t)(dst - s);
}

static void build_groups(void) {
  s_group_count = 0;
  if (s_count <= 0)
    return;

  if (s_unsynced) {
    for (int i = 0; i < s_count; i++) {
      s_group_start[s_group_count] = i;
      s_group_end[s_group_count] = i;
      s_group_times[s_group_count] = 0;
      s_group_count++;
    }
    return;
  }

  for (int i = 0; i < s_count;) {
    int start = i;
    uint32_t t = s_times[i];
    while (i + 1 < s_count && s_times[i + 1] == t)
      i++;
    s_group_start[s_group_count] = start;
    s_group_end[s_group_count] = i;
    s_group_times[s_group_count] = t;
    s_group_count++;
    i++;
  }
}

/* ---- public API ---- */

void preview_audio_lrc_init(void) {
  s_count             = 0;
  s_group_count       = 0;
  s_unsynced          = false;
  s_last_group        = -1;
  s_last_built_group  = -1;
  s_raw[0]            = '\0';
}

void preview_audio_lrc_parse(const char *lyrics) {
  s_count             = 0;
  s_group_count       = 0;
  s_unsynced          = false;
  s_last_group        = -1;
  s_last_built_group  = -1;

  if (!lyrics || lyrics[0] == '\0')
    return;

  size_t raw_len = strlen(lyrics);

  if (raw_len >= sizeof(s_raw)) {
    LRC_LOGW("lyrics too large (%u >= %u), truncating",
             (unsigned)raw_len, (unsigned)sizeof(s_raw));
  }
  /* Copy with truncation (avoid strlcpy for MSVC compat). */
  {
    size_t n = raw_len;
    if (n >= sizeof(s_raw))
      n = sizeof(s_raw) - 1;
    memcpy(s_raw, lyrics, n);
    s_raw[n] = '\0';
  }

  /* strip UTF-8 BOM (0xEF 0xBB 0xBF) if present */
  if ((unsigned char)s_raw[0] == 0xEF &&
      (unsigned char)s_raw[1] == 0xBB &&
      (unsigned char)s_raw[2] == 0xBF) {
    memmove(s_raw, s_raw + 3, strlen(s_raw + 3) + 1);
  }

  /* strip word-level <mm:ss.xx> timestamps before parsing */
  strip_word_timestamps(s_raw);

  /* parse [mm:ss.xx] timestamps */
  char *p = s_raw;
  while (*p && s_count < LRC_MAX_LINES) {
    /* skip to next '[' */
    while (*p && *p != '[')
      p++;
    if (*p == '\0')
      break;

    char *ts_start = p + 1;
    char *ts_end   = ts_start;
    while (*ts_end && *ts_end != ']')
      ts_end++;
    if (*ts_end != ']' || ts_end == ts_start) {
      p++;
      continue;
    }

    /* parse [mm:ss.xx] or [mm:ss] */
    *ts_end = '\0';
    int min = 0, sec = 0, cs = 0;
    bool valid = false;
    char *dot  = strchr(ts_start, '.');
    if (dot) {
      *dot     = '\0';
      if (sscanf(ts_start, "%d:%d", &min, &sec) == 2) {
        cs    = atoi(dot + 1);
        valid = true;
      }
      *dot = '.';
    } else if (sscanf(ts_start, "%d:%d", &min, &sec) == 2) {
      cs    = 0;
      valid = true;
    }
    *ts_end = ']';
    if (!valid) {
      p = ts_end + 1;
      continue;
    }

    /* text after ']' until end-of-line or next '[' */
    char *text = ts_end + 1;
    while (*text == ' ')
      text++;
    char *text_end = text;
    while (*text_end && *text_end != '\r' && *text_end != '\n' &&
           *text_end != '[')
      text_end++;
    while (text_end > text && text_end[-1] == ' ')
      text_end--;

    if (text_end > text) {
      s_times[s_count]    = (uint32_t)(min * 60000 + sec * 1000 + cs * 10);
      s_text_off[s_count] = (uint16_t)(text - s_raw);
      s_text_len[s_count] = (uint16_t)(text_end - text);
      s_count++;
    }
    p = text_end;
  }

  if (s_count >= LRC_MAX_LINES)
    LRC_LOGW("hit line limit %d, some lines dropped", LRC_MAX_LINES);

  /* fallback: no timestamps found -> one group per plain text line */
  if (s_count == 0) {
    LRC_LOGW("no timestamps found, showing plain text lines");
    s_unsynced = true;
    char *q = s_raw;
    while (*q && s_count < LRC_MAX_LINES) {
      while (*q == '\r' || *q == '\n')
        q++;
      if (*q == '\0')
        break;
      char *start = q;
      while (*q && *q != '\r' && *q != '\n')
        q++;
      char *end = q;
      while (end > start && (end[-1] == ' ' || end[-1] == '\t'))
        end--;
      if (end > start) {
        s_times[s_count]    = 0;
        s_text_off[s_count] = (uint16_t)(start - s_raw);
        s_text_len[s_count] = (uint16_t)(end - start);
        s_count++;
      }
    }
  }

  build_groups();
}

bool preview_audio_lrc_has_data(void) {
  return s_group_count > 0;
}

int preview_audio_lrc_group_count(void) {
  return s_group_count;
}

int preview_audio_lrc_current_group(uint32_t pos_ms) {
  if (s_group_count <= 0 || s_unsynced)
    return -1;

  int idx = s_last_group;
  if (idx < 0 || idx >= s_group_count)
    idx = 0;

  while (idx > 0 && s_group_times[idx] > pos_ms)
    idx--;
  while (idx + 1 < s_group_count && s_group_times[idx + 1] <= pos_ms)
    idx++;

  if (s_group_times[idx] > pos_ms)
    return -1;
  s_last_group = idx;
  return idx;
}

const char *preview_audio_lrc_group_text(int group) {
  if (group < 0 || group >= s_group_count) {
    s_display_buf[0] = '\0';
    return s_display_buf;
  }
  if (group == s_last_built_group)
    return s_display_buf;

  int start = s_group_start[group];
  int end = s_group_end[group];
  size_t off = 0;
  for (int i = start; i <= end && off < sizeof(s_display_buf) - 1; i++) {
    if (i > start) {
      const char *sep = " / ";
      size_t sl = strlen(sep);
      if (off + sl > sizeof(s_display_buf) - 1)
        break;
      memcpy(s_display_buf + off, sep, sl);
      off += sl;
    }
    uint16_t len = s_text_len[i];
    if (off + len > sizeof(s_display_buf) - 1)
      len = (uint16_t)(sizeof(s_display_buf) - 1 - off);
    memcpy(s_display_buf + off, s_raw + s_text_off[i], len);
    off += len;
  }
  s_display_buf[off] = '\0';
  s_last_built_group = group;
  return s_display_buf;
}

void preview_audio_lrc_seek_reset(void) {
  s_last_group = -1;
}
