#ifndef WORDCOUNT_H
#define WORDCOUNT_H

#ifdef __cplusplus
extern "C" {
#endif

/* How often `word` occurs in `text` as a whole word (letters only, case-sensitive). */
int wordcount_count(const char *text, const char *word);

#ifdef __cplusplus
}
#endif

#endif
