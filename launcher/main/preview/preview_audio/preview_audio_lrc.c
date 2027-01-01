#include "preview_audio_lrc.h"

#include "platform_log.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "LRC";

#define LRC_LOGW(...) platform_log(PLATFORM_LOG_WARN, TAG, __VA_ARGS__)

/* ---- internal state ---- */

static int       s_count;
static uint32_t  s_times[LRC_MAX_LINES];
static uint16_t  s_text_off[LRC_MAX_LINES];
static uint16_t  s_text_len[LRC_MAX_LINES];
static char      s_raw[LRC_RAW_MAX];

/* Grouped display lines: same-timestamp entries are merged into one group. */
static int       s_group_count;
static int       s_group_start[LRC_MAX_LINES];
static int       s_group_end[LRC_MAX_LINES];
static uint32_t  s_group_times[LRC_MAX_LINES];
static bool      s_unsynced;

static int       s_last_group;
static int       s_last_built_group = -1;
static char      s_display_buf[512];

static void clear_parse_state(void) {
  s_count = 0;
  s_group_count = 0;
  s_unsynced = false;
  s_last_group = -1;
  s_last_built_group = -1;
  s_raw[0] = '\0';
  s_display_buf[0] = '\0';
}

static bool ascii_prefix_equal(const char *s, const char *prefix) {
  while (*prefix) {
    char a = *s++;
    char b = *prefix++;
    if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
    if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
    if (a != b)
      return false;
  }
  return true;
}

static bool parse_uint(const char **cursor, const char *end, uint32_t *value) {
  const char *p = *cursor;
  if (p >= end || *p < '0' || *p > '9')
    return false;
  uint32_t n = 0;
  while (p < end && *p >= '0' && *p <= '9') {
    uint32_t digit = (uint32_t)(*p++ - '0');
    if (n > (UINT32_MAX - digit) / 10u)
      return false;
    n = n * 10u + digit;
  }
  *cursor = p;
  *value = n;
  return true;
}

static bool is_hspace(char c) {
  return c == ' ' || c == '\t';
}

static bool match_key_colon(const char *line, const char *end,
                            const char *key, const char **out_after) {
  if (line >= end || *line++ != '[')
    return false;
  size_t n = strlen(key);
  if ((size_t)(end - line) < n || !ascii_prefix_equal(line, key))
    return false;
  const char *p = line + n;
  while (p < end && is_hspace(*p))
    p++;
  if (p >= end || *p != ':')
    return false;
  if (out_after)
    *out_after = p + 1;
  return true;
}

/** Parse mm:ss[.fraction] or hh:mm:ss[.fraction]; fraction is 1-3 digits. */
static bool parse_time_token(const char *begin, const char *end,
                             bool allow_missing_fraction, uint32_t *out_ms) {
  const char *p = begin;
  uint32_t parts[3] = {0, 0, 0};
  int count = 0;
  while (count < 3) {
    if (!parse_uint(&p, end, &parts[count]))
      return false;
    count++;
    if (p >= end || *p != ':')
      break;
    p++;
  }
  if (count != 2 && count != 3)
    return false;

  uint32_t fraction = 0;
  if (p < end) {
    if (*p != '.' && *p != ',')
      return false;
    p++;
    int digits = 0;
    while (p < end && *p >= '0' && *p <= '9' && digits < 3) {
      fraction = fraction * 10u + (uint32_t)(*p++ - '0');
      digits++;
    }
    if (digits == 0 || p != end)
      return false;
    if (digits == 1) fraction *= 100u;
    else if (digits == 2) fraction *= 10u;
  } else if (!allow_missing_fraction) {
    return false;
  }

  uint32_t hours = count == 3 ? parts[0] : 0;
  uint32_t minutes = count == 3 ? parts[1] : parts[0];
  uint32_t seconds = count == 3 ? parts[2] : parts[1];
  if (seconds >= 60 || (count == 3 && minutes >= 60))
    return false;
  uint64_t total = ((uint64_t)hours * 3600u +
                    (uint64_t)minutes * 60u + seconds) * 1000u + fraction;
  if (total > UINT32_MAX)
    return false;
  *out_ms = (uint32_t)total;
  return true;
}

static bool parse_clock(const char *begin, const char *end, uint32_t *out_ms) {
  return parse_time_token(begin, end, true, out_ms);
}

static bool parse_tag_time(const char *begin, const char *end, uint32_t *out_ms) {
  while (begin < end && is_hspace(*begin))
    begin++;
  while (end > begin && is_hspace(end[-1]))
    end--;
  return parse_time_token(begin, end, true, out_ms);
}

