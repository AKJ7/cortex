#include "wordcount.h"

#include <ctype.h>
#include <string.h>

int wordcount_count(const char *text, const char *word) {
    const size_t length = strlen(word);
    int count = 0;
    const char *p = text;
    while (*p != '\0') {
        while (*p != '\0' && !isalpha((unsigned char)*p)) {
            ++p;
        }
        const char *start = p;
        while (*p != '\0' && isalpha((unsigned char)*p)) {
            ++p;
        }
        if ((size_t)(p - start) == length && length > 0 && strncmp(start, word, length) == 0) {
            ++count;
        }
    }
    return count;
}
