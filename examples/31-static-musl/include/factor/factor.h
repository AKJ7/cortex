#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Writes the prime factors of `n` (at least 2) to `out`, smallest first; returns how many there are.
size_t factor_primes(unsigned long long n, unsigned long long *out, size_t capacity);

#ifdef __cplusplus
}
#endif