/** Parse an LRC timestamp including brackets, returning the first byte after it. */
static bool parse_lrc_timestamp(const char *p, const char *end,
                                const char **out_after, uint32_t *out_ms) {
  if (p >= end || *p++ != '[')
    return false;
  const char *stamp = p;
  while (p < end && *p != ']')
    p++;
  if (p >= end || !parse_time_token(stamp, p, true, out_ms))
    return false;
  *out_after = p + 1;
  return true;
}

static bool parse_lrc_offset(const char *line, const char *end, int32_t *offset_ms) {
  const char *p = NULL;
  if (!match_key_colon(line, end, "offset", &p))
    return false;
  while (p < end && is_hspace(*p))
    p++;
  bool negative = false;
  if (p < end && (*p == '+' || *p == '-')) {
    negative = *p == '-';
    p++;
  }
  while (p < end && is_hspace(*p))
    p++;
  uint32_t value = 0;
  if (!parse_uint(&p, end, &value))
    return false;
  while (p < end && is_hspace(*p))
    p++;
  if (p >= end || *p != ']')
    return false;
  if (value > INT32_MAX)
    value = INT32_MAX;
  *offset_ms = negative ? -(int32_t)value : (int32_t)value;
  return true;
}

static bool is_lrc_metadata_line(const char *line, const char *end) {
  static const char *const names[] = {
    "ar", "ti", "al", "au", "by", "re", "ve", "length", "tool",
    "offset", "encoding", "id", "la", "lr", "kana", "language",
  };
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    if (match_key_colon(line, end, names[i], NULL))
      return true;
  }
  return false;
}

/** Strip inline word timestamps like <00:01.00> and [00:01.00] from text. */
static size_t strip_inline_time_tags(char *begin, char *end) {
  char *src = begin;
  char *dst = begin;
  while (src < end) {
    if (*src == '<' || *src == '[') {
      char closing = *src == '<' ? '>' : ']';
      char *close = src + 1;
      while (close < end && *close != closing)
        close++;
      uint32_t ignored = 0;
      if (close < end && parse_tag_time(src + 1, close, &ignored)) {
        src = close + 1;
        continue;
      }
    }
    *dst++ = *src++;
  }
  return (size_t)(dst - begin);
}

static void add_line(uint32_t time_ms, const char *text, size_t text_len) {
  while (text_len && (*text == ' ' || *text == '\t')) {
    text++;
    text_len--;
  }
  while (text_len && (text[text_len - 1] == ' ' || text[text_len - 1] == '\t'))
    text_len--;
  if (!text_len || s_count >= LRC_MAX_LINES)
    return;
  ptrdiff_t offset = text - s_raw;
  if (offset < 0 || (size_t)offset >= sizeof(s_raw) || text_len > UINT16_MAX)
    return;
  s_times[s_count] = time_ms;
  s_text_off[s_count] = (uint16_t)offset;
  s_text_len[s_count] = (uint16_t)text_len;
  s_count++;
}

static void sort_and_dedupe(void) {
  /* Stable insertion sort keeps source ordering for lines with equal times. */
  for (int i = 1; i < s_count; i++) {
    uint32_t time = s_times[i];
    uint16_t off = s_text_off[i];
    uint16_t len = s_text_len[i];
    int j = i;
    while (j > 0 && s_times[j - 1] > time) {
      s_times[j] = s_times[j - 1];
      s_text_off[j] = s_text_off[j - 1];
      s_text_len[j] = s_text_len[j - 1];
      j--;
    }
    s_times[j] = time;
    s_text_off[j] = off;
    s_text_len[j] = len;
  }

  int write = 0;
  for (int i = 0; i < s_count; i++) {
    if (write > 0 && s_times[write - 1] == s_times[i] &&
        s_text_len[write - 1] == s_text_len[i] &&
        memcmp(s_raw + s_text_off[write - 1], s_raw + s_text_off[i],
               s_text_len[i]) == 0)
      continue;
    if (write != i) {
      s_times[write] = s_times[i];
      s_text_off[write] = s_text_off[i];
      s_text_len[write] = s_text_len[i];
    }
    write++;
  }
  s_count = write;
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
    uint32_t time = s_times[i];
    while (i + 1 < s_count && s_times[i + 1] == time)
      i++;
    s_group_start[s_group_count] = start;
    s_group_end[s_group_count] = i;
    s_group_times[s_group_count] = time;
    s_group_count++;
    i++;
  }
}

void preview_audio_lrc_init(void) {
  clear_parse_state();
}

