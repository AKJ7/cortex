/**
 * @file fs.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Non-throwing filesystem helpers, globs and FNV-1a hashing.
 */
#include "cx/support/fs.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <fstream>
#include <sstream>
#include <system_error>
#include <thread>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace cx::fs {
namespace {

std::unexpected<Error> fs_error(std::string_view action, const path& p, const std::error_code& ec) {
    return fail("could not {} `{}`: {}", action, p.string(), ec.message());
}

/// A suffix no other process or thread uses now: two that write the same file (in the shared cache)
/// must not rename each other's half-written one.
std::string temporary_suffix() {
    static std::atomic<unsigned> count{0};
#ifdef _WIN32
    const auto pid = ::_getpid();
#else
    const auto pid = ::getpid();
#endif
    return std::format(".cx-tmp-{}-{}", pid, count++);
}

/// std::filesystem::rename, which on Windows fails for a moment while another process or thread
/// has the destination open (another writer, a virus scanner): tried again for about a second.
void replace_file(const path& from, const path& to, std::error_code& ec) {
    std::filesystem::rename(from, to, ec);
#ifdef _WIN32
    // ERROR_ACCESS_DENIED, ERROR_SHARING_VIOLATION, ERROR_LOCK_VIOLATION
    const auto busy = [&] { return ec.value() == 5 || ec.value() == 32 || ec.value() == 33; };
    for (int wait = 1; ec && busy() && wait <= 512; wait *= 2) {
        std::this_thread::sleep_for(std::chrono::milliseconds{wait});
        std::filesystem::rename(from, to, ec);
    }
#endif
}

} // namespace

Result<std::string> read_file(const path& file) {
    std::ifstream in{file, std::ios::binary};
    if (!in) {
        return fail("could not read `{}`", file.string());
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    if (in.bad()) {
        return fail("could not read `{}`", file.string());
    }
    return std::move(buffer).str();
}

Result<void> write_file(const path& file, std::string_view content) {
    const auto prepare = file.has_parent_path() ? fs::create_directories(file.parent_path()) : Result<void>{};
    return prepare.and_then([&]() -> Result<void> {
        auto tmp = file;
        tmp += temporary_suffix();
        {
            std::ofstream out{tmp, std::ios::binary | std::ios::trunc};
            out.write(content.data(), static_cast<std::streamsize>(content.size()));
            if (!out) {
                out.close();
                std::error_code ignored;
                std::filesystem::remove(tmp, ignored);
                return fail("could not write `{}`", file.string());
            }
        }
        std::error_code ec;
        replace_file(tmp, file, ec);
        if (ec) {
            std::error_code ignored;
            std::filesystem::remove(tmp, ignored);
            return fs_error("write", file, ec);
        }
        return {};
    });
}

Result<void> append_file(const path& file, std::string_view content) {
    const auto prepare = file.has_parent_path() ? fs::create_directories(file.parent_path()) : Result<void>{};
    return prepare.and_then([&]() -> Result<void> {
        std::ofstream out{file, std::ios::binary | std::ios::app};
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!out) {
            return fail("could not append to `{}`", file.string());
        }
        return {};
    });
}

Result<bool> write_if_changed(const path& file, std::string_view content) {
    if (fs::exists(file)) {
        auto current = fs::read_file(file);
        if (current && *current == content) {
            return false;
        }
    }
    return fs::write_file(file, content).transform([] { return true; });
}

bool exists(const path& p) noexcept {
    std::error_code ec;
    return std::filesystem::exists(p, ec);
}

bool is_directory(const path& p) noexcept {
    std::error_code ec;
    return std::filesystem::is_directory(p, ec);
}

bool is_regular_file(const path& p) noexcept {
    std::error_code ec;
    return std::filesystem::is_regular_file(p, ec);
}

bool is_symlink(const path& p) noexcept {
    std::error_code ec;
    return std::filesystem::is_symlink(std::filesystem::symlink_status(p, ec));
}

Result<path> read_symlink(const path& link) {
    std::error_code ec;
    auto out = std::filesystem::read_symlink(link, ec);
    if (ec) {
        return fs_error("read the link", link, ec);
    }
    return out;
}

Result<void> create_symlink(const path& target, const path& link) {
    std::error_code ec;
    std::filesystem::create_symlink(target, link, ec);
    if (ec) {
        return fs_error("create the link", link, ec);
    }
    return {};
}

Result<void> create_directories(const path& dir) {
    if (dir.empty()) {
        return {};
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        return fs_error("create directory", dir, ec);
    }
    return {};
}

Result<void> remove_file(const path& file) {
    std::error_code ec;
    std::filesystem::remove(file, ec);
    if (ec) {
        return fs_error("remove", file, ec);
    }
    return {};
}

Result<void> rename(const path& from, const path& to) {
    std::error_code ec;
    replace_file(from, to, ec);
    if (ec) {
        return fs_error("move", from, ec);
    }
    return {};
}

Result<std::uintmax_t> remove_all(const path& p) {
    std::error_code ec;
    const auto count = std::filesystem::remove_all(p, ec);
    if (ec) {
        return fs_error("remove", p, ec);
    }
    return count;
}

