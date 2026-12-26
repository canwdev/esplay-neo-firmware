#include "preview_jpeg_progressive.h"

#include "platform_log.h"
#include "platform_mem.h"

#include <stdlib.h>
#include <string.h>

#define PJ_MAX_COMPONENTS 4
#define PJ_READER_BUF_SIZE 1024
#define PJ_MEM_RESERVE (128u * 1024u)
#define PJ_MAX_PIXELS (64000000ULL)

/* Zigzag index -> natural raster index (row * 8 + col). */
static const uint8_t pj_zigzag[64] = {
    0,  1,  8, 16,  9,  2,  3, 10,
   17, 24, 32, 25, 18, 11,  4,  5,
   12, 19, 26, 33, 40, 48, 41, 34,
   27, 20, 13,  6,  7, 14, 21, 28,
   35, 42, 49, 56, 57, 50, 43, 36,
   29, 22, 15, 23, 30, 37, 44, 51,
   58, 59, 52, 45, 38, 31, 39, 46,
   53, 60, 61, 54, 47, 55, 62, 63};

typedef struct {
  FILE *file;
  const uint8_t *mem;
  size_t mem_len;
  size_t mem_pos;
  uint8_t buf[PJ_READER_BUF_SIZE];
  int pos;
  int len;
  bool eof;
} pj_reader_t;

typedef struct {
  pj_reader_t *reader;
  uint32_t buf;
  int bits;
  bool marker;
} pj_bits_t;

typedef struct {
  uint8_t bits[17];
  uint8_t vals[256];
  int mincode[17];
  int maxcode[17];
  int valptr[17];
  int nvals;
  bool valid;
} pj_huff_t;

typedef struct {
  int id;
  int h;
  int v;
  int tq;
  int bw;
  int bh;
  int pad_bw;
  int pad_bh;
  int16_t *coeffs;
} pj_comp_t;

typedef struct {
  pj_reader_t rd;
  pj_huff_t dc_huff[4];
  pj_huff_t ac_huff[4];
  uint16_t qtbl[4][64];
  bool qtbl_valid[4];
  int coeff_m;
  int coeff_k;
  int zz_to_slot[64];
  int slot_to_zz[16];
  int restart_interval;
  pj_comp_t comp[PJ_MAX_COMPONENTS];
  int ncomp;
  int width;
  int height;
  int sampling_h;
  int sampling_v;
  int32_t max_w;
  int32_t max_h;
  bool have_frame;
  bool baseline;
  bool dc_done[PJ_MAX_COMPONENTS];
  bool dc_complete;
} pj_decoder_t;

typedef struct {
  int ncomp;
  int ci[PJ_MAX_COMPONENTS];
  int td[PJ_MAX_COMPONENTS];
  int ta[PJ_MAX_COMPONENTS];
  int ss;
  int se;
  int ah;
  int al;
} pj_scan_t;

static bool pj_memory_ok(uint64_t total_need, uint64_t largest_alloc) {
#ifdef TARGET_SIM
  (void)total_need;
  (void)largest_alloc;
  return true;
#else
  return (uint64_t)platform_free_heap_all() >= total_need &&
         (uint64_t)platform_largest_free_block() >= largest_alloc;
#endif
}

/* ------------------------------------------------------------------ reader */

static int pj_getc(pj_reader_t *r) {
  if (r->mem) {
    if (r->mem_pos >= r->mem_len) {
      r->eof = true;
      return -1;
    }
    return r->mem[r->mem_pos++];
  }
  if (r->pos >= r->len) {
    size_t n = fread(r->buf, 1, sizeof(r->buf), r->file);
    r->pos = 0;
    r->len = (int)n;
    if (n == 0) {
      r->eof = true;
      return -1;
    }
  }
  return r->buf[r->pos++];
}

static int pj_read_u16(pj_reader_t *r) {
  int a = pj_getc(r);
  int b = pj_getc(r);
  if (a < 0 || b < 0)
    return -1;
  return (a << 8) | b;
}

static bool pj_skip_bytes(pj_reader_t *r, int count) {
  while (count-- > 0) {
    if (pj_getc(r) < 0)
      return false;
  }
  return true;
}

/* Read the next marker code (after consuming 0xFF prefix, skipping fill bytes).
 * Returns -1 on EOF. */
static int pj_next_marker(pj_reader_t *r) {
  for (;;) {
    int c = pj_getc(r);
    if (c < 0)
      return -1;
    if (c != 0xFF)
      continue;
    do {
      c = pj_getc(r);
    } while (c == 0xFF);
    if (c < 0)
      return -1;
    if (c == 0x00)
      continue;
    return c;
  }
}

/* --------------------------------------------------------------- bitstream */

static void pj_bits_init(pj_bits_t *b, pj_reader_t *r) {
  b->reader = r;
  b->buf = 0;
  b->bits = 0;
  b->marker = false;
}

static void pj_bits_align(pj_bits_t *b) {
  b->buf = 0;
  b->bits = 0;
  b->marker = false;
}

static int pj_bits_raw_byte(pj_bits_t *b) {
  if (b->marker)
    return -1;
  int c = pj_getc(b->reader);
  if (c < 0) {
    b->marker = true;
    return -1;
  }
  if (c == 0xFF) {
    int d;
    do {
      d = pj_getc(b->reader);
    } while (d == 0xFF);
    if (d < 0) {
      b->marker = true;
      return -1;
    }
    if (d == 0x00)
      return 0xFF;
    /* Entropy data ended at the next marker. */
    b->marker = true;
    return -1;
  }
  return c;
}

