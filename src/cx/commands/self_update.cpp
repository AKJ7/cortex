#include "cx/commands/self_update.hpp"

#include "cx/buildsys/provision.hpp"
#include "cx/fetch/http.hpp"
#include "cx/formats/archive.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/signing.hpp"
#include "cx/formats/toml.hpp"
#include "cx/formats/zip.hpp"
#include "cx/registry/index.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"
#include "cx/support/version.hpp"

#include <algorithm>
#include <cstdlib>
#include <format>
#include <random>
#include <ranges>
#include <set>

namespace cx::self_update {
namespace {

using std::filesystem::path;

#ifdef _WIN32
constexpr std::string_view kExeSuffix = ".exe";
#else
constexpr std::string_view kExeSuffix = "";
#endif

/// The programs a release archive holds, which `cx self update` replaces when they are
/// installed next to the running cx.
std::vector<std::string> program_names() {
    return {std::format("cx{}", kExeSuffix), std::format("cx-registry{}", kExeSuffix)};
}

std::string env(const char* name) {
    const char* value = std::getenv(name);
    return value == nullptr ? std::string{} : std::string{value};
}

std::string base_url() {
    auto url = env("CX_SELF_UPDATE_URL");
    if (url.empty()) {
        url = kDefaultUrl;
    }
    while (url.ends_with('/')) {
        url.pop_back();
    }
    return url;
}

/// The keys `cx-release.toml` must be signed by: `CX_SELF_UPDATE_KEYS` if set (for
/// tests and for organizations that re-sign releases), else kReleaseKeys.
Result<std::vector<signing::PublicKey>> release_keys() {
    auto text = env("CX_SELF_UPDATE_KEYS");
    const bool from_env = !text.empty();
    if (!from_env) {
        text = kReleaseKeys;
    }
    std::vector<signing::PublicKey> keys;
    for (auto part : text | std::views::split(',')) {
        std::string_view key{part.begin(), part.end()};
        while (!key.empty() && key.front() == ' ') {
            key.remove_prefix(1);
        }
        while (!key.empty() && key.back() == ' ') {
            key.remove_suffix(1);
        }
        if (key.empty()) {
            continue;
        }
        auto parsed = signing::parse_public_key(key);
        if (!parsed) {
            return std::unexpected{std::move(parsed).error().with_context(
                from_env ? "invalid key in `CX_SELF_UPDATE_KEYS`" : "invalid built-in release key")};
        }
        keys.push_back(*parsed);
    }
    return keys;
}

/// The body of `url`: http(s), file:// or a local path. 404 is nullopt, so callers can
/// say what was missing.
Result<std::optional<std::string>> fetch(const std::string& url) {
    if (http::is_http_url(url)) {
        if (http::offline()) {
            return fail("cx is offline (`--offline`, `CX_OFFLINE` or `net.offline`), and `cx self update` needs "
                        "the network");
        }
        return http::get({.url = url}).and_then([&](http::Response response) -> Result<std::optional<std::string>> {
            if (response.status == 404) {
                return std::optional<std::string>{};
            }
            if (!response.ok()) {
                return fail("could not download `{}` (HTTP {})", url, response.status);
            }
            return std::optional{std::move(response.body)};
        });
    }
    const auto file = registry::file_url_path(url).value_or(path{url});
    if (!fs::exists(file)) {
        return std::optional<std::string>{};
    }
    return fs::read_file(file).transform([](std::string body) { return std::optional{std::move(body)}; });
}

std::string random_suffix() {
    std::random_device rd;
    return fs::hex((std::uint64_t{rd()} << 32) | rd());
}

/// Unpacks a release archive: zip on Windows, .tar.gz elsewhere.
Result<void> unpack(std::string_view archive, std::string_view file_name, const path& into) {
    if (file_name.ends_with(".zip")) {
        return zip::extract(archive, into);
    }
    return archive::extract_tar_gz(archive, into);
}

/// `name` in `dir` or one directory below it (archives have a top-level directory).
std::optional<path> find_unpacked(const path& dir, const std::string& name) {
    if (fs::is_regular_file(dir / name)) {
        return dir / name;
    }
    std::error_code ec;
    std::vector<path> found;
    for (std::filesystem::directory_iterator it{dir, ec}, end; !ec && it != end; it.increment(ec)) {
        if (it->is_directory(ec) && fs::is_regular_file(it->path() / name)) {
            found.push_back(it->path() / name);
        }
    }
    std::ranges::sort(found);
    return found.empty() ? std::nullopt : std::optional{found.front()};
}

/// Puts `replacement` where `target` is. A running program can be renamed over on
/// POSIX; Windows only lets it be renamed, so the old one is moved to `<target>.old`
/// first (removed by the next update).
Result<void> replace(const path& replacement, const path& target) {
    std::error_code ec;
    std::filesystem::permissions(replacement,
                                 std::filesystem::perms::owner_exec | std::filesystem::perms::group_exec |
                                     std::filesystem::perms::others_exec,
                                 std::filesystem::perm_options::add, ec);
#ifdef _WIN32
    const path old = target.string() + ".old";
    std::filesystem::remove(old, ec);
    if (fs::exists(target)) {
        std::filesystem::rename(target, old, ec);
        if (ec) {
            return fail("could not move `{}` aside: {}", target.string(), ec.message());
        }
    }
    std::filesystem::rename(replacement, target, ec);
    if (ec) {
        std::error_code restore;
        std::filesystem::rename(old, target, restore);
        return fail("could not move the new `{}` into place: {}", target.filename().string(), ec.message());
    }
#else
    std::filesystem::rename(replacement, target, ec);
    if (ec) {
        return fail("could not move the new `{}` into place: {}", target.filename().string(), ec.message());
    }
#endif
    return {};
}

std::string trim_slashes(std::string_view text) {
    while (text.ends_with('/')) {
        text.remove_suffix(1);
    }
    return std::string{text};
}

bool is_hex_sha256(std::string_view text) {
    return text.size() == 64 &&
           std::ranges::all_of(text, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

} // namespace

Result<Release> parse_release(std::string_view text, std::string_view source_name) {
    auto table = toml::parse(text, source_name);
    if (!table) {
        return forward_error(table);
    }
    const auto* version = toml::find(*table, "version");
    if (version == nullptr || !version->is_string()) {
        return fail("`{}` has no `version`", source_name);
    }
    auto parsed = Version::parse(version->as_string());
    if (!parsed) {
        return forward_error(parsed);
    }
    Release release{.version = std::move(*parsed), .assets = {}};
    const auto* assets = toml::find(*table, "asset");
    if (assets != nullptr && !assets->is_array()) {
        return fail("`asset` in `{}` must be an array of tables (`[[asset]]`)", source_name);
    }
    std::set<std::string> platforms;
    for (const auto& entry : assets == nullptr ? toml::Array{} : assets->as_array()) {
        if (!entry.is_table()) {
            return fail("`asset` in `{}` must be an array of tables (`[[asset]]`)", source_name);
        }
        Asset asset;
        for (auto [key, field] : {std::pair{"platform", &asset.platform}, std::pair{"file", &asset.file},
                                  std::pair{"sha256", &asset.sha256}}) {
            const auto* value = entry.find(key);
            if (value == nullptr || !value->is_string() || value->as_string().empty()) {
                return fail("an `[[asset]]` in `{}` has no `{}`", source_name, key);
            }
            *field = value->as_string();
        }
        if (asset.file.find_first_of("/\\") != std::string::npos || asset.file.starts_with('.')) {
            return fail("the asset file `{}` in `{}` must be a plain file name", asset.file, source_name);
        }
        if (!is_hex_sha256(asset.sha256)) {
            return fail("the sha256 of `{}` in `{}` must be 64 lowercase hex characters", asset.file, source_name);
        }
        if (!platforms.insert(asset.platform).second) {
            return fail("`{}` lists platform `{}` twice", source_name, asset.platform);
        }
        release.assets.push_back(std::move(asset));
    }
    std::ranges::sort(release.assets, {}, &Asset::platform);
    return release;
}

std::string format_release(const Release& release) {
    auto out = std::format("version = {}\n", toml::quote(release.version.to_string()));
    for (const auto& asset : release.assets) {
        out += std::format("\n[[asset]]\nplatform = {}\nfile = {}\nsha256 = {}\n", toml::quote(asset.platform),
                           toml::quote(asset.file), toml::quote(asset.sha256));
    }
    return out;
}

const Asset* find_asset(const Release& release, std::string_view platform) {
    const auto it = std::ranges::find(release.assets, platform, &Asset::platform);
    return it == release.assets.end() ? nullptr : &*it;
}

std::string release_file_url(std::string_view base, const std::optional<Version>& version, std::string_view file) {
    const auto root = trim_slashes(base);
    if (!version) {
        return std::format("{}/latest/download/{}", root, file);
    }
    return std::format("{}/download/v{}/{}", root, version->to_string(), file);
}

std::optional<std::string> managed_elsewhere(const path& program) {
    // The channel's own word first: it knows its update command.
    if (auto marker = fs::read_file(program.parent_path() / kChannelMarker)) {
        std::string_view first{*marker};
        first = first.substr(0, first.find_first_of("\r\n"));
        while (!first.empty() && (first.back() == ' ' || first.back() == '\t')) {
            first.remove_suffix(1);
        }
        if (!first.empty() && first.size() <= 200) {
            return std::string{first};
        }
        return "a package manager";
    }
    const auto text = program.generic_string();
    // Windows paths compare without case.
    auto lower = text;
    std::ranges::transform(lower, lower.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; });
    if (text.contains("/Cellar/") || text.starts_with("/opt/homebrew/") || text.contains("/.linuxbrew/")) {
        return "Homebrew (`brew upgrade cx`)";
    }
    if (text.starts_with("/nix/store/")) {
        return "Nix";
    }
    if (lower.contains("/scoop/apps/")) {
        return "Scoop (`scoop update cx`)";
    }
    if (lower.contains("/microsoft/winget/packages/") || lower.contains("/microsoft/winget/links/")) {
        return "winget (`winget upgrade AKJ7.cx`)";
    }
    if (text.contains("/pipx/venvs/")) {
        return "pipx (`pipx upgrade cx-bin`)";
    }
    if (text.contains("/uv/tools/")) {
        return "uv (`uv tool upgrade cx-bin`)";
    }
    // pip into a virtual environment: <venv>/bin/cx (Windows: <venv>\Scripts\cx.exe).
    if (fs::is_regular_file(program.parent_path().parent_path() / "pyvenv.cfg")) {
        return "pip (`pip install --upgrade cx-bin`)";
    }
    if (text.starts_with("/usr/bin/") || text.starts_with("/usr/sbin/") || text.starts_with("/bin/")) {
        return "the system's package manager";
    }
    return std::nullopt;
}

Result<int> update(const Options& options) {
    const auto platform = provision::host_platform();
    if (!platform) {
        return fail("there are no cx releases for this platform; build cx from source instead (see "
                    "https://github.com/AKJ7/cortex#installation)");
    }
    auto exe = process::current_executable();
    if (!exe) {
        return forward_error(exe);
    }
    if (const auto manager = managed_elsewhere(*exe)) {
        return fail("cx at `{}` was installed by {}; update it the same way", exe->string(), *manager);
    }
    const auto dir = exe->parent_path();

    std::optional<Version> requested;
    if (options.version) {
        auto text = std::string_view{*options.version};
        if (text.starts_with('v')) {
            text.remove_prefix(1);
        }
        auto parsed = Version::parse(text);
        if (!parsed) {
            return std::unexpected{std::move(parsed).error().with_context(
                std::format("`{}` is not a cx version (e.g. `0.0.5`)", *options.version))};
        }
        requested = std::move(*parsed);
    }
    auto current = Version::parse(kVersion);
    if (!current) {
        return forward_error(current);
    }

    const auto base = base_url();
    const auto manifest_url = release_file_url(base, requested, "cx-release.toml");
    term::status("Checking", "for {} at `{}`", requested ? std::format("cx v{}", *requested) : "the latest cx",
                 base);
    auto manifest = fetch(manifest_url);
    if (!manifest) {
        return forward_error(manifest);
    }
    if (!*manifest) {
        if (requested) {
            return fail("there is no cx v{} at `{}` (no `{}`); see the list of releases there", *requested, base,
                        manifest_url);
        }
        return fail("found no cx release at `{}` (no `{}`){}", base, manifest_url,
                    env("CX_SELF_UPDATE_URL").empty() ? "" : "; is `CX_SELF_UPDATE_URL` right?");
    }
    auto keys = release_keys();
    if (!keys) {
        return forward_error(keys);
    }
    if (!keys->empty()) {
        auto signature = fetch(manifest_url + ".sig");
        if (!signature) {
            return forward_error(signature);
        }
        if (!*signature) {
            return fail("the release at `{}` is not signed (no `{}.sig`); cx only installs signed releases",
                        base, manifest_url);
        }
        if (auto verified = signing::verify(**manifest, **signature, *keys, "cx-release.toml"); !verified) {
            return forward_error(verified);
        }
    }
    auto release = parse_release(**manifest);
    if (!release) {
        return forward_error(release);
    }
    if (requested && release->version != *requested) {
        return fail("`{}` describes cx v{}, not v{}", manifest_url, release->version, *requested);
    }
    if (release->version == *current || (!requested && release->version < *current)) {
        term::status("Unchanged", "cx v{} is {}", *current, requested ? "already installed" : "the latest version");
        return 0;
    }
    const auto* asset = find_asset(*release, *platform);
    if (asset == nullptr) {
        return fail("cx v{} has no build for {}; build it from source instead", release->version, *platform);
    }
    const bool downgrade = release->version < *current;
    if (options.dry_run) {
        term::status("Available", "cx v{} (this is v{}); `cx self update{}` would {} `{}`", release->version, *current,
                     requested ? std::format(" {}", release->version) : "", downgrade ? "downgrade" : "update",
                     exe->string());
        return 0;
    }

    // Unpack next to the programs, so the final step is a rename on the same file system.
    const auto staging = dir / std::format(".cx-update-{}", random_suffix());
    if (auto created = fs::create_directories(staging); !created) {
        return fail("cx can't write to `{}`, so it can't update itself there; rerun with the permissions to write "
                    "there, or reinstall cx with the installer",
                    dir.string());
    }
    const auto cleanup = [&] { (void)fs::remove_all(staging); };

    const auto archive_url = release_file_url(base, release->version, asset->file);
    term::status("Downloading", "cx v{} ({})", release->version, *platform);
    auto archive = fetch(archive_url);
    if (!archive || !*archive) {
        cleanup();
        if (!archive) {
            return forward_error(archive);
        }
        return fail("`{}` was not found", archive_url);
    }
    if (const auto sum = sha256_hex(**archive); sum != asset->sha256) {
        cleanup();
        return fail("the download from `{}` has checksum sha256:{}, but cx-release.toml says sha256:{}; nothing was "
                    "changed",
                    archive_url, sum, asset->sha256);
    }
    if (auto unpacked = unpack(**archive, asset->file, staging); !unpacked) {
        cleanup();
        return std::unexpected{
            std::move(unpacked).error().with_context(std::format("could not unpack `{}`", asset->file))};
    }

    // The new cx has to run here and be the version it claims, before anything is replaced.
    const auto names = program_names();
    const auto new_cx = find_unpacked(staging, names.front());
    if (!new_cx) {
        cleanup();
        return fail("`{}` has no `{}`", asset->file, names.front());
    }
    std::error_code ec;
    std::filesystem::permissions(*new_cx, std::filesystem::perms::owner_exec, std::filesystem::perm_options::add, ec);
    auto probe = process::run({new_cx->string(), "--version"}, {.capture_stdout = true, .silence_stderr = true});
    std::string printed = probe && probe->ok() ? probe->stdout_text : std::string{};
    while (!printed.empty() && (printed.back() == '\n' || printed.back() == '\r' || printed.back() == ' ')) {
        printed.pop_back();
    }
    if (printed != std::format("cx {}", release->version)) {
        cleanup();
        return fail("the downloaded cx doesn't run here or isn't v{} (`cx --version` printed `{}`); nothing was "
                    "changed",
                    release->version, printed.empty() ? "nothing" : printed);
    }

    // cx itself last: if replacing cx-registry fails, the old cx is still there to retry.
    std::vector<std::pair<path, path>> moves; // (new file, installed file)
    for (const auto& name : names | std::views::drop(1)) {
        const auto installed = dir / name;
        if (fs::exists(installed)) {
            if (const auto fresh = find_unpacked(staging, name)) {
                moves.emplace_back(*fresh, installed);
            }
        }
    }
    moves.emplace_back(*new_cx, *exe);
    for (const auto& [fresh, installed] : moves) {
        if (auto replaced = replace(fresh, installed); !replaced) {
            cleanup();
            return forward_error(replaced);
        }
    }
    cleanup();
    term::status(downgrade ? "Downgraded" : "Updated", "cx v{} -> v{} in `{}`", *current, release->version,
                 dir.string());
    return 0;
}

} // namespace cx::self_update
