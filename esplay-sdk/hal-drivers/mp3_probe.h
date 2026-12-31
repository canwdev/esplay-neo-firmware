#ifndef ESPLAY_MP3_PROBE_H
#define ESPLAY_MP3_PROBE_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Lightweight MP3 stream probe for accurate seeking:
 * - skips ID3v2 at the start and ID3v1 at the end;
 * - validates Layer III frame headers;
 * - parses Xing/Info (frame count, byte count, 100-entry TOC) and VBRI;
 * - falls back to CBR duration from the first frame when no VBR header exists. */

#define MP3_PROBE_FRAME_BUF 2048
#define MP3_PROBE_SEEK_PREROLL_FRAMES 12u

typedef struct {
  long     first_frame;      /* first MPEG frame (may be an Info/Xing frame) */
  long     media_start;      /* first audio frame (after ID3v2 / Xing frame) */
  long     media_end;        /* end of audio data (before ID3v1) */
  uint32_t media_bytes;
  uint32_t duration_ms;
  uint32_t frame_count;
  uint32_t samples_per_frame;
  uint32_t sample_rate;
  uint16_t bitrate_kbps;
  uint8_t  channels;
  uint8_t  toc[100];
  bool     has_toc;
  bool     has_xing;
  bool     is_vbr;
  bool     valid;
} mp3_probe_t;