Result<path> absolute(const path& p) {
    std::error_code ec;
    auto out = std::filesystem::absolute(p, ec);
    if (ec) {
        return fs_error("resolve", p, ec);
    }
    return out;
}

Result<path> weakly_canonical(const path& p) {
    std::error_code ec;
    auto out = std::filesystem::weakly_canonical(p, ec);
    if (ec) {
        return fs_error("resolve", p, ec);
    }
    return out;
}

Result<path> current_path() {
    std::error_code ec;
    auto out = std::filesystem::current_path(ec);
    if (ec) {
        return fail("could not determine the current directory: {}", ec.message());
    }
    return out;
}

Result<path> relative(const path& p, const path& base) {
    std::error_code ec;
    auto out = std::filesystem::relative(p, base, ec);
    if (ec) {
        return fs_error("resolve", p, ec);
    }
    return out;
}

namespace {

template <typename Iterator>
Result<std::vector<path>> collect(const path& dir) {
    std::vector<path> files;
    std::error_code ec;
    Iterator it{dir, ec};
    for (; !ec && it != Iterator{}; it.increment(ec)) {
        if (it->is_regular_file(ec) && !ec) {
            files.push_back(it->path());
        }
    }
    if (ec) {
        return fs_error("list", dir, ec);
    }
    std::ranges::sort(files);
    return files;
}

} // namespace

Result<std::vector<path>> list_files(const path& dir, bool recursive) {
    if (!fs::is_directory(dir)) {
        return std::vector<path>{};
    }
    return recursive ? collect<std::filesystem::recursive_directory_iterator>(dir)
                     : collect<std::filesystem::directory_iterator>(dir);
}

namespace {

bool match(std::string_view p, std::string_view s) {
    while (!p.empty()) {
        if (p.starts_with("**")) {
            p.remove_prefix(2);
            const bool component = p.starts_with('/');
            if (component) {
                p.remove_prefix(1); // "**/" matches zero or more whole directories
            }
            for (std::size_t i = 0; i <= s.size(); ++i) {
                if ((!component || i == 0 || s[i - 1] == '/') && match(p, s.substr(i))) {
                    return true;
                }
            }
            return false;
        }
        if (p.front() == '*') {
            p.remove_prefix(1);
            for (std::size_t i = 0; i <= s.size(); ++i) {
                if (match(p, s.substr(i))) {
                    return true;
                }
                if (i < s.size() && s[i] == '/') {
                    break; // `*` stays within one component
                }
            }
            return false;
        }
        if (s.empty() || (p.front() == '?' ? s.front() == '/' : p.front() != s.front())) {
            return false;
        }
        p.remove_prefix(1);
        s.remove_prefix(1);
    }
    return s.empty();
}

} // namespace

bool glob_match(std::string_view pattern, std::string_view file) {
    while (pattern.starts_with("./")) {
        pattern.remove_prefix(2);
    }
    if (match(pattern, file)) {
        return true;
    }
    auto dir = pattern;
    while (dir.ends_with('/')) {
        dir.remove_suffix(1);
    }
    const bool literal = dir.find_first_of("*?") == std::string_view::npos;
    return literal && !dir.empty() && file.size() > dir.size() && file.starts_with(dir) && file[dir.size()] == '/';
}

std::uint64_t fnv1a(std::string_view data) {
    std::uint64_t hash = 0xcbf29ce484222325ULL;
    for (unsigned char c : data) {
        hash ^= c;
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

std::string hex(std::uint64_t value) { return std::format("{:016x}", value); }

Result<void> copy_tree(const path& source, const path& dest) {
    if (auto cleared = fs::remove_all(dest); !cleared) {
        return forward_error(cleared);
    }
    std::error_code ec;
    std::filesystem::recursive_directory_iterator it{source, ec};
    for (; !ec && it != std::filesystem::recursive_directory_iterator{}; it.increment(ec)) {
        const auto relative = it->path().lexically_relative(source);
        const auto name = it->path().filename().string();
        if (it->is_directory(ec) && (name == ".git" || (it.depth() == 0 && name == "target"))) {
            it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(ec) || name == ".cx-ok") {
            continue;
        }
        const auto target = dest / relative;
        if (auto dir = fs::create_directories(target.parent_path()); !dir) {
            return dir;
        }
        std::filesystem::copy_file(it->path(), target, std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            return fail("could not copy `{}`: {}", it->path().string(), ec.message());
        }
    }
    if (ec) {
        return fail("could not copy `{}`: {}", source.string(), ec.message());
    }
    return {};
}

Result<path> cache_dir() {
    if (const char* home = std::getenv("CX_HOME"); home != nullptr && *home != '\0') {
        return path{home};
    }
#ifdef _WIN32
    if (const char* local = std::getenv("LOCALAPPDATA"); local != nullptr && *local != '\0') {
        return path{local} / "cx";
    }
#endif
    if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg != nullptr && *xdg != '\0') {
        return path{xdg} / "cx";
    }
    if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
        return path{home} / ".cache" / "cx";
    }
    return fail("cannot determine a cache directory; set CX_HOME");
}

} // namespace cx::fs
