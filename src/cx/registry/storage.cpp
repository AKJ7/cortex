/**
 * @file storage.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief A registry's files in a local directory.
 */
#include "cx/registry/storage.hpp"

#include "cx/support/fs.hpp"

#include <algorithm>
#include <system_error>

namespace cx::registry {

Result<std::optional<std::string>> LocalStorage::read(const std::string& key) const {
    if (!fs::is_regular_file(root_ / key)) {
        return std::optional<std::string>{};
    }
    return fs::read_file(root_ / key).transform([](std::string text) { return std::optional{std::move(text)}; });
}

Result<void> LocalStorage::write(const std::string& key, std::string_view bytes) {
    return fs::write_file(root_ / key, bytes);
}

Result<std::optional<std::uint64_t>> LocalStorage::size(const std::string& key) const {
    std::error_code ec;
    const auto bytes = std::filesystem::file_size(root_ / key, ec);
    if (!ec) {
        return bytes;
    }
    if (ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory) {
        return std::nullopt;
    }
    return fail("could not look at `{}`: {}", (root_ / key).string(), ec.message());
}

Result<std::vector<std::string>> LocalStorage::list() const {
    std::vector<std::string> out;
    std::error_code ec;
    std::filesystem::recursive_directory_iterator it{root_, ec};
    for (; !ec && it != std::filesystem::recursive_directory_iterator{}; it.increment(ec)) {
        if (it->is_directory(ec)) {
            if (it->path().filename().string().starts_with('.')) {
                it.disable_recursion_pending();
            }
            continue;
        }
        out.push_back(it->path().lexically_relative(root_).generic_string());
    }
    if (ec) {
        return fail("could not list `{}`: {}", root_.string(), ec.message());
    }
    std::ranges::sort(out);
    return out;
}

} // namespace cx::registry