static inline uint32_t mp3_probe_be32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline bool mp3_probe_header_valid(const uint8_t h[4],
                                          uint32_t *out_frame_bytes,
                                          uint32_t *out_samples,
                                          uint32_t *out_rate,
                                          uint32_t *out_kbps,
                                          uint8_t *out_channels) {
  if (!h || h[0] != 0xFF || (h[1] & 0xE0) != 0xE0)
    return false;
  uint32_t ver_bits = (uint32_t)(h[1] >> 3) & 3u;
  if (ver_bits == 1u)
    return false;
  uint32_t layer = (uint32_t)(h[1] >> 1) & 3u;
  if (layer != 1u) /* Layer III only */
    return false;
  uint32_t bi = (uint32_t)(h[2] >> 4) & 0x0Fu;
  uint32_t si = (uint32_t)(h[2] >> 2) & 0x03u;
  if (bi == 0u || bi == 15u || si == 3u)
    return false;

  static const uint16_t kbps_mpeg1[15] = {
      0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
  static const uint16_t kbps_mpeg2[15] = {
      0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160};
  static const uint32_t rates[3] = {44100u, 48000u, 32000u};

  bool mpeg1 = ver_bits == 3u;
  uint32_t kbps = mpeg1 ? kbps_mpeg1[bi] : kbps_mpeg2[bi];
  uint32_t rate = rates[si];
  if (!mpeg1) {
    if (ver_bits == 2u)
      rate /= 2u;
    else
      rate /= 4u;
  }
  uint32_t samples = mpeg1 ? 1152u : 576u;
  uint32_t padding = ((uint32_t)(h[2] >> 1)) & 1u;
  uint32_t frame_bytes = (samples * kbps * 125u) / rate + padding;
  if (frame_bytes < 24u || frame_bytes > 2048u)
    return false;

  if (out_frame_bytes)
    *out_frame_bytes = frame_bytes;
  if (out_samples)
    *out_samples = samples;
  if (out_rate)
    *out_rate = rate;
  if (out_kbps)
    *out_kbps = kbps;
  if (out_channels)
    *out_channels = ((h[3] >> 6) == 3u) ? 1u : 2u;
  return true;
}

static void mp3_probe_init(mp3_probe_t *p) {
  if (p)
    memset(p, 0, sizeof(*p));
}

static bool mp3_probe_file(FILE *f, long file_size, mp3_probe_t *out) {
  if (!f || !out || file_size < 32)
    return false;
  mp3_probe_init(out);

  /* ID3v2 header size (synchsafe) and optional footer. */
  long id3v2_end = 0;
  if (fseek(f, 0, SEEK_SET) == 0) {
    uint8_t hdr[10];
    if (fread(hdr, 1, sizeof(hdr), f) == sizeof(hdr) &&
        memcmp(hdr, "ID3", 3) == 0) {
      uint32_t sz = ((uint32_t)(hdr[6] & 0x7F) << 21) |
                    ((uint32_t)(hdr[7] & 0x7F) << 14) |
                    ((uint32_t)(hdr[8] & 0x7F) << 7) |
                    (uint32_t)(hdr[9] & 0x7F);
      id3v2_end = 10 + (long)sz;
      if (hdr[5] & 0x10)
        id3v2_end += 10;
      if (id3v2_end < 0 || id3v2_end >= file_size)
        id3v2_end = 0;
    }
  }

  long audio_end = file_size;
  if (file_size >= 128 && fseek(f, file_size - 128, SEEK_SET) == 0) {
    uint8_t tag[3];
    if (fread(tag, 1, sizeof(tag), f) == sizeof(tag) &&
        memcmp(tag, "TAG", 3) == 0)
      audio_end -= 128;
  }
  if (audio_end <= id3v2_end + 8)
    return false;

  /* Scan a small window after ID3v2 for the first valid Layer III frame. */
  if (fseek(f, id3v2_end, SEEK_SET) != 0)
    return false;
  uint8_t scan[2048];
  size_t nscan = fread(scan, 1, sizeof(scan), f);
  long first_off = -1;
  uint32_t frame_bytes = 0, samples = 0, rate = 0, kbps = 0;
  uint8_t channels = 0;
  for (size_t i = 0; i + 4 <= nscan; i++) {
    if (mp3_probe_header_valid(scan + i, &frame_bytes, &samples, &rate,
                               &kbps, &channels)) {
      long cand = id3v2_end + (long)i;
      if (cand + (long)frame_bytes > audio_end)
        continue;
      /* Confirm the following frame as well to reject false sync words. */
      if (cand + (long)frame_bytes + 4 <= audio_end &&
          fseek(f, cand + (long)frame_bytes, SEEK_SET) == 0) {
        uint8_t next[4];
        uint32_t fb2 = 0, s2 = 0, r2 = 0, k2 = 0;
        uint8_t ch2 = 0;
        if (fread(next, 1, 4, f) != 4 ||
            !mp3_probe_header_valid(next, &fb2, &s2, &r2, &k2, &ch2) ||
            r2 != rate || s2 != samples) {
          if (fseek(f, id3v2_end + (long)nscan, SEEK_SET) != 0)
            return false;
          continue;
        }
      }
      first_off = cand;
      break;
    }
  }
  if (first_off < 0)
    return false;

  out->sample_rate = rate;
  out->samples_per_frame = samples;
  out->bitrate_kbps = (uint16_t)kbps;
  out->channels = channels;
  out->first_frame = first_off;
  out->media_start = first_off;
  out->media_end = audio_end;
  out->media_bytes = (uint32_t)(audio_end - first_off);

  uint32_t xing_frames = 0;
  uint32_t xing_bytes = 0;
  bool has_frames = false;
  bool has_bytes = false;
  bool skipped_header_frame = false;

  if (fseek(f, first_off, SEEK_SET) == 0 && frame_bytes <= MP3_PROBE_FRAME_BUF) {
    uint8_t frame[MP3_PROBE_FRAME_BUF];
    size_t got = fread(frame, 1, frame_bytes, f);
    if (got >= frame_bytes) {
      bool mpeg1 = (frame[1] & 0x08) != 0;
      uint32_t side = mpeg1 ? (channels == 1 ? 17u : 32u)
                            : (channels == 1 ? 9u : 17u);
      size_t xing_off = 4u + side;
      if (xing_off + 8u <= got &&
          (memcmp(frame + xing_off, "Xing", 4) == 0 ||
           memcmp(frame + xing_off, "Info", 4) == 0)) {
        out->has_xing = true;
        out->is_vbr = memcmp(frame + xing_off, "Xing", 4) == 0;
        uint32_t flags = mp3_probe_be32(frame + xing_off + 4);
        size_t q = xing_off + 8u;
        if ((flags & 1u) && q + 4u <= got) {
          xing_frames = mp3_probe_be32(frame + q);
          has_frames = xing_frames > 0;
          q += 4u;
        }
        if ((flags & 2u) && q + 4u <= got) {
          xing_bytes = mp3_probe_be32(frame + q);
          has_bytes = xing_bytes > 0;
          q += 4u;
        }
        if ((flags & 4u) && q + 100u <= got) {
          memcpy(out->toc, frame + q, 100);
          out->has_toc = true;
          q += 100u;
        }
        skipped_header_frame = true;
      } else if (36u + 18u <= got &&
                 memcmp(frame + 36u, "VBRI", 4) == 0) {
        out->has_xing = true;
        out->is_vbr = true;
        xing_bytes = mp3_probe_be32(frame + 46u);
        xing_frames = mp3_probe_be32(frame + 50u);
        has_bytes = xing_bytes > 0;
        has_frames = xing_frames > 0;
        skipped_header_frame = true;
      }
    }
  }

  if (skipped_header_frame) {
    out->media_start = first_off + (long)frame_bytes;
    if (has_bytes && xing_bytes > frame_bytes)
      out->media_bytes = xing_bytes - frame_bytes;
    else if (audio_end > out->media_start)
      out->media_bytes = (uint32_t)(audio_end - out->media_start);
  }
  if (out->media_bytes == 0 || out->media_start >= audio_end)
    return false;

  if (has_frames) {
    out->frame_count = xing_frames;
    uint64_t dur = (uint64_t)xing_frames * samples * 1000ULL / rate;
    if (dur > 0 && dur <= UINT32_MAX)
      out->duration_ms = (uint32_t)dur;
  }
  if (out->duration_ms == 0 && out->media_bytes > 0 && kbps > 0) {
    uint64_t dur = (uint64_t)out->media_bytes * 8ULL / kbps;
    if (dur > 0 && dur <= UINT32_MAX)
      out->duration_ms = (uint32_t)dur;
  }
  if (out->duration_ms == 0)
    return false;
  out->valid = true;
  return true;
}

/* Find a nearby frame boundary before frame_pos so the decoder can rebuild
 * Layer III bit-reservoir and synthesis-filter history after a random seek. */
static long mp3_probe_preroll_start(FILE *f, long frame_pos, long media_start,
                                    uint32_t sample_rate,
                                    uint32_t samples_per_frame,
                                    uint32_t *out_frames) {
  if (out_frames)
    *out_frames = 0;
  if (!f || frame_pos <= media_start)
    return frame_pos;

  long pos = frame_pos;
  uint32_t frames = 0;
  uint8_t scan[MP3_PROBE_FRAME_BUF];
  while (frames < MP3_PROBE_SEEK_PREROLL_FRAMES) {
    long start = pos - (long)sizeof(scan);
    if (start < media_start)
      start = media_start;
    long span = pos - start;
    if (span < 4 || fseek(f, start, SEEK_SET) != 0)
      break;

    size_t n = fread(scan, 1, (size_t)span, f);
    long previous = -1;
    for (size_t i = 0; i + 4 <= n; i++) {
      uint32_t frame_bytes = 0, samples = 0, rate = 0, kbps = 0;
      if (!mp3_probe_header_valid(scan + i, &frame_bytes, &samples, &rate,
                                  &kbps, NULL))
        continue;
      if (start + (long)i + (long)frame_bytes == pos &&
          rate == sample_rate && samples == samples_per_frame)
        previous = start + (long)i;
    }
    if (previous < 0)
      break;
    pos = previous;
    frames++;
  }
  if (out_frames)
    *out_frames = frames;
  return pos;
}

static long mp3_probe_offset_for_ms(const mp3_probe_t *p, uint32_t target_ms) {
  if (!p || !p->valid)
    return 0;
  if (target_ms >= p->duration_ms)
    return p->media_end > 0 ? p->media_end - 1 : p->media_start;
  if (p->duration_ms == 0)
    return p->media_start;

  uint32_t v256;
  if (p->has_toc && p->is_vbr) {
    uint64_t pnum = (uint64_t)target_ms * 100ULL;
    uint32_t idx = (uint32_t)(pnum / p->duration_ms);
    uint32_t rem = (uint32_t)(pnum % p->duration_ms);
    if (idx >= 99u) {
      int64_t extra = (int64_t)(256u - p->toc[99]) * (int64_t)rem /
                      (int64_t)p->duration_ms;
      int64_t v = (int64_t)p->toc[99] + extra;
      if (v < 0)
        v = 0;
      if (v > 256)
        v = 256;
      v256 = (uint32_t)v;
    } else {
      int64_t diff = (int64_t)p->toc[idx + 1] - (int64_t)p->toc[idx];
      int64_t v = (int64_t)p->toc[idx] +
                  (diff * (int64_t)rem) / (int64_t)p->duration_ms;
      if (v < 0)
        v = 0;
      if (v > 256)
        v = 256;
      v256 = (uint32_t)v;
    }
    uint64_t byte_off = (uint64_t)p->media_bytes * v256 / 256ULL;
    long pos = p->media_start + (long)byte_off;
    if (pos >= p->media_end)
      pos = p->media_end - 1;
    return pos;
  }

  uint64_t byte_off = (uint64_t)p->media_bytes * target_ms / p->duration_ms;
  long pos = p->media_start + (long)byte_off;
  if (pos >= p->media_end)
    pos = p->media_end - 1;
  return pos;
}

#endif /* ESPLAY_MP3_PROBE_H */
