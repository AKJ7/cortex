#include <factor/factor.h>

#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: factor <number>\n");
        return EXIT_FAILURE;
    }
    const unsigned long long n = strtoull(argv[1], NULL, 10);
    if (n < 2) {
        fprintf(stderr, "factor: give a number of at least 2\n");
        return EXIT_FAILURE;
    }
    unsigned long long primes[64];
    const size_t count = factor_primes(n, primes, 64);
    printf("%llu =", n);
    for (size_t i = 0; i < count; ++i) {
        printf("%s %llu", i == 0 ? "" : " *", primes[i]);
    }
    printf("\n");
    return EXIT_SUCCESS;
}
