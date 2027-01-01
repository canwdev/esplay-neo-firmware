#ifndef NATURAL_SORT_H
#define NATURAL_SORT_H

#ifdef __cplusplus
extern "C" {
#endif

/** Case-insensitive natural comparison for UTF-8 filenames and ASCII digits. */
int natural_name_compare(const char *a, const char *b);

#ifdef __cplusplus
}
#endif

#endif /* NATURAL_SORT_H */
