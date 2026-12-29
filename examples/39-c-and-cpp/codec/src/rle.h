#ifndef CODEC_RLE_H
#define CODEC_RLE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The length of the run of equal characters that `text` starts with. */
size_t rle_run(const char *text, size_t length);

/* Reads "<count><character>" and returns how many characters it takes, or 0 if there is none. */
size_t rle_read(const char *text, size_t length, size_t *count, char *character);

#ifdef __cplusplus
}
#endif

#endif
