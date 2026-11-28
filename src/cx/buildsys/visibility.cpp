#include "cx/buildsys/visibility.hpp"

#include "cx/support/fs.hpp"

#include <algorithm>
#include <cctype>
#include <ranges>

namespace cx::visibility {
namespace {

std::string lower(std::string_view text) {
    std::string out;
    for (char c : text) {
        out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string_view skip_space(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    return s;
}

} // namespace

std::vector<std::string> includes_in(std::string_view text) {
    std::vector<std::string> out;
    for (auto part : text | std::views::split('\n')) {
        auto line = skip_space(std::string_view{part.begin(), part.end()});
        if (!line.starts_with('#')) {
            continue;
        }
        line = skip_space(line.substr(1));
        if (!line.starts_with("include")) {
            continue;
        }
        line = skip_space(line.substr(7));
        if (line.empty() || (line.front() != '<' && line.front() != '"')) {
            continue; // #include_next, #include MACRO
        }
        const char close = line.front() == '<' ? '>' : '"';
        const auto end = line.find(close, 1);
        if (end != std::string_view::npos && end > 1) {
            out.emplace_back(line.substr(1, end - 1));
        }
    }
    return out;
}

Result<std::vector<Include>> public_includes(const std::filesystem::path& include_dir) {
    std::vector<Include> out;
    if (!fs::is_directory(include_dir)) {
        return out;
    }
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    std::filesystem::recursive_directory_iterator it{include_dir, ec};
    for (; !ec && it != std::filesystem::recursive_directory_iterator{}; it.increment(ec)) {
        if (it->is_regular_file(ec) && !ec) {
            files.push_back(it->path());
        }
    }
    if (ec) {
        return fail("could not list the headers in `{}`: {}", include_dir.string(), ec.message());
    }
    std::ranges::sort(files);
    for (const auto& file : files) {
        auto text = fs::read_file(file);
        if (!text) {
            return forward_error(text);
        }
        const auto header = file.lexically_relative(include_dir).generic_string();
        for (auto& path : includes_in(*text)) {
            out.push_back({.header = header, .path = std::move(path)});
        }
    }
    return out;
}

bool belongs_to(std::string_view include, const DependencyHeaders& dep) {
    if (include.empty() || include.find("..") != std::string_view::npos) {
        return false;
    }
    for (const auto& dir : dep.include_dirs) {
        if (fs::is_regular_file(dir / std::filesystem::path{std::string{include}})) {
            return true;
        }
    }
    const auto slash = include.find('/');
    std::string first = lower(slash == std::string_view::npos ? include : include.substr(0, slash));
    if (slash == std::string_view::npos) {
        first = first.substr(0, first.find('.')); // "zlib.h" -> "zlib"
    }
    std::vector<std::string> names{lower(dep.name)};
    auto id = names.front();
    std::ranges::replace(id, '-', '_');
    names.push_back(std::move(id));
    for (const auto& alias : dep.aliases) {
        names.push_back(lower(alias));
    }
    return std::ranges::contains(names, first);
}

} // namespace cx::visibility
