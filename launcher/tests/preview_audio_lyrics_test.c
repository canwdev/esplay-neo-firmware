#include "preview_audio_lrc.h"
#include "platform_log.h"
#include "text_encoding.h"
#include "natural_sort.h"
#include "id3.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>

void platform_log(int level, const char *tag, const char *fmt, ...) {
  (void)level;
  (void)tag;
  (void)fmt;
}

static size_t append_utf16le(char *dst, size_t off, size_t cap,
                             const char *text) {
  if (off + 2 <= cap) {
    dst[off++] = (char)0xFF;
    dst[off++] = (char)0xFE;
  }
  for (; *text && off + 2 <= cap; text++) {
    dst[off++] = *text;
    dst[off++] = 0;
  }
  return off;
}

static size_t append_frame(uint8_t *dst, size_t off, const char *id,
                           const uint8_t *body, size_t body_len) {
  memcpy(dst + off, id, 4);
  dst[off + 4] = (uint8_t)(body_len >> 24);
  dst[off + 5] = (uint8_t)(body_len >> 16);
  dst[off + 6] = (uint8_t)(body_len >> 8);
  dst[off + 7] = (uint8_t)body_len;
  dst[off + 8] = 0;
  dst[off + 9] = 0;
  memcpy(dst + off + 10, body, body_len);
  return off + 10 + body_len;
}

static void test_id3_txxx_lyrics_preferred(void) {
  static uint8_t file[4096];
  static uint8_t body[1024];
  size_t tag_body = 0;
  const size_t tag_size_off = 6;

  memset(file, 0, sizeof(file));
  memcpy(file, "ID3", 3);
  file[3] = 3;
  file[4] = 0;
  file[5] = 0;
  size_t off = 10;

  /* TXXX:UNSYNCED LYRICS with clean LRC. */
  size_t b = 0;
  body[b++] = 1; /* UTF-16 with BOM */
  b = append_utf16le((char *)body, b, sizeof(body), "UNSYNCED LYRICS");
  b += 2; /* descriptor terminator */
  b = append_utf16le((char *)body, b, sizeof(body),
                     "[00:01.00]first\n[00:02.00]second\n");
  off = append_frame(file, off, "TXXX", body, b);
  tag_body = off - 10;

  /* Word-timestamped USLT should not override the clean TXXX LRC. */
  b = 0;
  body[b++] = 1;
  body[b++] = 'X';
  body[b++] = 'X';
  body[b++] = 'X';
  body[b++] = 0xFF;
  body[b++] = 0xFE;
  body[b++] = 0;
  body[b++] = 0;
  b = append_utf16le((char *)body, b, sizeof(body),
                     "[00:01.00]f[00:01.50]irst\n");
  off = append_frame(file, off, "USLT", body, b);
  tag_body = off - 10;

  /* Write synchsafe tag size into the header. */
  file[tag_size_off] = (uint8_t)((tag_body >> 21) & 0x7F);
  file[tag_size_off + 1] = (uint8_t)((tag_body >> 14) & 0x7F);
  file[tag_size_off + 2] = (uint8_t)((tag_body >> 7) & 0x7F);
  file[tag_size_off + 3] = (uint8_t)(tag_body & 0x7F);

  const char *path = "preview_audio_id3_test.mp3";
  FILE *fp = fopen(path, "wb");
  assert(fp != NULL);
  assert(fwrite(file, 1, off, fp) == off);
  fclose(fp);

  mp3_tags_t tags;
  bool ok = mp3_read_tags(path, &tags);
  remove(path);
  assert(ok);
  assert(strcmp(tags.lyrics,
                "[00:01.00]first\n[00:02.00]second\n") == 0);
  mp3_tags_release(&tags);
}

static void test_natural_filename_order(void) {
  assert(natural_name_compare("1 xxx", "10 xxx") < 0);
  assert(natural_name_compare("2 xxx", "10 xxx") < 0);
  assert(natural_name_compare("track2.mp3", "track10.mp3") < 0);
  assert(natural_name_compare("Song02.mp3", "song2.mp3") > 0);
}