static int pj_get_bits(pj_bits_t *b, int n) {
  if (n <= 0)
    return 0;
  while (b->bits < n) {
    int v = pj_bits_raw_byte(b);
    if (v < 0)
      return -1;
    b->buf = (b->buf << 8) | (uint32_t)(uint8_t)v;
    b->bits += 8;
  }
  b->bits -= n;
  return (int)((b->buf >> b->bits) & ((1u << n) - 1u));
}

static bool pj_receive_extend(pj_bits_t *b, int s, int *out) {
  if (s == 0) {
    *out = 0;
    return true;
  }
  if (s > 16)
    return false;
  int v = pj_get_bits(b, s);
  if (v < 0)
    return false;
  if (v < (1 << (s - 1)))
    v -= (1 << s) - 1;
  *out = v;
  return true;
}

static bool pj_build_huff(pj_huff_t *h, const uint8_t bits[17],
                          const uint8_t *vals, int nvals) {
  if (nvals < 0 || nvals > 256)
    return false;
  memset(h, 0, sizeof(*h));
  int code = 0;
  int k = 0;
  for (int l = 1; l <= 16; ++l) {
    h->bits[l] = bits[l];
    h->mincode[l] = code;
    h->valptr[l] = k;
    code += bits[l];
    if (code > (1 << l))
      return false;
    h->maxcode[l] = code - 1;
    k += bits[l];
    if (k > 256)
      return false;
    code <<= 1;
  }
  if (k != nvals)
    return false;
  if (nvals > 0)
    memcpy(h->vals, vals, (size_t)nvals);
  h->nvals = nvals;
  h->valid = true;
  return true;
}

static int pj_decode_huff(pj_bits_t *b, const pj_huff_t *h) {
  if (!h->valid)
    return -1;
  int code = 0;
  for (int l = 1; l <= 16; ++l) {
    int bit = pj_get_bits(b, 1);
    if (bit < 0)
      return -1;
    code = (code << 1) | bit;
    if (h->bits[l] && code >= h->mincode[l] && code <= h->maxcode[l]) {
      int idx = h->valptr[l] + (code - h->mincode[l]);
      if (idx < 0 || idx >= h->nvals)
        return -1;
      return h->vals[idx];
    }
  }
  return -1;
}

/* --------------------------------------------------------------- segments */

static bool pj_parse_dht(pj_decoder_t *d, int len) {
  pj_reader_t *r = &d->rd;
  int rem = len;
  while (rem > 0) {
    int tcth = pj_getc(r);
    rem--;
    if (tcth < 0 || rem < 16)
      return false;
    uint8_t bits[17];
    memset(bits, 0, sizeof(bits));
    int total = 0;
    for (int i = 1; i <= 16; ++i) {
      int c = pj_getc(r);
      rem--;
      if (c < 0)
        return false;
      bits[i] = (uint8_t)c;
      total += c;
    }
    if (total > 256 || rem < total)
      return false;
    uint8_t vals[256];
    for (int i = 0; i < total; ++i) {
      int v = pj_getc(r);
      rem--;
      if (v < 0)
        return false;
      vals[i] = (uint8_t)v;
    }
    int tc = (tcth >> 4) & 0x0F;
    int th = tcth & 0x0F;
    if (tc == 0 && th < 4) {
      if (!pj_build_huff(&d->dc_huff[th], bits, vals, total))
        return false;
    } else if (tc == 1 && th < 4) {
      if (!pj_build_huff(&d->ac_huff[th], bits, vals, total))
        return false;
    }
  }
  return true;
}

static bool pj_parse_dqt(pj_decoder_t *d, int len) {
  pj_reader_t *r = &d->rd;
  int rem = len;
  while (rem > 0) {
    int pqt = pj_getc(r);
    rem--;
    if (pqt < 0)
      return false;
    int pq = (pqt >> 4) & 0x0F;
    int tq = pqt & 0x0F;
    if (pq > 1 || tq > 3)
      return false;
    int size = pq ? 2 : 1;
    if (rem < 64 * size)
      return false;
    for (int i = 0; i < 64; ++i) {
      int v;
      if (size == 2) {
        int a = pj_getc(r);
        int b = pj_getc(r);
        if (a < 0 || b < 0)
          return false;
        v = (a << 8) | b;
      } else {
        v = pj_getc(r);
        if (v < 0)
          return false;
      }
      d->qtbl[tq][i] = (uint16_t)v;
    }
    d->qtbl_valid[tq] = true;
    rem -= 64 * size;
  }
  return true;
}

static bool pj_parse_dri(pj_decoder_t *d, int len) {
  if (len < 2)
    return false;
  int ri = pj_read_u16(&d->rd);
  if (ri < 0)
    return false;
  d->restart_interval = ri;
  return pj_skip_bytes(&d->rd, len - 2);
}

