/**
 * @file id3.c
 * @brief Lightweight ID3v2 + ID3v1 parser with UTF-8 output.
 *
 * Supports ID3v2.2 / v2.3 / v2.4 text frames (TIT2, TPE1, TALB) and
 * ID3v1 trailers.  All source encodings are converted to UTF-8.
 */

#include "id3.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

/* ---- platform fopen (UTF-8 paths on Windows) ------------------------- */
#ifdef _WIN32
#include <windows.h>
static FILE *id3_fopen(const char *path, const char *mode) {
  wchar_t wpath[1024];
  wchar_t wmode[32];
  if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, 1024) <= 0)
    return NULL;
  if (MultiByteToWideChar(CP_UTF8, 0, mode, -1, wmode, 32) <= 0)
    return NULL;
  return _wfopen(wpath, wmode);
}
#else
#define id3_fopen(path, mode) fopen(path, mode)
#endif

/* ------------------------------------------------------------------ helpers */

#define MP3_PICTURE_MAX_BYTES (3u * 1024u * 1024u)
#define MP3_APIC_MAX_DESCRIPTION_BYTES 4096u

static void *id3_picture_alloc(size_t size) {
#ifdef ESP_PLATFORM
  void *p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (p)
    return p;
#endif
  return malloc(size);
}

static bool ascii_contains_ci(const char *s, const char *needle) {
  if (!s || !needle || !needle[0])
    return false;
  size_t nlen = strlen(needle);
  size_t slen = strlen(s);
  if (nlen > slen)
    return false;
  for (size_t i = 0; i + nlen <= slen; i++) {
    size_t j = 0;
    for (; j < nlen; j++) {
      char a = s[i + j];
      char b = needle[j];
      if (a >= 'A' && a <= 'Z')
        a = (char)(a - 'A' + 'a');
      if (b >= 'A' && b <= 'Z')
        b = (char)(b - 'A' + 'a');
      if (a != b)
        break;
    }
    if (j == nlen)
      return true;
  }
  return false;
}

static bool is_lyrics_descriptor(const char *desc) {
  if (!desc || !desc[0])
    return false;
  if ((unsigned char)desc[0] == 0xEF &&
      (unsigned char)desc[1] == 0xBB &&
      (unsigned char)desc[2] == 0xBF)
    desc += 3;
  while (*desc == ' ' || *desc == '\t' || *desc == '\r' || *desc == '\n')
    desc++;
  return ascii_contains_ci(desc, "lyric") || ascii_contains_ci(desc, "uslt");
}

static bool has_lrc_timestamps(const char *text) {
  if (!text)
    return false;
  for (const char *p = text; *p; p++) {
    if (*p != '[')
      continue;
    const char *q = p + 1;
    int digits = 0;
    while (*q >= '0' && *q <= '9' && digits < 3) {
      q++;
      digits++;
    }
    if (digits == 0 || *q != ':')
      continue;
    q++;
    int sec_digits = 0;
    while (*q >= '0' && *q <= '9' && sec_digits < 2) {
      q++;
      sec_digits++;
    }
    if (sec_digits == 2)
      return true;
  }
  return false;
}

/** Split an encoding-prefixed descriptor/value pair. */
static bool split_encoded_pair(uint8_t enc, const uint8_t *data, size_t len,
                               const uint8_t **desc, size_t *desc_len,
                               const uint8_t **value, size_t *value_len) {
  if (!data || len == 0)
    return false;
  if (enc == 0x01 || enc == 0x02) {
    for (size_t i = 0; i + 1 < len; i += 2) {
      if (data[i] == 0 && data[i + 1] == 0) {
        *desc = data;
        *desc_len = i;
        *value = data + i + 2;
        *value_len = len - i - 2;
        return true;
      }
    }
    return false;
  }
  const uint8_t *nul = (const uint8_t *)memchr(data, 0, len);
  if (!nul)
    return false;
  *desc = data;
  *desc_len = (size_t)(nul - data);
  *value = nul + 1;
  *value_len = len - *desc_len - 1;
  return true;
}