static void test_text_encoding_detect_and_convert(void) {
  const uint8_t gb2312[] = {0xD6, 0xD0, 0xB9, 0xFA}; /* 中国 */
  size_t bom_skip = 0;
  text_encoding_t encoding =
      text_encoding_detect(gb2312, sizeof(gb2312), &bom_skip);
  assert(encoding == TEXT_ENCODING_GB2312);
  assert(bom_skip == 0);
  char converted[16];
  size_t converted_len = text_encoding_decode_to_utf8(
      encoding, gb2312, sizeof(gb2312), converted, sizeof(converted));
  assert(converted_len == strlen("中国"));
  assert(strcmp(converted, "中国") == 0);
  assert(text_encoding_raw_offset_for_utf8_len(
             encoding, gb2312, sizeof(gb2312), strlen("中")) == 2);

  const uint8_t utf8_bom[] = {0xEF, 0xBB, 0xBF, 0xE4, 0xB8, 0xAD};
  encoding = text_encoding_detect(utf8_bom, sizeof(utf8_bom), &bom_skip);
  assert(encoding == TEXT_ENCODING_UTF8);
  assert(bom_skip == 3);
  converted_len = text_encoding_decode_to_utf8(
      encoding, utf8_bom + bom_skip, sizeof(utf8_bom) - bom_skip,
      converted, sizeof(converted));
  assert(converted_len == strlen("中"));
  assert(strcmp(converted, "中") == 0);

  const uint8_t crlf[] = "first\r\nsecond";
  converted_len = text_encoding_decode_to_utf8(
      TEXT_ENCODING_UTF8, crlf, sizeof(crlf) - 1, converted, sizeof(converted));
  assert(converted_len == strlen("first\nsecond"));
  assert(strcmp(converted, "first\nsecond") == 0);
  assert(text_encoding_raw_offset_for_utf8_len(
             TEXT_ENCODING_UTF8, crlf, sizeof(crlf) - 1, strlen("first\n")) == 7);
}

static void test_lrc_timestamps_offset_repeat_and_sort(void) {
  preview_audio_lrc_parse(
      "[offset:+500]\n"
      "[00:20.250]later\n"
      "[00:01.5][00:03.250]repeat\n"
      "[00:00]first\n");
  assert(preview_audio_lrc_group_count() == 4);
  assert(preview_audio_lrc_current_group(0) == -1);
  assert(preview_audio_lrc_current_group(500) == 0);
  assert(strcmp(preview_audio_lrc_group_text(0), "first") == 0);
  assert(preview_audio_lrc_current_group(2000) == 1);
  assert(strcmp(preview_audio_lrc_group_text(1), "repeat") == 0);
  assert(preview_audio_lrc_current_group(3750) == 2);
  assert(strcmp(preview_audio_lrc_group_text(2), "repeat") == 0);
  assert(preview_audio_lrc_current_group(20750) == 3);
  assert(strcmp(preview_audio_lrc_group_text(3), "later") == 0);
}

static void test_lrc_hour_timestamps_are_not_displayed(void) {
  preview_audio_lrc_parse(
      "[00:00:00]first\n"
      "[00:00:01]second\n"
      "[00:00:02.500]third\n");
  assert(preview_audio_lrc_group_count() == 3);
  assert(preview_audio_lrc_current_group(0) == 0);
  assert(strcmp(preview_audio_lrc_group_text(0), "first") == 0);
  assert(preview_audio_lrc_current_group(1000) == 1);
  assert(strcmp(preview_audio_lrc_group_text(1), "second") == 0);
  assert(preview_audio_lrc_current_group(2500) == 2);
  assert(strcmp(preview_audio_lrc_group_text(2), "third") == 0);
}

static void test_lrc_word_timestamps_are_stripped(void) {
  preview_audio_lrc_parse(
      "[tool:LDDC v0.9.2 https://github.com/chenmozhijin/LDDC]\n"
      "[00:00.000]お[00:00.059]......\n"
      "[00:01.000]走[00:01.250]过[00:01.500]街\n"
      "[00:03.00]<00:03.00>Hello <00:03.50>world\n"
      "[00:05.00]plain\n");
  assert(preview_audio_lrc_group_count() == 4);
  assert(strcmp(preview_audio_lrc_group_text(0), "お......") == 0);
  assert(strcmp(preview_audio_lrc_group_text(1), "走过街") == 0);
  assert(strcmp(preview_audio_lrc_group_text(2), "Hello world") == 0);
  assert(strcmp(preview_audio_lrc_group_text(3), "plain") == 0);
  preview_audio_lrc_parse("[00:01.00]<00:01.00>\n");
  assert(!preview_audio_lrc_has_data());
}

static void test_lrc_inline_timestamps_with_repeat_stamps(void) {
  preview_audio_lrc_parse("[00:15.00][00:20.00]重复[00:20.50]的一句\n");
  assert(preview_audio_lrc_group_count() == 2);
  assert(preview_audio_lrc_current_group(14999) == -1);
  assert(preview_audio_lrc_current_group(15000) == 0);
  assert(strcmp(preview_audio_lrc_group_text(0), "重复的一句") == 0);
  assert(preview_audio_lrc_current_group(20000) == 1);
  assert(strcmp(preview_audio_lrc_group_text(1), "重复的一句") == 0);
}