static bool pj_parse_sof(pj_decoder_t *d, int len, int marker) {
  if ((marker != 0xC0 && marker != 0xC2) || d->have_frame)
    return false;
  d->baseline = (marker == 0xC0);
  pj_reader_t *r = &d->rd;
  if (len < 6)
    return false;
  int precision = pj_getc(r);
  int height = pj_read_u16(r);
  int width = pj_read_u16(r);
  int ncomp = pj_getc(r);
  if (precision != 8 || height <= 0 || width <= 0 || ncomp < 1 ||
      ncomp > PJ_MAX_COMPONENTS || (ncomp != 1 && ncomp != 3))
    return false;
  if (len < 6 + ncomp * 3)
    return false;
  if ((uint64_t)width * (uint64_t)height > PJ_MAX_PIXELS)
    return false;

  d->width = width;
  d->height = height;
  d->ncomp = ncomp;
  d->sampling_h = 1;
  d->sampling_v = 1;
  for (int i = 0; i < ncomp; ++i) {
    int id = pj_getc(r);
    int hv = pj_getc(r);
    int tq = pj_getc(r);
    if (id < 0 || hv < 0 || tq < 0)
      return false;
    int h = (hv >> 4) & 0x0F;
    int v = hv & 0x0F;
    if (h < 1 || h > 4 || v < 1 || v > 4 || tq > 3)
      return false;
    d->comp[i].id = id;
    d->comp[i].h = h;
    d->comp[i].v = v;
    d->comp[i].tq = tq;
    if (h > d->sampling_h)
      d->sampling_h = h;
    if (v > d->sampling_v)
      d->sampling_v = v;
  }
  if (!pj_skip_bytes(r, len - (6 + ncomp * 3)))
    return false;

  uint64_t mcu_cols =
      ((uint64_t)width + (uint64_t)d->sampling_h * 8u - 1u) /
      ((uint64_t)d->sampling_h * 8u);
  uint64_t mcu_rows =
      ((uint64_t)height + (uint64_t)d->sampling_v * 8u - 1u) /
      ((uint64_t)d->sampling_v * 8u);
  if (mcu_cols == 0 || mcu_rows == 0 || mcu_cols > 1000000u ||
      mcu_rows > 1000000u || mcu_cols * mcu_rows > 1000000u)
    return false;

  uint64_t total_blocks = 0;
  uint64_t max_comp_blocks = 0;
  for (int i = 0; i < ncomp; ++i) {
    pj_comp_t *c = &d->comp[i];
    /* Actual component blocks (non-interleaved scans / rendered image). */
    uint64_t bw =
        ((uint64_t)width * (uint64_t)c->h + (uint64_t)d->sampling_h * 8u - 1u) /
        ((uint64_t)d->sampling_h * 8u);
    uint64_t bh =
        ((uint64_t)height * (uint64_t)c->v + (uint64_t)d->sampling_v * 8u - 1u) /
        ((uint64_t)d->sampling_v * 8u);
    /* Interleaved MCU grids include padding up to complete MCUs. */
    uint64_t pad_bw = mcu_cols * (uint64_t)c->h;
    uint64_t pad_bh = mcu_rows * (uint64_t)c->v;
    if (bw == 0 || bh == 0 || bw > 1000000u || bh > 1000000u ||
        pad_bw > 1000000u || pad_bh > 1000000u ||
        pad_bw * pad_bh > 1000000u)
      return false;
    c->bw = (int)bw;
    c->bh = (int)bh;
    c->pad_bw = (int)pad_bw;
    c->pad_bh = (int)pad_bh;
    total_blocks += pad_bw * pad_bh;
    if (pad_bw * pad_bh > max_comp_blocks)
      max_comp_blocks = pad_bw * pad_bh;
  }

  uint64_t out_bytes = (uint64_t)d->max_w * (uint64_t)d->max_h * 2u;
  int m = 1;
  if (!d->baseline) {
    for (int cand = 4; cand >= 2; cand >>= 1) {
      uint64_t limit = (cand == 4) ? 50000u : 200000u;
      if (total_blocks > limit)
        continue;
      uint64_t k = (uint64_t)cand * (uint64_t)cand;
      uint64_t coeff_bytes = total_blocks * k * sizeof(int16_t);
      uint64_t largest_c = max_comp_blocks * k * sizeof(int16_t);
      uint64_t largest = largest_c > out_bytes ? largest_c : out_bytes;
      if (pj_memory_ok(coeff_bytes + out_bytes + PJ_MEM_RESERVE, largest)) {
        m = cand;
        break;
      }
    }
  }
  if (m == 1) {
    uint64_t coeff_bytes = total_blocks * sizeof(int16_t);
    uint64_t largest_c = max_comp_blocks * sizeof(int16_t);
    uint64_t largest = largest_c > out_bytes ? largest_c : out_bytes;
    if (!pj_memory_ok(coeff_bytes + out_bytes + PJ_MEM_RESERVE, largest))
      return false;
  }

  d->coeff_m = m;
  d->coeff_k = m * m;
  for (int i = 0; i < 64; ++i)
    d->zz_to_slot[i] = -1;
  for (int i = 0; i < 16; ++i)
    d->slot_to_zz[i] = 0;
  for (int zz = 0; zz < 64; ++zz) {
    int nat = pj_zigzag[zz];
    int r = nat / 8;
    int c = nat % 8;
    if (r < m && c < m) {
      int slot = r * m + c;
      d->zz_to_slot[zz] = slot;
      d->slot_to_zz[slot] = zz;
    }
  }

  for (int i = 0; i < ncomp; ++i) {
    pj_comp_t *c = &d->comp[i];
    size_t count = (size_t)c->pad_bw * (size_t)c->pad_bh *
                   (size_t)d->coeff_k;
    c->coeffs =
        (int16_t *)platform_malloc_prefer_psram(count * sizeof(int16_t));
    if (!c->coeffs)
      return false;
    memset(c->coeffs, 0, count * sizeof(int16_t));
  }
  d->have_frame = true;
  return true;
}

