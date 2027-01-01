#include "text_encoding.h"

#include <stdbool.h>
#include <string.h>

#include "gb2312_uni.inc"

static bool utf8_decode_one(const uint8_t *s, size_t len, size_t *advance,
                            uint32_t *codepoint) {
  if (!s || len == 0)
    return false;

  uint8_t first = s[0];
  if (first < 0x80) {
    *advance = 1;
    *codepoint = first;
    return true;
  }

  size_t need = 0;
  uint32_t value = 0;
  if (first >= 0xC2 && first <= 0xDF) {
    need = 2;
    value = first & 0x1F;
  } else if (first >= 0xE0 && first <= 0xEF) {
    need = 3;
    value = first & 0x0F;
  } else if (first >= 0xF0 && first <= 0xF4) {
    need = 4;
    value = first & 0x07;
  } else {
    return false;
  }

  if (len < need)
    return false;
  for (size_t i = 1; i < need; i++) {
    if ((s[i] & 0xC0) != 0x80)
      return false;
    value = (value << 6) | (uint32_t)(s[i] & 0x3F);
  }
  if ((need == 3 && value < 0x800) || (need == 4 && value < 0x10000) ||
      value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF))
    return false;

  *advance = need;
  *codepoint = value;
  return true;
}

static size_t utf8_expected_len(uint8_t first) {
  if (first < 0x80)
    return 1;
  if (first >= 0xC2 && first <= 0xDF)
    return 2;
  if (first >= 0xE0 && first <= 0xEF)
    return 3;
  if (first >= 0xF0 && first <= 0xF4)
    return 4;
  return 0;
}

static size_t utf8_encode(uint32_t codepoint, char *out) {
  if (codepoint <= 0x7F) {
    out[0] = (char)codepoint;
    return 1;
  }
  if (codepoint <= 0x7FF) {
    out[0] = (char)(0xC0 | (codepoint >> 6));
    out[1] = (char)(0x80 | (codepoint & 0x3F));
    return 2;
  }
  if (codepoint <= 0xFFFF) {
    out[0] = (char)(0xE0 | (codepoint >> 12));
    out[1] = (char)(0x80 | ((codepoint >> 6) & 0x3F));
    out[2] = (char)(0x80 | (codepoint & 0x3F));
    return 3;
  }
  out[0] = (char)(0xF0 | (codepoint >> 18));
  out[1] = (char)(0x80 | ((codepoint >> 12) & 0x3F));
  out[2] = (char)(0x80 | ((codepoint >> 6) & 0x3F));
  out[3] = (char)(0x80 | (codepoint & 0x3F));
  return 4;
}

static bool gb2312_pair(const uint8_t *s, size_t len, uint32_t *codepoint) {
  if (!s || len < 2 || s[0] < 0xA1 || s[0] > 0xF7 || s[1] < 0xA1 ||
      s[1] > 0xFE)
    return false;
  uint16_t mapped = gb2312_uni[(s[0] - 0xA1) * 94 + (s[1] - 0xA1)];
  *codepoint = mapped == 0xFFFF ? 0xFFFD : mapped;
  return true;
}

