/**
 * @file ar.hpp
 *
 * @copyright Copyright (C) 2027 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Reading the symbol index of a static library (`ar` archives: `.a`, and `.lib` on Windows).
 *
 * The index is what a linker searches: which member defines which symbol. Every format cx can meet is
 * read: System V and GNU (also thin archives), BSD and Apple, and the first index of Windows' libraries,
 * which has the GNU form.
 */
#pragma once

#include "cx/support/error.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace cx::ar {

/** @brief A symbol that a member of the library defines. */
struct Symbol {
    /** As the linker knows it, mangled. */
    std::string name;
    /** Which member: where its header is in the file. */
    std::uint64_t member = 0;

    friend bool operator==(const Symbol&, const Symbol&) = default;
};

/**
 * @brief Reads a static library's symbol index.
 *
 * @param bytes The library
 * @return The symbols in the index's order, none for a library without an index, or an error for anything
 *         that isn't a static library or is damaged
 */
Result<std::vector<Symbol>> symbols(std::string_view bytes);

} // namespace cx::ar