static bool pj_parse_sos(pj_decoder_t *d, int len, pj_scan_t *scan) {
  memset(scan, 0, sizeof(*scan));
  pj_reader_t *r = &d->rd;
  if (!d->have_frame || len < 1)
    return false;
  int rem = len;
  int ns = pj_getc(r);
  rem--;
  if (ns < 1 || ns > PJ_MAX_COMPONENTS || rem < 2 * ns + 3)
    return false;
  scan->ncomp = ns;
  for (int k = 0; k < ns; ++k) {
    int id = pj_getc(r);
    int sel = pj_getc(r);
    rem -= 2;
    if (id < 0 || sel < 0)
      return false;
    int ci = -1;
    for (int i = 0; i < d->ncomp; ++i) {
      if (d->comp[i].id == id) {
        ci = i;
        break;
      }
    }
    if (ci < 0)
      return false;
    scan->ci[k] = ci;
    scan->td[k] = (sel >> 4) & 0x0F;
    scan->ta[k] = sel & 0x0F;
  }
  int ss = pj_getc(r);
  int se = pj_getc(r);
  int ahal = pj_getc(r);
  rem -= 3;
  if (ss < 0 || se < 0 || ahal < 0)
    return false;
  scan->ss = ss;
  scan->se = se;
  scan->ah = (ahal >> 4) & 0x0F;
  scan->al = ahal & 0x0F;
  if (scan->ss > scan->se || scan->se > 63 || scan->ah > 13 ||
      scan->al > 13)
    return false;
  if (scan->ss == 0 && scan->se == 0 && scan->ah != 0 &&
      scan->al >= scan->ah)
    return false;
  return pj_skip_bytes(r, rem);
}

/* ---------------------------------------------------------------- scans */

static int pj_skip_entropy(pj_reader_t *r) {
  for (;;) {
    int c = pj_getc(r);
    if (c < 0)
      return -1;
    if (c != 0xFF)
      continue;
    int d;
    do {
      d = pj_getc(r);
    } while (d == 0xFF);
    if (d < 0)
      return -1;
    if (d == 0x00)
      continue; /* byte-stuffed 0xFF */
    if (d >= 0xD0 && d <= 0xD7)
      continue; /* restart marker inside scan */
    return d;
  }
}

static bool pj_consume_restart(pj_bits_t *bits, pj_reader_t *r) {
  pj_bits_align(bits);
  int m = pj_next_marker(r);
  if (m < 0xD0 || m > 0xD7)
    return false;
  pj_bits_align(bits);
  return true;
}

static bool pj_scan_total_mcus(const pj_decoder_t *d, const pj_scan_t *scan,
                               int *total, int *interleaved) {
  if (scan->ncomp == 1) {
    const pj_comp_t *c = &d->comp[scan->ci[0]];
    *interleaved = 0;
    *total = c->bw * c->bh;
    return *total > 0;
  }
  *interleaved = 1;
  uint64_t cols =
      ((uint64_t)d->width + (uint64_t)d->sampling_h * 8u - 1u) /
      ((uint64_t)d->sampling_h * 8u);
  uint64_t rows =
      ((uint64_t)d->height + (uint64_t)d->sampling_v * 8u - 1u) /
      ((uint64_t)d->sampling_v * 8u);
  uint64_t n = cols * rows;
  if (n == 0 || n > 1000000u)
    return false;
  *total = (int)n;
  return true;
}

static int pj_block_index(const pj_decoder_t *d, const pj_scan_t *scan,
                          int interleaved, int mcu_idx, int k, int bx, int by,
                          int cols) {
  const pj_comp_t *c = &d->comp[scan->ci[k]];
  if (!interleaved) {
    int x = mcu_idx % c->bw;
    int y = mcu_idx / c->bw;
    return y * c->pad_bw + x;
  }
  int mx = mcu_idx % cols;
  int my = mcu_idx / cols;
  return (my * c->v + by) * c->pad_bw + (mx * c->h + bx);
}

static bool pj_decode_dc_first(pj_decoder_t *d, const pj_scan_t *scan) {
  pj_bits_t bits;
  pj_bits_init(&bits, &d->rd);
  int total = 0;
  int interleaved = 0;
  if (!pj_scan_total_mcus(d, scan, &total, &interleaved))
    return false;
  int cols = 1;
  if (interleaved) {
    cols = (int)(((uint64_t)d->width + (uint64_t)d->sampling_h * 8u - 1u) /
                 ((uint64_t)d->sampling_h * 8u));
  }
  int pred[PJ_MAX_COMPONENTS] = {0};
  int ri = d->restart_interval;
  for (int s = 0; s < scan->ncomp; ++s) {
    if (scan->td[s] > 3 || !d->dc_huff[scan->td[s]].valid)
      return false;
  }

  for (int mcu = 0; mcu < total; ++mcu) {
    for (int k = 0; k < scan->ncomp; ++k) {
      int ci = scan->ci[k];
      pj_comp_t *c = &d->comp[ci];
      int nbx = interleaved ? c->h : 1;
      int nby = interleaved ? c->v : 1;
      for (int by = 0; by < nby; ++by) {
        for (int bx = 0; bx < nbx; ++bx) {
          int s = pj_decode_huff(&bits, &d->dc_huff[scan->td[k]]);
          if (s < 0 || s > 15)
            return false;
          int diff = 0;
          if (!pj_receive_extend(&bits, s, &diff))
            return false;
          int p = pred[ci] + diff;
          if (p > 32767)
            p = 32767;
          else if (p < -32768)
            p = -32768;
          pred[ci] = p;
          int32_t shifted = (int32_t)p * (int32_t)(1u << scan->al);
          if (shifted > 32767)
            shifted = 32767;
          else if (shifted < -32768)
            shifted = -32768;
          int idx = pj_block_index(d, scan, interleaved, mcu, k, bx, by, cols);
          c->coeffs[(size_t)idx * (size_t)d->coeff_k] = (int16_t)shifted;
        }
      }
    }
    if (ri > 0 && (mcu % ri) == ri - 1 && mcu + 1 < total) {
      if (!pj_consume_restart(&bits, &d->rd))
        return false;
      memset(pred, 0, sizeof(pred));
    }
  }
  pj_bits_align(&bits);
  return true;
}