static void test_lrc_metadata_and_plain_fallback_strip_content(void) {
  preview_audio_lrc_parse(
      "[ti:song]\n"
      "[ar:artist]\n"
      "[al:album]\n"
      "[au:author]\n"
      "[by:maker]\n"
      "[re:editor]\n"
      "[ve:1.0]\n"
      "[length:03:21]\n"
      "[tool : LDDC]\n"
      "[encoding:UTF-8]\n"
      "[offset: +200]\n"
      "[00:10.00]line\n");
  assert(preview_audio_lrc_group_count() == 1);
  assert(preview_audio_lrc_current_group(10199) == -1);
  assert(preview_audio_lrc_current_group(10200) == 0);
  assert(strcmp(preview_audio_lrc_group_text(0), "line") == 0);

  preview_audio_lrc_parse(
      "[tool:LDDC]\n"
      "[ar:artist]\n"
      "[offset: +100]\n"
      "Hello <00:01.00>world [00:02.00]again\n"
      "second\n");
  assert(preview_audio_lrc_group_count() == 2);
  assert(preview_audio_lrc_current_group(0) == -1);
  assert(strcmp(preview_audio_lrc_group_text(0), "Hello world again") == 0);
  assert(strcmp(preview_audio_lrc_group_text(1), "second") == 0);
}

static void test_lrc_same_timestamp_group_and_negative_offset(void) {
  preview_audio_lrc_parse(
      "[offset:-2000]\n"
      "[00:01.00]原文\n"
      "[00:01.00]translation\n");
  assert(preview_audio_lrc_group_count() == 1);
  assert(preview_audio_lrc_current_group(0) == 0);
  assert(strcmp(preview_audio_lrc_group_text(0), "原文 / translation") == 0);
}

static void test_lrc_plain_text_fallback_and_empty(void) {
  preview_audio_lrc_parse("[ar:artist]\nplain one\nplain two\n");
  assert(preview_audio_lrc_has_data());
  assert(preview_audio_lrc_group_count() == 2);
  assert(preview_audio_lrc_current_group(0) == -1);
  assert(strcmp(preview_audio_lrc_group_text(0), "plain one") == 0);
  preview_audio_lrc_parse(NULL);
  assert(!preview_audio_lrc_has_data());
  assert(preview_audio_lrc_group_count() == 0);
}

static void test_vtt_cues_and_tags(void) {
  const char *vtt =
      "\xef\xbb\xbfWEBVTT\r\n\r\n"
      "NOTE ignored note\r\nnot a cue\r\n\r\n"
      "cue-id\r\n"
      "00:00:10.000 --> 00:00:12.000 align:middle line:90%\r\n"
      "<v singer><c.yellow>later</c></v>\r\n\r\n"
      "00:01,5 --> 00:03,000\r\n"
      "first\r\nsecond\r\n\r\n";
  preview_audio_lrc_parse_vtt(vtt);
  assert(preview_audio_lrc_group_count() == 2);
  assert(preview_audio_lrc_current_group(1499) == -1);
  assert(preview_audio_lrc_current_group(1500) == 0);
  assert(strcmp(preview_audio_lrc_group_text(0), "first second") == 0);
  assert(preview_audio_lrc_current_group(10000) == 1);
  assert(strcmp(preview_audio_lrc_group_text(1), "later") == 0);
}

static void test_vtt_strips_word_timestamps_and_blocks(void) {
  const char *vtt =
      "WEBVTT\n\n"
      "NOTE ignored\nmore\n\n"
      "cue-id\n"
      "00:00:10.000 --> 00:00:15.000 align:middle line:90%\n"
      "<v singer><c.yellow>标签歌词</c></v>\n\n"
      "00:00:20.000 --> 00:00:22.000\n"
      "<00:00:20.500>逐字<00:00:21.000>时间戳\n\n"
      "STYLE\n::cue { color: red; }\n\n"
      "REGION\nid:fred\n\n";
  preview_audio_lrc_parse_vtt(vtt);
  assert(preview_audio_lrc_group_count() == 2);
  assert(preview_audio_lrc_current_group(10000) == 0);
  assert(strcmp(preview_audio_lrc_group_text(0), "标签歌词") == 0);
  assert(preview_audio_lrc_current_group(20000) == 1);
  assert(strcmp(preview_audio_lrc_group_text(1), "逐字时间戳") == 0);
}

static void test_vtt_drops_empty_and_untimed_text(void) {
  preview_audio_lrc_parse_vtt("WEBVTT\n\nuntimed text\n\n");
  assert(!preview_audio_lrc_has_data());
  preview_audio_lrc_parse_vtt("WEBVTT\n\n00:00:01.000 --> 00:00:02.000\n<c.empty></c>\n");
  assert(!preview_audio_lrc_has_data());
}

int main(void) {
  test_id3_txxx_lyrics_preferred();
  test_natural_filename_order();
  test_text_encoding_detect_and_convert();
  test_lrc_timestamps_offset_repeat_and_sort();
  test_lrc_hour_timestamps_are_not_displayed();
  test_lrc_word_timestamps_are_stripped();
  test_lrc_inline_timestamps_with_repeat_stamps();
  test_lrc_metadata_and_plain_fallback_strip_content();
  test_lrc_same_timestamp_group_and_negative_offset();
  test_lrc_plain_text_fallback_and_empty();
  test_vtt_cues_and_tags();
  test_vtt_strips_word_timestamps_and_blocks();
  test_vtt_drops_empty_and_untimed_text();
  puts("preview audio lyrics tests passed");
  return 0;
}