/* Parse an ID3v2.3/2.4 APIC frame and extract the embedded JPEG/PNG bytes. */
static bool read_apic_frame(FILE *f, uint32_t fsize, mp3_tags_t *out) {
  if (!f || !out || fsize < 6 ||
      fsize > MP3_PICTURE_MAX_BYTES + MP3_APIC_MAX_DESCRIPTION_BYTES)
    return false;

  long frame_start = ftell(f);
  if (frame_start < 0)
    return false;
  long frame_end = frame_start + (long)fsize;

  uint8_t enc = 0;
  if (fread(&enc, 1, 1, f) != 1)
    return false;

  char mime[48];
  size_t mi = 0;
  for (;;) {
    uint8_t c;
    if (fread(&c, 1, 1, f) != 1)
      return false;
    if (c == 0)
      break;
    if (mi + 1 < sizeof(mime))
      mime[mi++] = (char)c;
  }
  mime[mi] = '\0';

  uint8_t pic_type = 0;
  if (fread(&pic_type, 1, 1, f) != 1)
    return false;

  if (enc == 0x01 || enc == 0x02) {
    bool terminated = false;
    for (uint32_t i = 0; i + 1 < MP3_APIC_MAX_DESCRIPTION_BYTES; i += 2) {
      uint8_t b[2];
      if (fread(b, 1, 2, f) != 2)
        return false;
      if (b[0] == 0 && b[1] == 0) {
        terminated = true;
        break;
      }
    }
    if (!terminated)
      return false;
  } else {
    bool terminated = false;
    for (uint32_t i = 0; i < MP3_APIC_MAX_DESCRIPTION_BYTES; i++) {
      uint8_t b;
      if (fread(&b, 1, 1, f) != 1)
        return false;
      if (b == 0) {
        terminated = true;
        break;
      }
    }
    if (!terminated)
      return false;
  }

  long data_pos = ftell(f);
  if (data_pos < 0 || data_pos >= frame_end)
    return false;
  size_t data_len = (size_t)(frame_end - data_pos);
  if (data_len == 0 || data_len > MP3_PICTURE_MAX_BYTES)
    return false;

  uint8_t sig[8] = {0};
  size_t sig_n = data_len < sizeof(sig) ? data_len : sizeof(sig);
  if (fread(sig, 1, sig_n, f) != sig_n)
    return false;

  mp3_picture_type_t kind = MP3_PICTURE_NONE;
  static const uint8_t png_sig[8] = {0x89, 0x50, 0x4e, 0x47,
                                     0x0d, 0x0a, 0x1a, 0x0a};
  if (sig_n >= 8 && memcmp(sig, png_sig, 8) == 0) {
    kind = MP3_PICTURE_PNG;
  } else if (sig_n >= 2 && sig[0] == 0xFF && sig[1] == 0xD8) {
    kind = MP3_PICTURE_JPEG;
  } else if (ascii_contains_ci(mime, "png")) {
    kind = MP3_PICTURE_PNG;
  } else if (ascii_contains_ci(mime, "jpeg") ||
             ascii_contains_ci(mime, "jpg")) {
    kind = MP3_PICTURE_JPEG;
  }
  if (kind == MP3_PICTURE_NONE)
    return false;

  /* Keep the front cover (type 3) if present, otherwise the first picture. */
  if (out->picture) {
    if (out->picture_id3_type == 3 && pic_type != 3)
      return false;
    if (out->picture_id3_type != 3 && pic_type != 3)
      return false;
  }

  uint8_t *picture = (uint8_t *)id3_picture_alloc(data_len);
  if (!picture)
    return false;
  if (fseek(f, data_pos, SEEK_SET) != 0) {
    free(picture);
    return false;
  }
  /* Read large embedded covers in small chunks and yield between chunks so
   * background metadata parsing cannot starve the audio task's SD reads. */
  size_t done = 0;
  while (done < data_len) {
    size_t chunk = data_len - done;
    if (chunk > 8192u)
      chunk = 8192u;
    if (fread(picture + done, 1, chunk, f) != chunk) {
      free(picture);
      return false;
    }
    done += chunk;
#ifdef ESP_PLATFORM
    if (done < data_len)
      taskYIELD();
#endif
  }

  free(out->picture);
  out->picture = picture;
  out->picture_size = data_len;
  out->picture_type = kind;
  out->picture_id3_type = pic_type;
  return true;
}

static uint32_t synchsafe_u32(const uint8_t *p) {
  return ((uint32_t)(p[0] & 0x7Fu) << 21) | ((uint32_t)(p[1] & 0x7Fu) << 14) |
         ((uint32_t)(p[2] & 0x7Fu) << 7) | ((uint32_t)(p[3] & 0x7Fu));
}