static bool pj_decode_baseline_scan(pj_decoder_t *d, const pj_scan_t *scan) {
  if (scan->ss != 0 || scan->se != 63 || scan->ah != 0 || scan->al != 0)
    return false;
  int total = 0;
  int interleaved = 0;
  if (!pj_scan_total_mcus(d, scan, &total, &interleaved))
    return false;
  int cols = 1;
  if (interleaved) {
    cols = (int)(((uint64_t)d->width + (uint64_t)d->sampling_h * 8u - 1u) /
                 ((uint64_t)d->sampling_h * 8u));
  }
  for (int s = 0; s < scan->ncomp; ++s) {
    if (scan->td[s] > 3 || !d->dc_huff[scan->td[s]].valid)
      return false;
    if (scan->ta[s] > 3 || !d->ac_huff[scan->ta[s]].valid)
      return false;
  }

  pj_bits_t bits;
  pj_bits_init(&bits, &d->rd);
  int pred[PJ_MAX_COMPONENTS] = {0};
  int ri = d->restart_interval;

  for (int mcu = 0; mcu < total; ++mcu) {
    for (int k = 0; k < scan->ncomp; ++k) {
      int ci = scan->ci[k];
      pj_comp_t *c = &d->comp[ci];
      int nbx = interleaved ? c->h : 1;
      int nby = interleaved ? c->v : 1;
      for (int by = 0; by < nby; ++by) {
        for (int bx = 0; bx < nbx; ++bx) {
          int s = pj_decode_huff(&bits, &d->dc_huff[scan->td[k]]);
          if (s < 0 || s > 15)
            return false;
          int diff = 0;
          if (!pj_receive_extend(&bits, s, &diff))
            return false;
          int p = pred[ci] + diff;
          if (p > 32767)
            p = 32767;
          else if (p < -32768)
            p = -32768;
          pred[ci] = p;
          int idx = pj_block_index(d, scan, interleaved, mcu, k, bx, by, cols);
          c->coeffs[(size_t)idx * (size_t)d->coeff_k] = (int16_t)p;

          /* Skip the AC coefficients: only the DC term is needed for the
           * 1/8-resolution cover preview. */
          int ta = scan->ta[k];
          int zz = 1;
          while (zz <= 63) {
            int rs = pj_decode_huff(&bits, &d->ac_huff[ta]);
            if (rs < 0)
              return false;
            int r = rs >> 4;
            int sz = rs & 0x0F;
            if (sz == 0) {
              if (r == 15) {
                zz += 16;
                continue;
              }
              break; /* EOB */
            }
            zz += r;
            if (zz > 63)
              return false;
            if (pj_get_bits(&bits, sz) < 0)
              return false;
            zz++;
          }
        }
      }
    }
    if (ri > 0 && (mcu % ri) == ri - 1 && mcu + 1 < total) {
      if (!pj_consume_restart(&bits, &d->rd))
        return false;
      memset(pred, 0, sizeof(pred));
    }
  }
  pj_bits_align(&bits);
  return true;
}

static bool pj_decode_dc_refine(pj_decoder_t *d, const pj_scan_t *scan) {
  pj_bits_t bits;
  pj_bits_init(&bits, &d->rd);
  int total = 0;
  int interleaved = 0;
  if (!pj_scan_total_mcus(d, scan, &total, &interleaved))
    return false;
  int cols = 1;
  if (interleaved) {
    cols = (int)(((uint64_t)d->width + (uint64_t)d->sampling_h * 8u - 1u) /
                 ((uint64_t)d->sampling_h * 8u));
  }
  int ri = d->restart_interval;
  uint16_t mask = (uint16_t)(1u << scan->al);

  for (int mcu = 0; mcu < total; ++mcu) {
    for (int k = 0; k < scan->ncomp; ++k) {
      int ci = scan->ci[k];
      pj_comp_t *c = &d->comp[ci];
      int nbx = interleaved ? c->h : 1;
      int nby = interleaved ? c->v : 1;
      for (int by = 0; by < nby; ++by) {
        for (int bx = 0; bx < nbx; ++bx) {
          int bit = pj_get_bits(&bits, 1);
          if (bit < 0)
            return false;
          int idx = pj_block_index(d, scan, interleaved, mcu, k, bx, by, cols);
          int16_t *blk =
              &c->coeffs[(size_t)idx * (size_t)d->coeff_k];
          if (bit)
            blk[0] = (int16_t)((uint16_t)blk[0] | mask);
        }
      }
    }
    if (ri > 0 && (mcu % ri) == ri - 1 && mcu + 1 < total) {
      if (!pj_consume_restart(&bits, &d->rd))
        return false;
    }
  }
  pj_bits_align(&bits);
  return true;
}

