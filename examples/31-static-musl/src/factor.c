#include <factor/factor.h>

size_t factor_primes(unsigned long long n, unsigned long long *out, size_t capacity) {
    size_t count = 0;
    for (unsigned long long p = 2; p * p <= n && count < capacity; ++p) {
        while (n % p == 0 && count < capacity) {
            out[count++] = p;
            n /= p;
        }
    }
    if (n > 1 && count < capacity) {
        out[count++] = n;
    }
    return count;
}
