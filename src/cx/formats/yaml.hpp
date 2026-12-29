/**
 * @file yaml.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief A reader for the YAML that package recipes use (Conan's `config.yml` and `conandata.yml`).
 *
 * Block mappings and sequences, plain, quoted and block (`|`, `>`) scalars, comments, and flow
 * sequences and mappings on one line. Anchors, aliases, tags and several documents are errors, never
 * misread. Every scalar stays text: YAML would turn the version `1.10` into the number 1.1.
 */
#pragma once

#include "cx/formats/json.hpp"
#include "cx/support/error.hpp"

#include <string_view>

namespace cx::yaml {

/**
 * @brief Parses a YAML document.
 *
 * @param text The document
 * @return Its value, made of strings, arrays, objects and null (an empty value or `~`), or an error
 *         naming the line
 */
Result<json::Value> parse(std::string_view text);

} // namespace cx::yaml
