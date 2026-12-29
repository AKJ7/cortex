/**
 * @file zip.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Fuzzes unpacking zip archives: nothing may be written outside the destination.
 */
#include "targets.hpp"

CX_FUZZ_TARGET(zip)