static bool pj_scan_needs_ac(const pj_decoder_t *d, const pj_scan_t *scan) {
  if (d->coeff_k <= 1)
    return false;
  int ss = scan->ss;
  if (ss < 1)
    ss = 1;
  int se = scan->se;
  if (se > 63)
    se = 63;
  for (int k = ss; k <= se; ++k) {
    if (d->zz_to_slot[k] >= 0)
      return true;
  }
  return false;
}

static bool pj_decode_ac_first(pj_decoder_t *d, const pj_scan_t *scan) {
  if (scan->ncomp != 1)
    return false;
  int ci = scan->ci[0];
  int t = scan->ta[0];
  if (t < 0 || t > 3 || !d->ac_huff[t].valid)
    return false;
  pj_comp_t *c = &d->comp[ci];
  int total = c->bw * c->bh;
  if (total <= 0)
    return false;
  pj_bits_t bits;
  pj_bits_init(&bits, &d->rd);
  int ri = d->restart_interval;
  int eobrun = 0;

  for (int mcu = 0; mcu < total; ++mcu) {
    int x = mcu % c->bw;
    int y = mcu / c->bw;
    int idx = y * c->pad_bw + x;
    int16_t *blk = &c->coeffs[(size_t)idx * (size_t)d->coeff_k];

    if (eobrun > 0) {
      eobrun--;
    } else {
      int k = scan->ss;
      while (k <= scan->se) {
        int rs = pj_decode_huff(&bits, &d->ac_huff[t]);
        if (rs < 0)
          return false;
        int r = rs >> 4;
        int sz = rs & 0x0F;
        if (sz == 0) {
          if (r == 15) {
            k += 16; /* ZRL */
            continue;
          }
          int extra = 0;
          if (r > 0) {
            extra = pj_get_bits(&bits, r);
            if (extra < 0)
              return false;
          }
          eobrun = (1 << r) + extra - 1;
          break;
        }
        k += r;
        if (k > scan->se || k > 63)
          return false;
        int val = 0;
        if (!pj_receive_extend(&bits, sz, &val))
          return false;
        int slot = (k >= 1) ? d->zz_to_slot[k] : -1;
        if (slot >= 0) {
          int32_t v = val * (int32_t)(1u << scan->al);
          if (v > 32767)
            v = 32767;
          else if (v < -32768)
            v = -32768;
          blk[slot] = (int16_t)v;
        }
        k++;
      }
    }

    if (ri > 0 && (mcu % ri) == ri - 1 && mcu + 1 < total) {
      if (!pj_consume_restart(&bits, &d->rd))
        return false;
      eobrun = 0;
    }
  }
  pj_bits_align(&bits);
  return true;
}

/* ---------------------------------------------------------------- output */

static uint16_t pj_rgb565(int r, int g, int b) {
  if (r < 0)
    r = 0;
  else if (r > 255)
    r = 255;
  if (g < 0)
    g = 0;
  else if (g > 255)
    g = 255;
  if (b < 0)
    b = 0;
  else if (b > 255)
    b = 255;
  return (uint16_t)(((uint16_t)(r & 0xF8) << 8) |
                    ((uint16_t)(g & 0xFC) << 3) | (uint16_t)(b >> 3));
}

static const float pj_basis8[8][4] = {
    {0.70710678f, 0.98078528f, 0.92387953f, 0.83146961f},
    {0.70710678f, 0.83146961f, 0.38268343f, -0.19509032f},
    {0.70710678f, 0.55557023f, -0.38268343f, -0.98078528f},
    {0.70710678f, 0.19509032f, -0.92387953f, -0.55557023f},
    {0.70710678f, -0.19509032f, -0.92387953f, 0.55557023f},
    {0.70710678f, -0.55557023f, -0.38268343f, 0.98078528f},
    {0.70710678f, -0.83146961f, 0.38268343f, 0.19509032f},
    {0.70710678f, -0.98078528f, 0.92387953f, -0.83146961f},
};

static float pj_eval_at(const pj_decoder_t *d, int ci, int px, int py, int m) {
  const pj_comp_t *c = &d->comp[ci];
  int cx = (int)(((int64_t)px * (int64_t)c->h) /
                 (int64_t)d->sampling_h);
  int cy = (int)(((int64_t)py * (int64_t)c->v) /
                 (int64_t)d->sampling_v);
  if (cx < 0)
    cx = 0;
  else if (cx >= c->bw * 8)
    cx = c->bw * 8 - 1;
  if (cy < 0)
    cy = 0;
  else if (cy >= c->bh * 8)
    cy = c->bh * 8 - 1;
  int bx = cx >> 3;
  int sx = cx & 7;
  int by = cy >> 3;
  int sy = cy & 7;
  if (bx >= c->bw)
    bx = c->bw - 1;
  if (by >= c->bh)
    by = c->bh - 1;
  int idx = by * c->pad_bw + bx;
  const int16_t *blk =
      &c->coeffs[(size_t)idx * (size_t)d->coeff_k];
  const uint16_t *qt = d->qtbl[c->tq];

  float sum = 0.0f;
  for (int v = 0; v < m; ++v) {
    float row = 0.0f;
    for (int u = 0; u < m; ++u) {
      int slot = v * m + u;
      int zz = d->slot_to_zz[slot];
      float f = (float)blk[slot] * (float)qt[zz];
      row += pj_basis8[sx][u] * f;
    }
    sum += pj_basis8[sy][v] * row;
  }
  return sum * 0.25f + 128.0f;
}

