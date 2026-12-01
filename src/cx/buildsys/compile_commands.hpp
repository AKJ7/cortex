#pragma once

// Editor integration (roadmap 27): clangd and most other C/C++ language servers look
// for `compile_commands.json` in the source directory and its parents, never in
// `target/<profile>/build/`. After each configure, cx makes `<root>/compile_commands.json`
// point at the current build tree's file: a symbolic link, or a copy where links can't
// be made (Windows without the privilege). A file cx didn't make is left alone.

#include <filesystem>
#include <optional>
#include <string_view>

namespace cx::compile_commands {

/// What is at the link's place before cx writes it.
enum class Existing {
    Missing,
    Ours,    // a link into `target/`, or a copy whose hash cx recorded
    Foreign, // anything else: the user's own file
};

enum class Action {
    Nothing,
    Write,  // create or replace the link (or copy)
    Remove, // `build.compile-commands = "none"`: take cx's old link away
    Warn,   // the user's file is in the way; say so once
};

/// The directory the link goes into, from `build.compile-commands`: nullopt for "none",
/// `root` for "root", else that directory relative to `root` (or absolute).
std::optional<std::filesystem::path> link_dir(std::string_view setting, const std::filesystem::path& root);

/// What to do, given whether the link is wanted at all, what is there now, and whether
/// cx already warned about a foreign file at that place.
Action decide(bool wanted, Existing existing, bool warned);

/// Links (or copies) `<build_dir>/compile_commands.json` to where `build.compile-commands`
/// says, recording what it did in `<target_dir>/cx/compile-commands.stamp`. Never fails a
/// build: problems are warnings. Does nothing when the build tree has no such file
/// (multi-config generators such as Visual Studio write none).
void update(const std::filesystem::path& root, const std::filesystem::path& target_dir,
            const std::filesystem::path& build_dir);

} // namespace cx::compile_commands