void preview_audio_lrc_parse(const char *lyrics) {
  clear_parse_state();
  if (!lyrics || !lyrics[0])
    return;

  size_t raw_len = strlen(lyrics);
  if (raw_len >= sizeof(s_raw)) {
    LRC_LOGW("lyrics too large (%u >= %u), truncating",
             (unsigned)raw_len, (unsigned)sizeof(s_raw));
    raw_len = sizeof(s_raw) - 1;
  }
  memcpy(s_raw, lyrics, raw_len);
  s_raw[raw_len] = '\0';
  if (raw_len >= 3 && (unsigned char)s_raw[0] == 0xEF &&
      (unsigned char)s_raw[1] == 0xBB && (unsigned char)s_raw[2] == 0xBF) {
    memmove(s_raw, s_raw + 3, raw_len - 2);
    raw_len -= 3;
  }

  int32_t offset_ms = 0;
  size_t pos = 0;
  while (pos < raw_len && s_count < LRC_MAX_LINES) {
    size_t line_start = pos;
    while (pos < raw_len && s_raw[pos] != '\r' && s_raw[pos] != '\n')
      pos++;
    size_t line_end = pos;
    while (pos < raw_len && (s_raw[pos] == '\r' || s_raw[pos] == '\n'))
      pos++;
    const char *line = s_raw + line_start;
    const char *end = s_raw + line_end;
    while (line < end && (*line == ' ' || *line == '\t'))
      line++;

    int32_t next_offset = offset_ms;
    if (parse_lrc_offset(line, end, &next_offset)) {
      offset_ms = next_offset;
      continue;
    }
    if (is_lrc_metadata_line(line, end))
      continue;

    const char *cursor = line;
    uint32_t stamps[LRC_MAX_LINES];
    int stamp_count = 0;
    while (cursor < end && *cursor == '[' && stamp_count < LRC_MAX_LINES) {
      const char *after = NULL;
      uint32_t stamp = 0;
      if (!parse_lrc_timestamp(cursor, end, &after, &stamp))
        break;
      stamps[stamp_count++] = stamp;
      cursor = after;
      while (cursor < end && (*cursor == ' ' || *cursor == '\t'))
        cursor++;
    }
    if (!stamp_count)
      continue;
    while (cursor < end && (*cursor == ' ' || *cursor == '\t'))
      cursor++;
    char *text = (char *)cursor;
    size_t text_len = strip_inline_time_tags(text, (char *)end);
    for (int i = 0; i < stamp_count && s_count < LRC_MAX_LINES; i++) {
      int64_t adjusted = (int64_t)stamps[i] + offset_ms;
      if (adjusted < 0) adjusted = 0;
      if (adjusted > UINT32_MAX) adjusted = UINT32_MAX;
      add_line((uint32_t)adjusted, text, text_len);
    }
  }

  if (s_count == 0) {
    /* Preserve the existing plain-text fallback, excluding LRC metadata. */
    s_unsynced = true;
    pos = 0;
    while (pos < raw_len && s_count < LRC_MAX_LINES) {
      size_t line_start = pos;
      while (pos < raw_len && s_raw[pos] != '\r' && s_raw[pos] != '\n')
        pos++;
      size_t line_end = pos;
      while (pos < raw_len && (s_raw[pos] == '\r' || s_raw[pos] == '\n'))
        pos++;
      const char *line = s_raw + line_start;
      const char *end = s_raw + line_end;
      while (line < end && (*line == ' ' || *line == '\t'))
        line++;
      if (is_lrc_metadata_line(line, end) || parse_lrc_offset(line, end, &offset_ms))
        continue;
      char *text = (char *)line;
      size_t text_len = strip_inline_time_tags(text, (char *)end);
      add_line(0, text, text_len);
    }
  }
  if (s_count >= LRC_MAX_LINES)
    LRC_LOGW("hit line limit %d, some lines dropped", LRC_MAX_LINES);
  if (!s_unsynced)
    sort_and_dedupe();
  build_groups();
}

static bool parse_vtt_timing(const char *line, size_t len, uint32_t *start_ms) {
  const char *end = line + len;
  const char *arrow = NULL;
  for (const char *p = line; p + 2 < end; p++) {
    if (p[0] == '-' && p[1] == '-' && p[2] == '>') {
      arrow = p;
      break;
    }
  }
  if (!arrow)
    return false;
  const char *left = line;
  while (left < arrow && (*left == ' ' || *left == '\t')) left++;
  const char *left_end = arrow;
  while (left_end > left && (left_end[-1] == ' ' || left_end[-1] == '\t')) left_end--;
  uint32_t ignored_end = 0;
  if (!parse_clock(left, left_end, start_ms))
    return false;
  const char *right = arrow + 3;
  while (right < end && (*right == ' ' || *right == '\t')) right++;
  const char *right_end = right;
  while (right_end < end && *right_end != ' ' && *right_end != '\t') right_end++;
  if (right == right_end || !parse_clock(right, right_end, &ignored_end))
    return false;
  return true;
}