static int pj_ss_point(int start_q8, int end_q8, int n, int i) {
  int pos = start_q8 + ((end_q8 - start_q8) * (2 * i + 1)) / (2 * n);
  return pos >> 8;
}

static float pj_eval_area(const pj_decoder_t *d, int ci, int x0, int x1,
                          int y0, int y1, int n, int m, int orig_w,
                          int orig_h) {
  float acc = 0.0f;
  int count = n * n;
  for (int iy = 0; iy < n; ++iy) {
    int py = pj_ss_point(y0, y1, n, iy);
    if (py < 0)
      py = 0;
    else if (py >= orig_h)
      py = orig_h - 1;
    for (int ix = 0; ix < n; ++ix) {
      int px = pj_ss_point(x0, x1, n, ix);
      if (px < 0)
        px = 0;
      else if (px >= orig_w)
        px = orig_w - 1;
      acc += pj_eval_at(d, ci, px, py, m);
    }
  }
  return acc / (float)count;
}

static void pj_fit_dimensions(int32_t src_w, int32_t src_h, int32_t max_w,
                              int32_t max_h, int32_t *dst_w, int32_t *dst_h) {
  int32_t w = src_w;
  int32_t h = src_h;
  if (src_w > max_w || src_h > max_h) {
    if ((int64_t)src_w * (int64_t)max_h >=
        (int64_t)src_h * (int64_t)max_w) {
      w = max_w;
      h = (int32_t)(((int64_t)src_h * (int64_t)max_w + src_w / 2) / src_w);
    } else {
      h = max_h;
      w = (int32_t)(((int64_t)src_w * (int64_t)max_h + src_h / 2) / src_h);
    }
  }
  if (w < 1)
    w = 1;
  if (h < 1)
    h = 1;
  if (w > max_w)
    w = max_w;
  if (h > max_h)
    h = max_h;
  *dst_w = w;
  *dst_h = h;
}

static bool pj_render_image(const pj_decoder_t *d, uint16_t **out_pixels,
                            int32_t *out_w, int32_t *out_h) {
  for (int i = 0; i < d->ncomp; ++i) {
    if (d->comp[i].tq < 0 || d->comp[i].tq > 3 ||
        !d->qtbl_valid[d->comp[i].tq])
      return false;
  }
  int m = d->coeff_m;
  if (m != 1 && m != 2 && m != 4)
    return false;
  int32_t src_w = d->width;
  int32_t src_h = d->height;
  int32_t dst_w = 0;
  int32_t dst_h = 0;
  pj_fit_dimensions(src_w, src_h, d->max_w, d->max_h, &dst_w, &dst_h);
  size_t count = (size_t)dst_w * (size_t)dst_h;
  uint16_t *dst =
      (uint16_t *)platform_malloc_prefer_psram(count * sizeof(uint16_t));
  if (!dst)
    return false;

  for (int32_t dy = 0; dy < dst_h; ++dy) {
    int32_t y0 = (int32_t)(((int64_t)dy * (int64_t)src_h * 256) / dst_h);
    int32_t y1 = (int32_t)(((int64_t)(dy + 1) * (int64_t)src_h * 256) / dst_h);
    uint16_t *drow = dst + (size_t)dy * (size_t)dst_w;
    for (int32_t dx = 0; dx < dst_w; ++dx) {
      int32_t x0 = (int32_t)(((int64_t)dx * (int64_t)src_w * 256) / dst_w);
      int32_t x1 = (int32_t)(((int64_t)(dx + 1) * (int64_t)src_w * 256) / dst_w);
      int yv = (int)(pj_eval_area(d, 0, x0, x1, y0, y1, 3, m, src_w, src_h) +
                     0.5f);
      if (d->ncomp >= 3) {
        int cbv = (int)(pj_eval_area(d, 1, x0, x1, y0, y1, 2, m, src_w, src_h) +
                        0.5f) - 128;
        int crv = (int)(pj_eval_area(d, 2, x0, x1, y0, y1, 2, m, src_w, src_h) +
                        0.5f) - 128;
        int r = yv + (int)((91881 * (int64_t)crv) / 65536);
        int g = yv - (int)((22554 * (int64_t)cbv + 46802 * (int64_t)crv) / 65536);
        int b = yv + (int)((116130 * (int64_t)cbv) / 65536);
        drow[dx] = pj_rgb565(r, g, b);
      } else {
        drow[dx] = pj_rgb565(yv, yv, yv);
      }
    }
  }
  *out_pixels = dst;
  *out_w = dst_w;
  *out_h = dst_h;
  return true;
}

static void pj_free_comps(pj_decoder_t *d) {
  if (!d)
    return;
  for (int i = 0; i < PJ_MAX_COMPONENTS; ++i) {
    platform_free(d->comp[i].coeffs);
    d->comp[i].coeffs = NULL;
  }
}

