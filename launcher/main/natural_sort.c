#include "natural_sort.h"

#include <stdbool.h>
#include <string.h>

static unsigned char ascii_lower(unsigned char c) {
  if (c >= 'A' && c <= 'Z')
    return (unsigned char)(c + ('a' - 'A'));
  return c;
}

static bool is_ascii_digit(unsigned char c) {
  return c >= '0' && c <= '9';
}

int natural_name_compare(const char *a, const char *b) {
  const unsigned char *pa = (const unsigned char *)(a ? a : "");
  const unsigned char *pb = (const unsigned char *)(b ? b : "");

  while (*pa && *pb) {
    if (is_ascii_digit(*pa) && is_ascii_digit(*pb)) {
      const unsigned char *run_a = pa;
      const unsigned char *run_b = pb;
      while (is_ascii_digit(*run_a)) run_a++;
      while (is_ascii_digit(*run_b)) run_b++;

      const unsigned char *significant_a = pa;
      const unsigned char *significant_b = pb;
      while (significant_a < run_a && *significant_a == '0') significant_a++;
      while (significant_b < run_b && *significant_b == '0') significant_b++;

      size_t digits_a = (size_t)(run_a - significant_a);
      size_t digits_b = (size_t)(run_b - significant_b);
      if (digits_a != digits_b)
        return digits_a < digits_b ? -1 : 1;
      int digits_cmp = digits_a ? memcmp(significant_a, significant_b, digits_a) : 0;
      if (digits_cmp != 0)
        return digits_cmp < 0 ? -1 : 1;

      size_t zeros_a = (size_t)(significant_a - pa);
      size_t zeros_b = (size_t)(significant_b - pb);
      if (zeros_a != zeros_b)
        return zeros_a < zeros_b ? -1 : 1;
      pa = run_a;
      pb = run_b;
      continue;
    }

    unsigned char lower_a = ascii_lower(*pa);
    unsigned char lower_b = ascii_lower(*pb);
    if (lower_a != lower_b)
      return lower_a < lower_b ? -1 : 1;
    pa++;
    pb++;
  }

  if (*pa || *pb)
    return *pa ? 1 : -1;
  /* Stable deterministic tiebreaker for names differing only by case. */
  int result = strcmp(a ? a : "", b ? b : "");
  return result < 0 ? -1 : result > 0 ? 1 : 0;
}