static bool line_starts_block(const char *line, size_t len, const char *name) {
  size_t n = strlen(name);
  return len >= n && memcmp(line, name, n) == 0 &&
         (len == n || line[n] == ' ' || line[n] == '\t');
}

static bool vtt_next_line(size_t *cursor, size_t raw_len, size_t *line_start,
                          size_t *line_end) {
  if (*cursor >= raw_len)
    return false;
  *line_start = *cursor;
  while (*cursor < raw_len && s_raw[*cursor] != '\r' && s_raw[*cursor] != '\n')
    (*cursor)++;
  *line_end = *cursor;
  if (*cursor < raw_len) {
    char newline = s_raw[(*cursor)++];
    if (newline == '\r' && *cursor < raw_len && s_raw[*cursor] == '\n')
      (*cursor)++;
  }
  return true;
}

void preview_audio_lrc_parse_vtt(const char *vtt) {
  clear_parse_state();
  if (!vtt || !vtt[0])
    return;
  size_t raw_len = strlen(vtt);
  if (raw_len >= sizeof(s_raw)) {
    LRC_LOGW("VTT too large (%u >= %u), truncating",
             (unsigned)raw_len, (unsigned)sizeof(s_raw));
    raw_len = sizeof(s_raw) - 1;
  }
  memcpy(s_raw, vtt, raw_len);
  s_raw[raw_len] = '\0';
  if (raw_len >= 3 && (unsigned char)s_raw[0] == 0xEF &&
      (unsigned char)s_raw[1] == 0xBB && (unsigned char)s_raw[2] == 0xBF) {
    memmove(s_raw, s_raw + 3, raw_len - 2);
    raw_len -= 3;
  }

  size_t read_pos = 0;
  size_t write_pos = 0;
  size_t line_start = 0;
  size_t line_end = 0;
  while (s_count < LRC_MAX_LINES &&
         vtt_next_line(&read_pos, raw_len, &line_start, &line_end)) {
    const char *line = s_raw + line_start;
    size_t line_len = line_end - line_start;
    uint32_t start_ms = 0;
    if (!parse_vtt_timing(line, line_len, &start_ms)) {
      if (line_starts_block(line, line_len, "NOTE") ||
          line_starts_block(line, line_len, "STYLE") ||
          line_starts_block(line, line_len, "REGION")) {
        size_t block_start = 0;
        size_t block_end = 0;
        while (vtt_next_line(&read_pos, raw_len, &block_start, &block_end)) {
          if (block_start == block_end)
            break;
        }
      }
      continue;
    }

    size_t text_start = write_pos;
    bool first_text_line = true;
    size_t cue_line_start = 0;
    size_t cue_line_end = 0;
    while (vtt_next_line(&read_pos, raw_len, &cue_line_start, &cue_line_end)) {
      if (cue_line_start == cue_line_end)
        break;
      if (!first_text_line)
        s_raw[write_pos++] = ' ';
      first_text_line = false;
      for (size_t i = cue_line_start; i < cue_line_end; i++) {
        if (s_raw[i] == '<') {
          size_t close = i + 1;
          while (close < cue_line_end && s_raw[close] != '>')
            close++;
          if (close < cue_line_end) {
            i = close;
            continue;
          }
        } else if (s_raw[i] == '[') {
          size_t close = i + 1;
          while (close < cue_line_end && s_raw[close] != ']')
            close++;
          uint32_t ignored = 0;
          if (close < cue_line_end &&
              parse_tag_time(s_raw + i + 1, s_raw + close, &ignored)) {
            i = close;
            continue;
          }
        }
        s_raw[write_pos++] = s_raw[i];
      }
    }
    while (write_pos > text_start &&
           (s_raw[text_start] == ' ' || s_raw[text_start] == '\t')) {
      memmove(s_raw + text_start, s_raw + text_start + 1, write_pos - text_start - 1);
      write_pos--;
    }
    while (write_pos > text_start &&
           (s_raw[write_pos - 1] == ' ' || s_raw[write_pos - 1] == '\t'))
      write_pos--;
    if (write_pos > text_start) {
      s_times[s_count] = start_ms;
      s_text_off[s_count] = (uint16_t)text_start;
      s_text_len[s_count] = (uint16_t)(write_pos - text_start);
      s_count++;
    }
  }
  s_raw[write_pos] = '\0';
  sort_and_dedupe();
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
      static const char separator[] = " / ";
      size_t sep_len = sizeof(separator) - 1;
      if (off + sep_len > sizeof(s_display_buf) - 1)
        break;
      memcpy(s_display_buf + off, separator, sep_len);
      off += sep_len;
    }
    size_t len = s_text_len[i];
    if (off + len > sizeof(s_display_buf) - 1)
      len = sizeof(s_display_buf) - 1 - off;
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
