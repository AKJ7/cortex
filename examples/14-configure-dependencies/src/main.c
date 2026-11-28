#include <wordcount.h>

#include <stdio.h>

static const char *const kText = "the cat saw the dog, and the dog saw the cat";

int main(int argc, char **argv) {
    const char *word = argc > 1 ? argv[1] : "cat";
    printf("\"%s\" occurs %d times\n", word, wordcount_count(kText, word));
    return 0;
}
