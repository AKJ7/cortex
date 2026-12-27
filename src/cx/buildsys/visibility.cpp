#include "cx/buildsys/visibility.hpp"

#include "cx/buildsys/foreign.hpp"
#include "cx/project/manifest.hpp"
#include "cx/resolve/resolver.hpp"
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
    if (!package_scope(dep.name).empty() && lower(include).starts_with(lower(dep.name) + "/")) {
        return true; // <acme/zlib/zlib.hpp>
    }
    const auto slash = include.find('/');
    std::string first = lower(slash == std::string_view::npos ? include : include.substr(0, slash));
    if (slash == std::string_view::npos) {
        first = first.substr(0, first.find('.')); // "zlib.h" -> "zlib"
    }
    std::vector<std::string> names{lower(package_base_name(dep.name))};
    auto id = names.front();
    std::ranges::replace(id, '-', '_');
    names.push_back(std::move(id));
    for (const auto& alias : dep.aliases) {
        names.push_back(lower(alias));
    }
    return std::ranges::contains(names, first);
}

DependencyHeaders headers_of(const ResolvedPackage& dep) {
    DependencyHeaders headers{.name = dep.name, .include_dirs = {}, .aliases = {}};
    if (dep.kind == ResolvedPackage::Kind::Native && dep.manifest) {
        headers.include_dirs.push_back(dep.manifest->root / "include");
        for (const auto& d : dep.manifest->build.include_dirs) {
            headers.include_dirs.push_back(dep.manifest->root / d);
        }
    } else if (dep.kind == ResolvedPackage::Kind::CMake) {
        headers.include_dirs.push_back(dep.source_dir / "include");
    } else if (dep.kind == ResolvedPackage::Kind::SCons) {
        for (const auto& d : foreign::include_dirs(dep)) {
            headers.include_dirs.push_back(dep.source_dir / d);
        }
    } else if (dep.kind == ResolvedPackage::Kind::Configure) {
        // Its headers are installed at build time; in the sources, they are usually
        // at the top or in include/.
        headers.include_dirs.push_back(dep.source_dir);
        headers.include_dirs.push_back(dep.source_dir / "include");
    } else if (dep.is_external()) {
        headers.aliases.push_back(dep.declaration.system.package);
    }
    for (const auto& target : dep.declaration.targets) {
        // "GTest::gtest" -> "GTest" and "gtest".
        if (const auto colons = target.find("::"); colons != std::string::npos) {
            headers.aliases.push_back(target.substr(0, colons));
            headers.aliases.push_back(target.substr(colons + 2));
        }
    }
    return headers;
}

bool has_known_headers(const DependencyHeaders& headers) {
    for (const auto& dir : headers.include_dirs) {
        std::error_code ec;
        std::filesystem::recursive_directory_iterator it{dir, ec};
        for (; !ec && it != std::filesystem::recursive_directory_iterator{}; it.increment(ec)) {
            if (it->is_regular_file(ec) && !ec) {
                return true;
            }
        }
    }
    return false;
}

} // namespace cx::visibility
