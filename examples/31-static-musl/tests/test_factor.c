#include <factor/factor.h>

#include <stdio.h>
#include <stdlib.h>

int main(void) {
    unsigned long long primes[8];
    if (factor_primes(360, primes, 8) != 6 || primes[0] != 2 || primes[5] != 5) {
        fprintf(stderr, "360 = 2 * 2 * 2 * 3 * 3 * 5\n");
        return EXIT_FAILURE;
    }
    if (factor_primes(97, primes, 8) != 1 || primes[0] != 97) {
        fprintf(stderr, "97 is prime\n");
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
