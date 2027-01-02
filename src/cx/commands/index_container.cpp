/**
 * @file index_container.cpp
 *
 * @copyright Copyright (C) 2027 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Building the image of `cx index check --isolated` and running cx in it, with Podman or Docker.
 */
#include "cx/commands/index_container.hpp"

#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <format>
#include <ranges>

namespace cx::index_tools {
namespace {

using std::filesystem::path;

// Perl, Python, make and the rest are programs that upstream's builds run (openssl needs Perl and make). A
// library must not be added here: packages would then build only where it is installed. The base is pinned by its
// digest; kBase names it in messages.
constexpr std::string_view kRecipe =
    R"(FROM docker.io/library/ubuntu:26.04@sha256:a8417def3fc37c2d8cf513fe69ef871d415a45a27847779fae461c5047710edd
RUN apt-get update \
 && DEBIAN_FRONTEND=noninteractive apt-get install --yes --no-install-recommends \
      autoconf automake bison ca-certificates clang cmake file flex g++ gcc git libc6-dev libtool m4 make \
      nasm ninja-build perl pkgconf python3 \
 && rm -rf /var/lib/apt/lists/*
)";

/// Where cx is in the container.
constexpr std::string_view kCx = "/usr/local/bin/cx";

std::string trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    return first == std::string_view::npos
               ? std::string{}
               : std::string{text.substr(first, text.find_last_not_of(" \t\r\n") + 1 - first)};
}

#ifdef __linux__ // what only open_container() uses
/// What the recipe is based on, for messages. The recipe pins it by its digest: update both together, with
/// `docker pull ubuntu:<version>` and its `Digest:` line.
constexpr std::string_view kBase = "ubuntu:26.04";

/// Runs a container tool quietly and returns what it prints, nullopt when it fails.
std::optional<std::string> ask(std::vector<std::string> argv) {
    const auto out = process::run(argv, {.capture_stdout = true, .silence_stderr = true});
    return out && out->ok() ? std::optional{trim(out->stdout_text)} : std::nullopt;
}
#endif

} // namespace

std::string_view container_recipe() { return kRecipe; }

std::vector<std::string> container_command(const Container& container, const ContainerRun& run) {
    std::vector<std::string> out{container.program, "run", "--rm", "--init", "--network=none", "--cap-drop=ALL",
                                 "--security-opt=no-new-privileges",
                                 // SELinux would keep the container from the mounted directories otherwise.
                                 "--security-opt=label=disable"};
    if (run.user) {
        if (container.program == "podman") {
            out.emplace_back("--userns=keep-id"); // without it, the user's files belong to root in there
        }
        out.push_back(std::format("--user={}:{}", run.user->first, run.user->second));
    }
    const auto mount = [&](const path& from, std::string_view to, bool writable) {
        out.push_back(
            std::format("--mount=type=bind,source={},target={}{}", from.string(), to, writable ? "" : ",readonly"));
    };
    mount(run.cx, kCx, false);
    for (const auto& dir : run.writable) {
        mount(dir, dir.string(), true);
    }
    for (const auto& dir : run.readable) {
        mount(dir, dir.string(), false);
    }
    for (const auto& [name, value] : run.env) {
        out.push_back(std::format("--env={}={}", name, value));
    }
    out.push_back(std::format("--workdir={}", run.cwd.string()));
    out.push_back(std::format("--entrypoint={}", kCx));
    out.push_back(container.image);
    out.insert(out.end(), run.arguments.begin(), run.arguments.end());
    return out;
}

Result<Container> open_container(const std::optional<std::string>& image) {
#ifndef __linux__
    (void)image;
    return fail_kind(ErrorKind::Usage, "`--isolated` needs Linux containers, so it only works on Linux");
#else
    Container out;
    std::string tried;
    for (const std::string program : {"podman", "docker"}) {
        if (!process::find_program(program)) {
            continue;
        }
        if (ask({program, "info"})) {
            out.program = program;
            break;
        }
        tried += std::format("; `{} info` says why it doesn't work here", program);
    }
    if (out.program.empty()) {
        return fail("`--isolated` needs Podman or Docker{}", tried.empty() ? "; install one of them" : tried);
    }
    if (image && image->starts_with('-')) {
        return fail_kind(ErrorKind::Usage, "`{}` is not the name of an image", *image);
    }
    out.image = image.value_or(std::format("localhost/cx-index-check:{}", fs::hex(fs::fnv1a(kRecipe)).substr(0, 12)));
    out.label = std::format("{}, {}", out.program, image ? *image : std::string{kBase});
    const auto identify = [&] { return ask({out.program, "image", "inspect", "--format={{.Id}}", out.image}); };
    auto id = identify();
    if (!id) {
        const auto argv = image ? std::vector<std::string>{out.program, "pull", out.image}
                                : std::vector<std::string>{out.program, "build", "--tag", out.image, "-"};
        term::status(image ? "Pulling" : "Building", "the image `{}` for isolated checks (once)", out.image);
        process::Options options{.stdout_to_stderr = true};
        if (!image) {
            options.input = std::string{kRecipe};
        }
        auto made = process::run(argv, options);
        if (!made) {
            return forward_error(made);
        }
        id = identify();
        if (!made->ok() || !id) {
            return fail("`{}` could not make the image `{}`", out.program, out.image);
        }
    }
    out.id = *id;
    auto self = process::current_executable();
    if (!self) {
        return forward_error(self);
    }
    std::string said;
    auto started = process::run(container_command(out, {.cx = *self,
                                                        .arguments = {"--version"},
                                                        .cwd = "/",
                                                        .writable = {},
                                                        .readable = {},
                                                        .env = {},
                                                        .user = process::user_and_group()}),
                                {.on_output = [&](std::string_view text) { said += text; }});
    if (!started) {
        return forward_error(started);
    }
    if (!started->ok()) {
        return fail("this cx doesn't start in the image `{}`: {}; the image needs a C library at least as new as the "
                    "one cx was built with (cx's releases run in any)",
                    out.image, trim(said));
    }
    return out;
#endif
}

std::optional<NetworkUse> find_network_use(std::string_view output, const path& sources) {
    // git, curl and CMake's file(DOWNLOAD), and cx for its own `--offline`.
    static constexpr std::array<std::string_view, 8> kSigns{
        "could not resolve host", "couldn't resolve host",      "could not resolve hostname",
        "network is unreachable", "couldn't connect to server", "temporary failure in name resolution",
        "each download failed",   "name or service not known"};
    std::string text{output};
    std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (std::ranges::none_of(kSigns, [&](std::string_view sign) { return text.contains(sign); })) {
        return std::nullopt;
    }
    NetworkUse out;
    // CMake's call stack: "  <file>:<line> (<command>)", innermost first. The last one in the package is its own.
    const auto root = sources.generic_string() + "/";
    for (const auto part : output | std::views::split('\n')) {
        const auto line = trim(std::string_view{part.begin(), part.end()});
        const auto open = line.rfind(" (");
        const auto colon = line.rfind(':', open);
        if (open == std::string::npos || colon == std::string::npos || !line.ends_with(')') || colon + 1 >= open ||
            !std::ranges::all_of(line.substr(colon + 1, open - colon - 1),
                                 [](unsigned char c) { return std::isdigit(c) != 0; })) {
            continue;
        }
        const auto at = line.find(root);
        if (at == std::string::npos || at > colon) {
            continue;
        }
        const auto file = line.substr(at + root.size(), colon - at - root.size());
        const auto number = line.substr(colon + 1, open - colon - 1);
        out.place = std::format("{}:{}", file, number);
        out.command = line.substr(open + 2, line.size() - open - 3);
        // The line itself says what is downloaded.
        if (const auto code = fs::read_file(sources / file)) {
            std::size_t at_line = 1;
            for (const auto row : *code | std::views::split('\n')) {
                if (std::to_string(at_line) == number) {
                    if (const auto shown = trim(std::string_view{row.begin(), row.end()}); !shown.empty()) {
                        out.command = shown;
                    }
                    break;
                }
                ++at_line;
            }
        }
    }
    return out;
}

} // namespace cx::index_tools
