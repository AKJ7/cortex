#include "cx/buildsys/compile_commands.hpp"

#include "cx/config/config.hpp"
#include "cx/formats/toml.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <format>
#include <string>

namespace cx::compile_commands {

namespace {

using std::filesystem::path;

constexpr std::string_view kFileName = "compile_commands.json";

/// `target/cx/compile-commands.stamp`: what cx wrote last, so it can tell its own file
/// from the user's and warn only once.
struct Stamp {
    std::string link;   // the link (or copy) cx made, absolute
    std::string hash;   // FNV-1a of the copy's content; empty for a symbolic link
    std::string warned; // the place cx last warned about
};

Stamp read_stamp(const path& file) {
    Stamp stamp;
    if (!fs::exists(file)) {
        return stamp;
    }
    // A broken stamp only means cx forgets what it wrote; treat it as empty.
    auto table = toml::parse_file(file);
    if (!table) {
        return stamp;
    }
    const auto get = [&](std::string_view key) {
        const auto* value = toml::find(*table, key);
        return value != nullptr && value->is_string() ? value->as_string() : std::string{};
    };
    stamp.link = get("link");
    stamp.hash = get("hash");
    stamp.warned = get("warned");
    return stamp;
}

void write_stamp(const path& file, const Stamp& stamp) {
    std::string text = "# Written by cx: the compile_commands.json link it made (roadmap 27).\n";
    for (const auto& [key, value] :
         {std::pair{"link", &stamp.link}, {"hash", &stamp.hash}, {"warned", &stamp.warned}}) {
        if (!value->empty()) {
            text += std::format("{} = {}\n", key, toml::quote(*value));
        }
    }
    if (auto r = fs::write_if_changed(file, text); !r) {
        term::warn(r.error().message());
    }
}

bool inside(const path& p, const path& dir) {
    const auto rel = p.lexically_normal().lexically_relative(dir.lexically_normal());
    return !rel.empty() && *rel.begin() != "..";
}

Existing classify(const path& link, const path& target_dir, const Stamp& stamp) {
    if (fs::is_symlink(link)) {
        auto to = fs::read_symlink(link);
        if (!to) {
            return Existing::Foreign;
        }
        const auto resolved = to->is_absolute() ? *to : link.parent_path() / *to;
        return inside(resolved, target_dir) ? Existing::Ours : Existing::Foreign;
    }
    if (!fs::exists(link)) {
        return Existing::Missing;
    }
    if (!stamp.hash.empty() && stamp.link == link.generic_string()) {
        auto content = fs::read_file(link);
        if (content && fs::hex(fs::fnv1a(*content)) == stamp.hash) {
            return Existing::Ours;
        }
    }
    return Existing::Foreign;
}

/// Makes `link` point at `source`: a relative symbolic link (so a moved project keeps
/// working), else a copy. Records a copy's hash in the stamp.
Result<void> write_link(const path& source, const path& link, Existing existing, Stamp& stamp) {
    if (auto dir = fs::create_directories(link.parent_path()); !dir) {
        return dir;
    }
    stamp.link = link.generic_string();
#ifndef _WIN32
    // Symbolic links need a privilege on Windows, so it always copies there.
    const auto target = source.lexically_normal().lexically_relative(link.parent_path().lexically_normal());
    if (fs::is_symlink(link)) {
        if (auto current = fs::read_symlink(link); current && *current == target) {
            stamp.hash.clear();
            return {};
        }
    }
    if (existing == Existing::Ours) {
        if (auto r = fs::remove_file(link); !r) {
            return r;
        }
    }
    if (fs::create_symlink(target, link)) {
        stamp.hash.clear();
        return {};
    }
#else
    if (existing == Existing::Ours && fs::is_symlink(link)) {
        if (auto r = fs::remove_file(link); !r) {
            return r;
        }
    }
#endif
    return fs::read_file(source).and_then([&](const std::string& content) {
        stamp.hash = fs::hex(fs::fnv1a(content));
        return fs::write_if_changed(link, content).transform([](bool) {});
    });
}

} // namespace

std::optional<path> link_dir(std::string_view setting, const path& root) {
    if (setting == "none") {
        return std::nullopt;
    }
    if (setting == "root" || setting.empty()) {
        return root;
    }
    const path dir{setting};
    return (dir.is_absolute() ? dir : root / dir).lexically_normal();
}

Action decide(bool wanted, Existing existing, bool warned) {
    switch (existing) {
    case Existing::Missing: return wanted ? Action::Write : Action::Nothing;
    case Existing::Ours: return wanted ? Action::Write : Action::Remove;
    case Existing::Foreign: return wanted && !warned ? Action::Warn : Action::Nothing;
    }
    return Action::Nothing;
}

void update(const path& root, const path& target_dir, const path& build_dir) {
    const auto absolute_root = fs::absolute(root);
    const auto absolute_target = fs::absolute(target_dir);
    const auto absolute_build = fs::absolute(build_dir);
    if (!absolute_root || !absolute_target || !absolute_build) {
        return;
    }
    const auto source = *absolute_build / kFileName;
    const auto stamp_path = *absolute_target / "cx" / "compile-commands.stamp";
    auto stamp = read_stamp(stamp_path);
    const auto before = stamp;
    const auto dir = link_dir(config::current().compile_commands(), *absolute_root);
    // Multi-config generators write no compile_commands.json; there is nothing to link.
    if (dir && !fs::exists(source)) {
        return;
    }
    const path link = dir ? *dir / kFileName : path{};

    // The previous link, if the setting moved it elsewhere (or to "none") and it's still cx's.
    if (!stamp.link.empty() && stamp.link != link.generic_string()) {
        const path old{stamp.link};
        if (classify(old, *absolute_target, stamp) == Existing::Ours) {
            (void)fs::remove_file(old);
        }
        stamp.link.clear();
        stamp.hash.clear();
    }
    if (dir) {
        const auto existing = classify(link, *absolute_target, stamp);
        const auto shown = link.lexically_relative(*absolute_root);
        switch (decide(true, existing, stamp.warned == link.generic_string())) {
        case Action::Write:
            if (auto r = write_link(source, link, existing, stamp); !r) {
                term::warn(
                    std::format("could not link `{}` for editors: {}", shown.generic_string(), r.error().message()));
            }
            stamp.warned.clear();
            break;
        case Action::Warn:
            term::warn(std::format("`{}` exists and wasn't written by cx; set `build.compile-commands = \"none\"` to "
                                   "silence this",
                                   shown.generic_string()));
            stamp.warned = link.generic_string();
            break;
        case Action::Remove:
        case Action::Nothing: break;
        }
    }
    if (stamp.link != before.link || stamp.hash != before.hash || stamp.warned != before.warned) {
        write_stamp(stamp_path, stamp);
    }
}

} // namespace cx::compile_commands
