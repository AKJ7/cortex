#include "rle.h"

/* As C code did before <stdbool.h>. An error in C23. */
typedef enum { false, true } bool;

static bool is_digit(char c) {
    return c >= '0' && c <= '9' ? true : false;
}

size_t rle_run(const char *text, size_t length) {
    size_t run = 0;
    while (run < length && text[run] == text[0]) {
        ++run;
    }
    return run;
}

size_t rle_read(const char *text, size_t length, size_t *count, char *character) {
    size_t used = 0;
    *count = 0;
    /* At most six digits, so a few bytes never ask for gigabytes. */
    while (used < length && used < 6 && is_digit(text[used])) {
        *count = *count * 10 + (size_t)(text[used] - '0');
        ++used;
    }
    if (*count == 0 || used == length || is_digit(text[used])) {
        return 0;
    }
    *character = text[used];
    return used + 1;
}
