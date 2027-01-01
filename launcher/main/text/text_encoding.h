#ifndef TEXT_ENCODING_H
#define TEXT_ENCODING_H

#include <stddef.h>
#include <stdint.h>

#define TEXT_ENCODING_DETECT_SAMPLE 4096

typedef enum {
  TEXT_ENCODING_UTF8 = 0,
  TEXT_ENCODING_GB2312,
} text_encoding_t;

/** Detect UTF-8 (including a UTF-8 BOM) or GB2312 from a byte sample. */
text_encoding_t text_encoding_detect(const uint8_t *sample, size_t sample_len,
                                     size_t *out_bom_skip);

/** Return a printable name for a detected encoding. */
const char *text_encoding_name(text_encoding_t encoding);

/**
 * Decode a byte buffer to NUL-terminated UTF-8.
 *
 * dst_capacity includes space for the terminating NUL. Invalid UTF-8 and
 * invalid GB2312 bytes are replaced with '?'; valid but unmapped GB2312 pairs
 * become U+FFFD. Carriage returns are normalized to line feeds, matching the
 * text preview reader.
 *
 * Returns the number of UTF-8 bytes written, excluding the NUL terminator.
 */
size_t text_encoding_decode_to_utf8(text_encoding_t encoding,
                                    const uint8_t *src, size_t src_len,
                                    char *dst, size_t dst_capacity);

/** Map a UTF-8 byte length back to the corresponding source byte offset. */
size_t text_encoding_raw_offset_for_utf8_len(text_encoding_t encoding,
                                             const uint8_t *src,
                                             size_t src_len,
                                             size_t utf8_len);

#endif /* TEXT_ENCODING_H */