static uint32_t be_u32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | ((uint32_t)p[3]);
}

/* ---- Latin-1 (ISO-8859-1) → UTF-8 ------------------------------------ */
static bool latin1_to_utf8(const uint8_t *src, size_t len, char *dst,
                           size_t dst_sz) {
  size_t w = 0;
  bool complete = true;
  for (size_t i = 0; i < len; i++) {
    uint8_t c = src[i];
    if (c == 0)
      continue;
    if (c < 0x80) {
      if (w + 1 >= dst_sz) {
        complete = false;
        break;
      }
      dst[w++] = (char)c;
    } else {
      if (w + 2 >= dst_sz) {
        complete = false;
        break;
      }
      dst[w++] = (char)(0xC0 | (c >> 6));
      dst[w++] = (char)(0x80 | (c & 0x3F));
    }
  }
  if (w < dst_sz)
    dst[w] = '\0';
  return complete;
}

/* ---- UTF-16BE / UTF-16-BOM → UTF-8 ----------------------------------- */
static bool utf16_to_utf8(const uint8_t *src, size_t len, uint8_t enc,
                          char *dst, size_t dst_sz) {
  size_t w = 0;
  bool complete = true;
  if (len < 2) {
    if (dst_sz > 0)
      dst[0] = '\0';
    return true;
  }

  bool le = false;
  size_t off = 0;

  if (enc == 0x01 && len >= 2) {
    /* UTF-16 with BOM */
    if (src[0] == 0xFF && src[1] == 0xFE) {
      le = true;
      off = 2;
    } else if (src[0] == 0xFE && src[1] == 0xFF) {
      le = false;
      off = 2;
    } else {
      le = false; /* no BOM, assume BE */
    }
  }

  while (off + 1 < len) {
    uint32_t cp;
    uint16_t u = le ? (uint16_t)(src[off] | (src[off + 1] << 8))
                    : (uint16_t)((src[off] << 8) | src[off + 1]);
    off += 2;

    /* surrogate pair */
    if (u >= 0xD800 && u <= 0xDBFF && off + 1 < len) {
      uint16_t lo = le ? (uint16_t)(src[off] | (src[off + 1] << 8))
                       : (uint16_t)((src[off] << 8) | src[off + 1]);
      off += 2;
      if (lo >= 0xDC00 && lo <= 0xDFFF)
        cp = 0x10000u + ((u - 0xD800u) << 10) + (lo - 0xDC00u);
      else
        cp = u;
    } else {
      cp = u;
    }

    /* encode codepoint → UTF-8; keep room for the final NUL */
    if (cp < 0x80) {
      if (w + 1 >= dst_sz) { complete = false; break; }
      dst[w++] = (char)cp;
    } else if (cp < 0x800) {
      if (w + 2 >= dst_sz) { complete = false; break; }
      dst[w++] = (char)(0xC0 | (cp >> 6));
      dst[w++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
      if (w + 3 >= dst_sz) { complete = false; break; }
      dst[w++] = (char)(0xE0 | (cp >> 12));
      dst[w++] = (char)(0x80 | ((cp >> 6) & 0x3F));
      dst[w++] = (char)(0x80 | (cp & 0x3F));
    } else {
      if (w + 4 >= dst_sz) { complete = false; break; }
      dst[w++] = (char)(0xF0 | (cp >> 18));
      dst[w++] = (char)(0x80 | ((cp >> 12) & 0x3F));
      dst[w++] = (char)(0x80 | ((cp >> 6) & 0x3F));
      dst[w++] = (char)(0x80 | (cp & 0x3F));
    }
  }

  if (w < dst_sz)
    dst[w] = '\0';
  return complete;
}

/* ---- decode a text-frame body ---------------------------------------- */
static bool decode_text_enc(uint8_t enc, const uint8_t *text, size_t tlen,
                            char *out, size_t out_sz) {
  if (!out || out_sz < 2)
    return false;
  out[0] = '\0';
  if (!text || tlen == 0)
    return true;

  /* trim trailing nulls — byte-wise for 8-bit encodings,
   * 2-byte code-unit-wise for UTF-16 so we never split a
   * surrogate or ASCII character whose high byte is 0x00. */
  if (enc == 0x01 || enc == 0x02) {
    while (tlen >= 2 && text[tlen - 2] == 0 && text[tlen - 1] == 0)
      tlen -= 2;
  } else {
    while (tlen > 0 && text[tlen - 1] == 0)
      tlen--;
  }
  if (tlen == 0)
    return true;

  switch (enc) {
  case 0x03: { /* UTF-8 */
    bool complete = true;
    if (tlen > out_sz - 1) {
      tlen = out_sz - 1;
      complete = false;
    }
    memcpy(out, text, tlen);
    out[tlen] = '\0';
    return complete;
  }
  case 0x00: /* ISO-8859-1 */
    return latin1_to_utf8(text, tlen, out, out_sz);
  case 0x01: /* UTF-16 with BOM */
  case 0x02: /* UTF-16BE */
    return utf16_to_utf8(text, tlen, enc, out, out_sz);
  default:
    return false;
  }
}

static void decode_text(const uint8_t *data, size_t len, char *out,
                        size_t out_sz) {
  if (len < 1 || out_sz < 2)
    return;
  (void)decode_text_enc(data[0], data + 1, len - 1, out, out_sz);
}

/* ---- ID3v1 field extractor (fixed-width Latin-1, space-padded) ------ */
static void id3v1_field(const uint8_t *src, size_t len, char *dst,
                        size_t dst_sz) {
  /* find last non-space character */
  size_t end = len;
  while (end > 0 && (src[end - 1] == ' ' || src[end - 1] == 0))
    end--;
  latin1_to_utf8(src, end, dst, dst_sz);
}

/* ---- ID3v1 tag ------------------------------------------------------- */
static bool read_id3v1(FILE *f, mp3_tags_t *out) {
  uint8_t buf[128];
  if (fseek(f, -128, SEEK_END) != 0)
    return false;
  if (fread(buf, 1, 128, f) != 128)
    return false;
  if (memcmp(buf, "TAG", 3) != 0)
    return false;

  id3v1_field(buf + 3, 30, out->title, sizeof(out->title));
  id3v1_field(buf + 33, 30, out->artist, sizeof(out->artist));
  id3v1_field(buf + 63, 30, out->album, sizeof(out->album));
  return true;
}

/* ---- ID3v2 tag ------------------------------------------------------- */
static bool read_id3v2(FILE *f, mp3_tags_t *out) {
  uint8_t hdr[10];
  if (fread(hdr, 1, 10, f) != 10)
    return false;
  if (memcmp(hdr, "ID3", 3) != 0)
    return false;

  uint8_t  ver      = hdr[3]; /* major version (3 or 4 typically) */
  uint8_t  flags    = hdr[5];
  uint32_t tag_size = synchsafe_u32(hdr + 6);
  bool     found    = false;
  size_t   offset   = 10;

  /* skip extended header if present */
  if (flags & 0x40) {
    uint8_t ext[4];
    if (fread(ext, 1, 4, f) != 4)
      return false;
    uint32_t ext_sz = synchsafe_u32(ext);
    if (ext_sz >= 4 && fseek(f, (long)(ext_sz - 4), SEEK_CUR) == 0)
      offset += ext_sz;
    else
      return false;
  }

  size_t end = 10 + tag_size;
  uint8_t fhdr[10];
  uint8_t *buf = NULL;
  size_t buf_cap = 0;
  char *lyrics_tmp = NULL;
  int lyrics_score = -1;

  while (offset < end) {
    if (fread(fhdr, 1, 10, f) != 10)
      break;
    offset += 10;

    /* padding reached */
    if (fhdr[0] == 0)
      break;

    uint32_t fsize = (ver >= 4) ? synchsafe_u32(fhdr + 4) : be_u32(fhdr + 4);
    if (fsize == 0 || offset + fsize > end)
      break;

    if (ver >= 3 && memcmp(fhdr, "APIC", 4) == 0) {
      if (read_apic_frame(f, fsize, out))
        found = true;
      if (fseek(f, (long)(offset + fsize), SEEK_SET) != 0)
        break;
      offset += fsize;
      continue;
    }

    enum { FRAME_TEXT, FRAME_USLT, FRAME_TXXX, FRAME_COMM, FRAME_OTHER } kind =
        FRAME_OTHER;
    char *dest = NULL;
    size_t dest_sz = 0;
    size_t header_len = 0;

    if (memcmp(fhdr, "TIT2", 4) == 0 || memcmp(fhdr, "TT2", 3) == 0) {
      dest = out->title;
      dest_sz = sizeof(out->title);
      kind = FRAME_TEXT;
    } else if (memcmp(fhdr, "TPE1", 4) == 0 ||
               memcmp(fhdr, "TP1", 3) == 0) {
      dest = out->artist;
      dest_sz = sizeof(out->artist);
      kind = FRAME_TEXT;
    } else if (memcmp(fhdr, "TALB", 4) == 0 ||
               memcmp(fhdr, "TAL", 3) == 0) {
      dest = out->album;
      dest_sz = sizeof(out->album);
      kind = FRAME_TEXT;
    } else if (memcmp(fhdr, "USLT", 4) == 0 ||
               memcmp(fhdr, "ULT", 3) == 0) {
      kind = FRAME_USLT;
      header_len = 4; /* encoding + language */
    } else if (memcmp(fhdr, "TXXX", 4) == 0 ||
               memcmp(fhdr, "TXX", 3) == 0) {
      kind = FRAME_TXXX;
      header_len = 1; /* encoding */
    } else if (memcmp(fhdr, "COMM", 4) == 0 ||
               memcmp(fhdr, "COM", 3) == 0) {
      kind = FRAME_COMM;
      header_len = 4; /* encoding + language */
    }

    bool lyrics_frame = kind == FRAME_USLT || kind == FRAME_TXXX ||
                        kind == FRAME_COMM;
    uint32_t max_fsize = lyrics_frame ? 16384u : 4096u;
    if (kind == FRAME_OTHER || (kind == FRAME_TEXT && !dest) ||
        fsize > max_fsize) {
      if (fseek(f, (long)fsize, SEEK_CUR) != 0)
        break;
      offset += fsize;
      continue;
    }

    if (fsize > buf_cap) {
      uint8_t *nb = (uint8_t *)realloc(buf, fsize);
      if (!nb) {
        if (fseek(f, (long)fsize, SEEK_CUR) != 0)
          break;
        offset += fsize;
        continue;
      }
      buf = nb;
      buf_cap = fsize;
    }

    if (fread(buf, 1, fsize, f) != fsize) {
      offset += fsize;
      break;
    }

    if (kind == FRAME_TEXT) {
      decode_text(buf, fsize, dest, dest_sz);
      found = true;
    } else if (lyrics_frame && fsize > header_len) {
      uint8_t enc = buf[0];
      const uint8_t *desc = NULL;
      const uint8_t *value = NULL;
      size_t desc_len = 0;
      size_t value_len = 0;
      bool has_pair = split_encoded_pair(enc, buf + header_len,
                                         fsize - header_len, &desc,
                                         &desc_len, &value, &value_len);
      bool accept = has_pair && value_len > 0;
      char desc_buf[128];
      if (accept && kind != FRAME_USLT) {
        decode_text_enc(enc, desc, desc_len, desc_buf, sizeof(desc_buf));
        accept = is_lyrics_descriptor(desc_buf);
      }
      if (accept) {
        if (!lyrics_tmp)
          lyrics_tmp = (char *)id3_picture_alloc(sizeof(out->lyrics));
        if (lyrics_tmp) {
          bool complete = decode_text_enc(enc, value, value_len, lyrics_tmp,
                                          sizeof(out->lyrics));
          if (lyrics_tmp[0]) {
            bool timed = has_lrc_timestamps(lyrics_tmp);
            int priority = kind == FRAME_TXXX ? 3
                         : kind == FRAME_COMM ? 2
                                              : 1;
            int score = (timed ? 100 : 0) + (complete ? 20 : 0) + priority;
            if (score > lyrics_score) {
              memcpy(out->lyrics, lyrics_tmp, sizeof(out->lyrics));
              lyrics_score = score;
              found = true;
            }
          }
        }
      }
    }
    offset += fsize;
  }

  free(lyrics_tmp);
  free(buf);
  return found;
}

/* ------------------------------------------------------------------ public */

void mp3_tags_release(mp3_tags_t *tags) {
  if (!tags)
    return;
  free(tags->picture);
  tags->picture = NULL;
  tags->picture_size = 0;
  tags->picture_type = MP3_PICTURE_NONE;
  tags->picture_id3_type = 0;
}

bool mp3_read_tags(const char *path, mp3_tags_t *out) {
  if (!path || !out)
    return false;

  memset(out, 0, sizeof(*out));

  FILE *f = id3_fopen(path, "rb");
  if (!f)
    return false;

  bool found = read_id3v2(f, out);
  if (!found)
    found = read_id3v1(f, out);

  fclose(f);
  return found;
}
