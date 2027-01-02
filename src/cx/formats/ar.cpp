/**
 * @file ar.cpp
 *
 * @copyright Copyright (C) 2027 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The symbol index of static libraries.
 */
#include "cx/formats/ar.hpp"

#include <charconv>
#include <cstddef>
#include <optional>
#include <system_error>

namespace cx::ar {
namespace {

constexpr std::string_view kMagic = "!<arch>\n";
constexpr std::string_view kThinMagic = "!<thin>\n";
constexpr std::size_t kHeader = 60; // name 16, date 12, uid 6, gid 6, mode 8, size 10, end 2

std::string_view trim_end(std::string_view text) {
    while (!text.empty() && (text.back() == ' ' || text.back() == '\0')) {
        text.remove_suffix(1);
    }
    return text;
}

std::optional<std::size_t> decimal(std::string_view text) {
    text = trim_end(text);
    std::size_t out = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
    return ec == std::errc{} && !text.empty() && end == text.data() + text.size() ? std::optional{out} : std::nullopt;
}

/// The integer of `width` bytes at `at`, nullopt past the end.
std::optional<std::uint64_t> integer(std::string_view bytes, std::uint64_t at, std::size_t width, bool big_endian) {
    if (at > bytes.size() || bytes.size() - at < width) {
        return std::nullopt;
    }
    std::uint64_t out = 0;
    for (std::size_t i = 0; i < width; ++i) {
        const auto byte =
            static_cast<unsigned char>(bytes[static_cast<std::size_t>(at) + (big_endian ? i : width - 1 - i)]);
        out = (out << 8U) | byte;
    }
    return out;
}

/// The text up to the next NUL at `at`, nullopt when there is none.
std::optional<std::string_view> text_at(std::string_view bytes, std::uint64_t at) {
    if (at >= bytes.size()) {
        return std::nullopt;
    }
    const auto start = static_cast<std::size_t>(at);
    const auto end = bytes.find('\0', start);
    return end == std::string_view::npos ? std::nullopt : std::optional{bytes.substr(start, end - start)};
}

std::unexpected<Error> damaged() { return fail("the library's symbol index is damaged"); }

/// A count, that many offsets, and that many names, all big-endian.
Result<std::vector<Symbol>> gnu(std::string_view index, std::size_t width) {
    const auto count = integer(index, 0, width, true);
    if (!count || *count > index.size() / width) {
        return damaged();
    }
    std::vector<Symbol> out;
    auto name_at = width * (*count + 1);
    for (std::uint64_t i = 0; i < *count; ++i) {
        const auto member = integer(index, width * (i + 1), width, true);
        const auto name = text_at(index, name_at);
        if (!member || !name) {
            return damaged();
        }
        out.push_back({.name = std::string{*name}, .member = *member});
        name_at += name->size() + 1;
    }
    return out;
}

/// The size of the (name, member) pairs, the pairs, the size of the names, and the names, little-endian.
Result<std::vector<Symbol>> bsd(std::string_view index, std::size_t width) {
    const auto size = integer(index, 0, width, false);
    if (!size || *size > index.size() || *size % (2 * width) != 0) {
        return damaged();
    }
    if (*size + 2 * width > index.size()) {
        return damaged();
    }
    const auto names = index.substr(static_cast<std::size_t>(*size) + 2 * width);
    std::vector<Symbol> out;
    std::size_t total = 0; // names may overlap, so a damaged index could ask for far more than it holds
    for (std::uint64_t at = width; at < width + *size; at += 2 * width) {
        const auto name_at = integer(index, at, width, false);
        const auto member = integer(index, at + width, width, false);
        const auto name = name_at ? text_at(names, *name_at) : std::nullopt;
        if (!member || !name || (total += name->size()) > 4 * index.size()) {
            return damaged();
        }
        out.push_back({.name = std::string{*name}, .member = *member});
    }
    return out;
}

} // namespace

Result<std::vector<Symbol>> symbols(std::string_view bytes) {
    if (!bytes.starts_with(kMagic) && !bytes.starts_with(kThinMagic)) {
        return fail("not a static library");
    }
    bytes.remove_prefix(kMagic.size());
    if (bytes.empty()) {
        return std::vector<Symbol>{};
    }
    const auto size = bytes.size() < kHeader ? std::nullopt : decimal(bytes.substr(48, 10));
    if (!size || *size > bytes.size() - kHeader) {
        // A thin library's members are elsewhere, but its index isn't: a member first means it has none.
        return bytes.size() >= kHeader && size ? Result<std::vector<Symbol>>{std::vector<Symbol>{}} : damaged();
    }
    auto name = trim_end(bytes.substr(0, 16));
    auto index = bytes.substr(kHeader, *size);
    constexpr std::string_view kLongName = "#1/"; // BSD: the name is the start of the data
    if (name.starts_with(kLongName)) {
        const auto length = decimal(name.substr(kLongName.size()));
        if (!length || *length > index.size()) {
            return damaged();
        }
        name = trim_end(index.substr(0, *length));
        index.remove_prefix(*length);
    }
    if (name == "/") {
        return gnu(index, 4);
    }
    if (name == "/SYM64/") {
        return gnu(index, 8);
    }
    if (name == "__.SYMDEF" || name == "__.SYMDEF SORTED") {
        return bsd(index, 4);
    }
    if (name == "__.SYMDEF_64" || name == "__.SYMDEF_64 SORTED") {
        return bsd(index, 8);
    }
    return std::vector<Symbol>{};
}

} // namespace cx::ar