static bool pj_decode_ext(FILE *file, const uint8_t *mem, size_t mem_len,
                          int32_t max_w, int32_t max_h, uint16_t **out_pixels,
                          int32_t *out_w, int32_t *out_h, int32_t *out_src_w,
                          int32_t *out_src_h) {
  if (out_pixels)
    *out_pixels = NULL;
  if (out_w)
    *out_w = 0;
  if (out_h)
    *out_h = 0;
  if (out_src_w)
    *out_src_w = 0;
  if (out_src_h)
    *out_src_h = 0;
  if ((!file && !mem) || !out_pixels || max_w <= 0 || max_h <= 0)
    return false;
  if (file && fseek(file, 0, SEEK_SET) != 0)
    return false;

  pj_decoder_t *d = (pj_decoder_t *)platform_malloc(sizeof(pj_decoder_t));
  if (!d)
    return false;
  memset(d, 0, sizeof(*d));
  d->rd.file = file;
  d->rd.mem = mem;
  d->rd.mem_len = mem_len;
  d->max_w = max_w;
  d->max_h = max_h;

  int pending_marker = -1;
  bool ok = false;
  int marker = pj_next_marker(&d->rd);
  if (marker != 0xD8)
    goto cleanup;

  for (;;) {
    if (pending_marker >= 0) {
      marker = pending_marker;
      pending_marker = -1;
    } else {
      marker = pj_next_marker(&d->rd);
    }
    if (marker < 0) {
      if (d->dc_complete)
        break;
      goto cleanup;
    }
    if (marker == 0xD9)
      break;
    if ((marker >= 0xD0 && marker <= 0xD7) || marker == 0x01)
      continue;

    if (marker == 0xC0 || marker == 0xC2) {
      int len = pj_read_u16(&d->rd);
      if (len < 2 || !pj_parse_sof(d, len - 2, marker))
        goto cleanup;
      continue;
    }
    if (marker == 0xC4) {
      int len = pj_read_u16(&d->rd);
      if (len < 2 || !pj_parse_dht(d, len - 2))
        goto cleanup;
      continue;
    }
    if (marker == 0xDB) {
      int len = pj_read_u16(&d->rd);
      if (len < 2 || !pj_parse_dqt(d, len - 2))
        goto cleanup;
      continue;
    }
    if (marker == 0xDD) {
      int len = pj_read_u16(&d->rd);
      if (len < 2 || !pj_parse_dri(d, len - 2))
        goto cleanup;
      continue;
    }
    if (marker == 0xDA) {
      int len = pj_read_u16(&d->rd);
      pj_scan_t scan;
      if (len < 2 || !pj_parse_sos(d, len - 2, &scan))
        goto cleanup;
      if (d->baseline) {
        if (!pj_decode_baseline_scan(d, &scan))
          goto cleanup;
        d->dc_complete = true;
        break;
      } else if (scan.ss == 0 && scan.se == 0) {
        if (scan.ah == 0) {
          if (!pj_decode_dc_first(d, &scan))
            goto cleanup;
        } else {
          if (!pj_decode_dc_refine(d, &scan))
            goto cleanup;
        }
        if (scan.al == 0) {
          for (int k = 0; k < scan.ncomp; ++k)
            d->dc_done[scan.ci[k]] = true;
          bool all_done = true;
          for (int i = 0; i < d->ncomp; ++i) {
            if (!d->dc_done[i]) {
              all_done = false;
              break;
            }
          }
          if (all_done) {
            d->dc_complete = true;
            if (d->coeff_m == 1)
              break;
          }
        }
      } else if (scan.ah == 0 && scan.ss >= 1 &&
                 scan.ncomp == 1 && pj_scan_needs_ac(d, &scan)) {
        if (!pj_decode_ac_first(d, &scan))
          goto cleanup;
      } else {
        /* AC scan not needed (or refinement scan): skip entropy bytes. */
        int m = pj_skip_entropy(&d->rd);
        if (m < 0)
          goto cleanup;
        pending_marker = m;
      }
      continue;
    }

    /* Unknown / APP / COM / other segment with a length field. */
    if (marker == 0xC1 || (marker >= 0xC3 && marker <= 0xCF)) {
      goto cleanup;
    }
    int len = pj_read_u16(&d->rd);
    if (len < 2 || !pj_skip_bytes(&d->rd, len - 2))
      goto cleanup;
  }

  if (!d->dc_complete || !d->have_frame)
    goto cleanup;

  if (pj_render_image(d, out_pixels, out_w, out_h)) {
    if (out_src_w)
      *out_src_w = d->width;
    if (out_src_h)
      *out_src_h = d->height;
    ok = true;
  }

cleanup:
  pj_free_comps(d);
  platform_free(d);
  return ok;
}

bool preview_jpeg_progressive_decode(FILE *file, int32_t max_w, int32_t max_h,
                                     uint16_t **out_pixels, int32_t *out_w,
                                     int32_t *out_h, int32_t *out_src_w,
                                     int32_t *out_src_h) {
  return pj_decode_ext(file, NULL, 0, max_w, max_h, out_pixels, out_w, out_h,
                       out_src_w, out_src_h);
}

bool preview_jpeg_progressive_decode_mem(const uint8_t *data, size_t size,
                                         int32_t max_w, int32_t max_h,
                                         uint16_t **out_pixels, int32_t *out_w,
                                         int32_t *out_h, int32_t *out_src_w,
                                         int32_t *out_src_h) {
  return pj_decode_ext(NULL, data, size, max_w, max_h, out_pixels, out_w, out_h,
                       out_src_w, out_src_h);
}