text_encoding_t text_encoding_detect(const uint8_t *sample, size_t sample_len,
                                     size_t *out_bom_skip) {
  if (out_bom_skip)
    *out_bom_skip = 0;
  if (!sample && sample_len != 0)
    return TEXT_ENCODING_UTF8;

  if (sample_len >= 3 && sample[0] == 0xEF && sample[1] == 0xBB &&
      sample[2] == 0xBF) {
    if (out_bom_skip)
      *out_bom_skip = 3;
    return TEXT_ENCODING_UTF8;
  }

  size_t ascii = 0;
  size_t utf8_chars = 0;
  size_t gb_pairs = 0;
  size_t bad_utf8 = 0;
  for (size_t i = 0; i < sample_len;) {
    if (sample[i] < 0x80) {
      ascii++;
      i++;
      continue;
    }

    size_t advance = 0;
    uint32_t codepoint = 0;
    size_t need = utf8_expected_len(sample[i]);
    if (need > 0 && sample_len - i < need)
      break;
    if (utf8_decode_one(&sample[i], sample_len - i, &advance, &codepoint)) {
      utf8_chars++;
      i += advance;
    } else {
      bad_utf8++;
      i++;
    }
  }

  for (size_t i = 0; i + 1 < sample_len;) {
    uint32_t codepoint = 0;
    if (sample[i] < 0x80) {
      i++;
    } else if (gb2312_pair(&sample[i], sample_len - i, &codepoint)) {
      gb_pairs++;
      i += 2;
    } else {
      i++;
    }
  }

  if (ascii == sample_len)
    return TEXT_ENCODING_UTF8;
  if (utf8_chars > 0 && bad_utf8 == 0)
    return TEXT_ENCODING_UTF8;
  if (gb_pairs > 0 && gb_pairs > utf8_chars)
    return TEXT_ENCODING_GB2312;
  return TEXT_ENCODING_UTF8;
}

const char *text_encoding_name(text_encoding_t encoding) {
  return encoding == TEXT_ENCODING_GB2312 ? "GB2312" : "UTF-8";
}

static bool decode_one(text_encoding_t encoding, const uint8_t *src,
                       size_t src_len, size_t *advance, uint32_t *codepoint) {
  if (encoding == TEXT_ENCODING_UTF8) {
    if (utf8_decode_one(src, src_len, advance, codepoint))
      return true;
    return false;
  }
  if (src[0] < 0x80) {
    *advance = 1;
    *codepoint = src[0];
    return true;
  }
  if (gb2312_pair(src, src_len, codepoint)) {
    *advance = 2;
    return true;
  }
  return false;
}

size_t text_encoding_decode_to_utf8(text_encoding_t encoding,
                                    const uint8_t *src, size_t src_len,
                                    char *dst, size_t dst_capacity) {
  if (!dst || dst_capacity == 0)
    return 0;
  dst[0] = '\0';
  if (!src && src_len != 0)
    return 0;

  size_t output = 0;
  for (size_t i = 0; i < src_len;) {
    uint32_t codepoint = 0;
    size_t advance = 1;
    if (!decode_one(encoding, &src[i], src_len - i, &advance, &codepoint)) {
      /* Preserve the preview reader's incomplete UTF-8 tail handling. */
      if (encoding == TEXT_ENCODING_UTF8 && i + 4 >= src_len)
        break;
      codepoint = '?';
      advance = 1;
    }
    if (codepoint == '\r') {
      codepoint = '\n';
      if (i + advance < src_len && src[i + advance] == '\n')
        advance++;
    }

    char encoded[4];
    size_t encoded_len = utf8_encode(codepoint, encoded);
    if (output + encoded_len >= dst_capacity)
      break;
    memcpy(dst + output, encoded, encoded_len);
    output += encoded_len;
    i += advance;
  }
  dst[output] = '\0';
  return output;
}

size_t text_encoding_raw_offset_for_utf8_len(text_encoding_t encoding,
                                             const uint8_t *src,
                                             size_t src_len,
                                             size_t utf8_len) {
  if (!src || utf8_len == 0)
    return 0;
  size_t output = 0;
  size_t i = 0;
  while (i < src_len) {
    uint32_t codepoint = 0;
    size_t advance = 1;
    if (!decode_one(encoding, &src[i], src_len - i, &advance, &codepoint)) {
      if (encoding == TEXT_ENCODING_UTF8 && i + 4 >= src_len)
        break;
      codepoint = '?';
      advance = 1;
    }
    if (codepoint == '\r') {
      codepoint = '\n';
      if (i + advance < src_len && src[i + advance] == '\n')
        advance++;
    }
    char encoded[4];
    size_t encoded_len = utf8_encode(codepoint, encoded);
    output += encoded_len;
    i += advance;
    if (output >= utf8_len)
      return i;
  }
  return i;
}
