/**
 * @file index.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Registry indexes and their package archives.
 *
 * A registry index: one TOML file per package listing every published version.
 * Indexes are local directories (file:// or a path) or HTTP(S) servers.
 */
#pragma once

#include "cx/fetch/http.hpp"
#include "cx/formats/signing.hpp"
#include "cx/formats/toml.hpp"
#include "cx/project/cfg.hpp"
#include "cx/registry/file_list.hpp"
#include "cx/resolve/semver.hpp"
#include "cx/support/error.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::registry {

struct IndexDependency {
    std::string name;
    std::string requirement;
    bool optional = false;              // only used when a feature enables it
    std::vector<std::string> features = {}; // features requested on the dependency
    bool default_features = true;
    /// `target = "cfg(windows)"`: only used on platforms the condition (or triple)
    /// applies to. The solver considers it on every platform.
    std::optional<std::string> platform = std::nullopt;
    /// `build = true`: a build-dependency, whose binaries the build runs.
    bool build = false;
};

/** @brief `[[version.binary]]`: a prebuilt archive of a version's programs for one platform. */
struct IndexBinary {
    /** `provision::host_platform()`'s name (`linux-x86_64`), or a target triple. */
    std::string platform;
    /** Where the archive is: absolute, or relative to the index (`binaries/<name>/<version>/<file>`). */
    std::string url;
    /** "sha256:<hex>" of the archive. */
    std::string checksum;
    /** The programs in it, without `.exe`. */
    std::vector<std::string> bins = {};
};

struct IndexVersion {
    Version version;
    /**
     * `revision`: 1 for what was published first, and one more for each repair of the entry since (its options,
     * overlay, dependencies or archive). The older ones stay, for the lockfiles that have them.
     */
    int revision = 1;
    std::string upstream_version; // the project's own version string, for display
    std::string checksum;         // "sha256:<hex>" of the archive
    bool yanked = false;
    bool cx_package = false;      // the archive contains a cx.toml (else: a plain CMake project)
    bool build_script = false;    // building it runs its own code ([[generate]] or build.cmake)
    /// The language standard the package's cx.toml asks for: `language`
    /// and `standard` in the index. Unset in older entries and plain CMake packages.
    std::optional<std::string> language = std::nullopt; // "c" or "c++"
    std::optional<int> standard = std::nullopt;
    /** `interface-standard`: what its public headers need, when that is older than `standard`. */
    std::optional<int> interface_standard = std::nullopt;
    /** `languages`: GPU languages the package's sources use ("cuda", "hip"), so users learn they need a toolkit. */
    std::vector<std::string> languages = {};
    /**
     * `platforms`: where the version is known to build, as `cfg(...)` conditions or target triples; empty
     * when nothing is recorded. For people: resolution ignores it.
     */
    std::vector<std::string> platforms = {};
    /**
     * `freestanding`: whether the package works without a hosted C or C++ library, from its cx.toml.
     * Unset in entries older clients wrote and in plain CMake packages: unknown.
     */
    std::optional<bool> freestanding = std::nullopt;
    /**
     * `published`: when the version was published (Unix seconds; RFC 3339 in the file). Unset in older
     * entries and seed indexes.
     */
    std::optional<std::int64_t> published = std::nullopt;
    /** `cx-version`: the oldest cx that can build this version, as written ("1.2"). */
    std::optional<std::string> cx_version = std::nullopt;
    std::vector<std::string> targets; // CMake targets to link (plain CMake projects)
    std::vector<IndexDependency> dependencies;
    std::map<std::string, std::vector<std::string>> features; // feature -> what it enables
    /// `description` and `license` from the package's cx.toml, for `cx search` and `cx info`
    ///. Unset in older entries.
    std::optional<std::string> description = std::nullopt;
    std::optional<std::string> license = std::nullopt;
    /** `homepage`: the project's website, for the index's own website. */
    std::optional<std::string> homepage = std::nullopt;
    /** `links`: the native library it provides (`[lib] links`), also for plain CMake packages. */
    std::optional<std::string> links = std::nullopt;
    // Seed indexes of upstream libraries; usable by any registry.
    /// `url`: where the archive is (absolute, or relative to the index), instead of `dl`.
    std::optional<std::string> url = std::nullopt;
    /** `header`: what `cx index check`'s program includes, when the package's name doesn't tell. */
    std::optional<std::string> header = std::nullopt;
    /**
     * `link-all`: false when a program can't link every object of the package's libraries, so that `cx index
     * check` doesn't try. Only for the check: resolution ignores it.
     */
    std::optional<bool> link_all = std::nullopt;
    /// `strip-prefix`: the archive's top directory, which becomes the package root ("" for
    /// none). Unset: the archive's single top directory, as in archives cx makes.
    std::optional<std::string> strip_prefix = std::nullopt;
    /// `options`: CMake options of a plain CMake package, set before the dependent's own.
    std::map<std::string, std::string> options = {};
    /** `[[version.binary]]`: prebuilt archives of its programs, one per platform. */
    std::vector<IndexBinary> binaries = {};
    /// `[version.overlay]`: files laid over the unpacked sources (relative path ->
    /// "sha256:<hex>"), served from `overlays/<name>/<version>/<path>` in the index.
    std::map<std::string, std::string> overlay = {};

    /** The standard a dependent must at least use: `interface-standard`, else `standard`. */
    [[nodiscard]] std::optional<int> public_standard() const {
        return interface_standard ? interface_standard : standard;
    }
};

/// Parses the text of a package's index file (oldest version first, and every revision of
/// each, oldest first). `source` names the file in errors.
Result<std::vector<IndexVersion>> parse_index_file(std::string_view text, const std::string& name,
                                                   std::string_view source);

/// Writes one version as the `[[version]]` block that publishing appends to a
/// package's index file. parse_index_file() reads it back unchanged.
std::string serialize_index_version(const IndexVersion& version);

/**
 * @brief The revision of a version that new resolutions use: the newest that isn't yanked, else the newest.
 *
 * @param revisions The entries of one version, oldest revision first; at least one
 * @return One of them
 */
const IndexVersion& current_revision(std::span<const IndexVersion> revisions);

/**
 * @brief One entry per version: its current revision.
 *
 * @param all Every entry, as parse_index_file() returns them
 * @return The current ones, oldest version first
 */
std::vector<IndexVersion> current_revisions(const std::vector<IndexVersion>& all);

/**
 * @brief What names a version's files (`overlays/<name>/<this>/`, the cache): `1.2.3`, or `1.2.3~2` for revision 2.
 *
 * @param version The entry
 * @return The text; no version can contain a `~`, so it never means another one
 */
std::string revision_label(const IndexVersion& version);

/**
 * @brief Picks the revision of a version to use, given the package's name and all of them (oldest first).
 */
using RevisionChooser = std::function<const IndexVersion&(const std::string&, std::span<const IndexVersion>)>;

/// The index URL of a registry (nullopt: the default one): `$CX_REGISTRY` /
/// `$CX_REGISTRY_<NAME>`, else `registries.<name>` in the configuration files.
Result<std::string> registry_url(const std::optional<std::string>& name);

/// A package archive to make available locally.
struct ArchiveRequest {
    std::string name;
    const IndexVersion* version;
};

/// Returns a registry's token when a request first needs one (see config::token_source).
using TokenSource = std::function<Result<std::optional<std::string>>()>;

/**
 * @brief Where a registry is downloaded from instead of its index URL.
 *
 * The registry's identity (source id, `cx.lock`, the index cache) stays the index URL.
 */
struct IndexMirror {
    /** The mirror: https://, http://, file:// or a directory. */
    std::string url;
    /** Download archives from the mirror too. */
    bool archives = true;
    /** The mirror's own token, sent only to the mirror's host. */
    TokenSource token = {};
};

/** @brief A version that is about to be published, and its unpacked sources. */
struct StagedPackage {
    std::string name;
    IndexVersion version;
    /** The unpacked archive (the directory with its cx.toml). */
    std::filesystem::path dir;
};

/**
 * @brief Versions laid over a registry's index, as if they were published already.
 *
 * `cx publish --workspace` builds each member against the members before it this way: their source ids are
 * the registry's, so the check resolves what the package's users will.
 */
struct Staging {
    /** The registry's index URL. */
    std::string url;
    std::vector<StagedPackage> packages;
};

class Index {
public:
    /// Opens the index at `url`. `name` is the registry's configured name (nullopt:
    /// the default registry), used in messages; `token` is sent as a bearer token to
    /// the index's own host, never to other hosts.
    /// With `keys`, every index file must carry a valid `<file>.sig` by one of them.
    /// `mirror`: where to download from instead; nullopt takes the registry's configured
    /// mirror, if `url` is the configured index URL of the registry `name`.
    /// `caches`: the directory that holds the registries' caches; nullopt is registry_caches().
    static Result<Index> open(const std::string& url, std::optional<std::string> name = std::nullopt,
                              TokenSource token = {}, std::vector<signing::PublicKey> keys = {},
                              std::optional<IndexMirror> mirror = std::nullopt,
                              const std::optional<std::filesystem::path>& caches = std::nullopt);

    /// The index of a vendor directory (see vendor.hpp) that stands in for the
    /// registry at `url`: same source id, no network, sources already unpacked.
    static Result<Index> open_vendored(const std::string& url, const std::filesystem::path& vendor_dir);

    [[nodiscard]] const std::string& url() const { return url_; }
    [[nodiscard]] bool vendored() const { return !vendor_.empty(); }
    /// A local index (a directory or file://): its directory, never a mirror's (publishing
    /// writes there). Empty for HTTP.
    [[nodiscard]] const std::filesystem::path& local_root() const { return upstream_root_; }
    /// The `dl` archive URL template from config.toml.
    [[nodiscard]] const std::string& download_template() const { return download_; }
    /// The `api` URL from config.toml: where `cx publish` uploads (API registries only).
    [[nodiscard]] const std::optional<std::string>& api() const { return api_; }
    /// The archive URL of a version (the `dl` template filled in).
    [[nodiscard]] std::string archive_url(const std::string& name, const Version& version) const;
    /// The archive URL of an entry: its own `url`, else the `dl` template's.
    [[nodiscard]] std::string archive_url(const std::string& name, const IndexVersion& version) const;
    /**
     * @brief Where an entry's archive is read from: an http(s) URL, a file:// URL or a path.
     *
     * Relative URLs are resolved against the index (or its mirror). With a mirror that
     * serves archives, `<index>/...` URLs move onto the mirror, and other absolute URLs
     * (upstream archives of seed entries) become `<mirror>/archives/<sha256>`.
     *
     * @param name The package
     * @param version The index entry
     * @return The location
     */
    [[nodiscard]] std::string archive_location(const std::string& name, const IndexVersion& version) const;
    /**
     * @brief Where the index keeps a copy of an upstream archive: `<archive-mirror>/archives/<sha256>`.
     *
     * It is read when the archive's own URL fails or serves something else.
     *
     * @param version The index entry
     * @return The location, or nullopt when the index names no `archive-mirror`, the archive isn't upstream's,
     *         or a mirror the user configured serves the archives
     */
    [[nodiscard]] std::optional<std::string> archive_copy(const IndexVersion& version) const;
    /**
     * @brief Where a prebuilt binary archive is read from: an http(s) URL, a file:// URL or a path.
     *
     * A relative `url` is resolved against the index (or its mirror, which serves the registry's files).
     *
     * @param binary The `[[version.binary]]` entry
     * @return The location
     */
    [[nodiscard]] std::string binary_location(const IndexBinary& binary) const;
    /** The mirror the index is downloaded from, if any. */
    [[nodiscard]] const std::optional<std::string>& mirror() const { return mirror_; }
    /// A request for `url`, with the token when `url` is on the index's host. Fails when
    /// the registry's credential provider does.
    [[nodiscard]] Result<http::Request> request(std::string url) const;
    /// A request to the registry's `api`, with the token when `url` is on the api's host.
    [[nodiscard]] Result<http::Request> api_request(std::string url) const;
    /// The error for an HTTP status that is not success, 304 or 404.
    [[nodiscard]] Error status_error(long status, const std::string& url) const;
    /** The registry's directory in cx's cache (`<cache>/registry/<hash of the URL>`). */
    [[nodiscard]] const std::filesystem::path& cache_directory() const { return cache_; }
    [[nodiscard]] std::string source_id() const { return "registry+" + url_; }

    /**
     * @brief Lays unpublished versions over the index, for this object only.
     *
     * A staged version replaces a published one with the same number. Their sources are used where they
     * are, so nothing of them reaches the registry's cache. Call it before the first versions().
     *
     * @param packages The versions
     */
    void stage(std::vector<StagedPackage> packages) { staged_ = std::move(packages); }

    /**
     * @brief Decides which revision versions() has of each version, instead of current_revision().
     *
     * Call it before the first versions().
     *
     * @param chooser The function; it must live as long as this index
     */
    void choose_revisions(RevisionChooser chooser) { chooser_ = std::move(chooser); }

    /**
     * @brief One revision of a version, even if newer ones replaced it (for what cx.lock names).
     *
     * @param name The package
     * @param version The version, as text
     * @param revision Its revision
     * @param allow_cached As for versions()
     * @return The entry, null if the index doesn't have it, or an error if the index can't be read
     */
    Result<const IndexVersion*> find(const std::string& name, std::string_view version, int revision,
                                     bool allow_cached = false);

    /// All versions of a package, oldest first, each in one revision. A package that is not in the index has none.
    /// With `allow_cached`, an HTTP index answers from its disk cache without asking the
    /// server (used for locked packages, so a fully locked build needs no network).
    Result<const std::vector<IndexVersion>*> versions(const std::string& name, bool allow_cached = false);

    /// Another file of the index (such as `search.toml`), revalidated once per run and
    /// signature-checked like package files; nullopt if the index has none.
    Result<std::optional<std::string>> load_file(const std::string& relative) {
        return vendored() ? Result<std::optional<std::string>>{std::nullopt} : load_text(relative, false);
    }

    /// Re-reads a package from the server even if it was answered from the cache before.
    Result<const std::vector<IndexVersion>*> refresh(const std::string& name);

    /// Fetches the index files of several packages in parallel, so later versions()
    /// calls are answered from memory. Failures are left for versions() to report.
    void prefetch(const std::vector<std::pair<std::string, bool>>& names_and_allow_cached);

    /// Makes archives available (downloading in parallel), verifies their checksums and
    /// returns the directories they were extracted to, in request order.
    Result<std::vector<std::filesystem::path>> fetch_all(const std::vector<ArchiveRequest>& requests);

    /// The archive of a version read again from the registry, ignoring every cache
    /// (for `cx verify`).
    Result<std::string> download_uncached(const std::string& name, const IndexVersion& version);

    Result<std::filesystem::path> fetch(const std::string& name, const IndexVersion& version) {
        return fetch_all({{name, &version}}).transform([](std::vector<std::filesystem::path> dirs) {
            return std::move(dirs.front());
        });
    }

private:
    Index() = default;

    [[nodiscard]] bool is_http() const { return !base_.empty(); }
    [[nodiscard]] std::filesystem::path cached_index_file(const std::string& name) const;
    [[nodiscard]] std::filesystem::path extracted_dir(const std::string& name, const IndexVersion& version) const;
    [[nodiscard]] std::filesystem::path cached_archive(const std::string& name, const IndexVersion& version) const;
    /// Where an HTTP index's overlay files are cached (next to the archive).
    [[nodiscard]] std::filesystem::path cached_overlay(const std::string& name, const IndexVersion& version) const;
    /// The overlay files of one version, from the cache or downloaded (HTTP), or the index
    /// directory (local), each checked against its checksum.
    Result<void> fetch_overlays(const std::vector<ArchiveRequest>& requests);
    /// Lays an entry's overlay files over `dir`, checking each one again.
    Result<void> apply_overlay(const std::string& name, const IndexVersion& version, const std::filesystem::path& dir);

    /// Loads (and caches in memory) the text of one index file: from disk for a local
    /// index; for HTTP from the server with conditional requests, or from the disk cache.
    /// In a signed index, its signature and its place in the signed list are checked.
    Result<std::optional<std::string>> load_text(const std::string& relative, bool allow_cached);
    /** load_text() that only checks the file's own signature, not that it is the current one. */
    Result<std::optional<std::string>> load_signed(const std::string& relative, bool allow_cached,
                                                   bool past_caches = false);
    /**
     * load_text() without any check (for the `.sig` files themselves). `past_caches` asks for a new copy even
     * if a cache between here and the server has one.
     */
    Result<std::optional<std::string>> load_unverified(const std::string& relative, bool allow_cached,
                                                       bool past_caches = false);
    /**
     * @brief The signed list of the index's files, checked: signed, not expired, and no older than one seen before.
     *
     * @param allow_cached For a locked package: the cached list will do, even if it has expired
     * @param past_caches Read it again, past every cache
     * @return The list, null if the index has none (and never had), or an error
     */
    Result<const FileList*> file_list(bool allow_cached, bool past_caches = false);
    /** Trusts the keys a config.toml names, once it is signed with a trusted one. */
    Result<void> adopt_keys(const toml::Table& config);
    Result<void> load_config(bool allow_cached);
    /** The archive from archive_copy() when `problem` made its own URL unusable; else `problem`. */
    Result<std::string> read_copy(const std::string& name, const IndexVersion& version, Error problem);
    Result<const std::vector<IndexVersion>*> parse_and_store(const std::string& name,
                                                             const std::optional<std::string>& text);

    /** The staged version of a package, if there is one. */
    [[nodiscard]] std::optional<std::reference_wrapper<const StagedPackage>> staged(const std::string& name,
                                                                                    const Version& version) const;

    std::vector<StagedPackage> staged_;
    std::string url_;
    std::optional<std::string> name_;  // configured registry name
    /// The token for the index host, asked for when the first request needs it.
    [[nodiscard]] Result<std::optional<std::string>> token() const;
    TokenSource token_source_;
    mutable std::optional<std::optional<std::string>> token_; // once asked
    std::vector<signing::PublicKey> keys_; // trusted signing keys (empty: unsigned index)
    std::filesystem::path root_;           // local indexes (or a local mirror): where files are read
    std::filesystem::path vendor_; // vendored: the vendor directory
    std::string base_;             // HTTP indexes (or an HTTP mirror): the URL files are downloaded from
    /// The index URL's own location, which tokens and a relative `api` belong to: its
    /// HTTP base (no trailing slash) or local directory. Same as base_/root_ without a mirror.
    std::string upstream_base_;
    std::filesystem::path upstream_root_;
    std::optional<std::string> mirror_; // where files are downloaded from, if not the registry
    bool mirror_archives_ = true;
    TokenSource mirror_token_source_;
    mutable std::optional<std::optional<std::string>> mirror_token_;
    std::filesystem::path cache_; // <cache>/registry/<hash of url>
    std::string download_;        // the `dl` template from config.toml
    std::optional<std::string> api_; // the `api` URL from config.toml
    std::optional<std::string> archive_mirror_; // `archive-mirror` from config.toml
    /** `signed-list`, or the public index: an index without a list is refused. */
    bool list_required_ = false;
    std::optional<FileList> list_;
    bool list_current_ = false; // list_ was confirmed with the server during this run
    bool no_list_ = false;      // the index has none, and never had one
    RevisionChooser chooser_;
    std::map<std::string, std::vector<IndexVersion>, std::less<>> packages_;  // one revision per version
    std::map<std::string, std::vector<IndexVersion>, std::less<>> revisions_; // all of them
    std::set<std::string> fresh_; // index files confirmed with the server during this run
};

/**
 * @brief Whether a version's `platforms` include a platform (they all do when it lists none).
 *
 * @param version The index entry
 * @param platform The platform
 * @return False only when the entry lists platforms and this isn't one of them
 */
bool builds_on(const IndexVersion& version, const cfg::Platform& platform);

/**
 * @brief Unpacks a package archive: `.tar.gz`, or `.zip` as upstream projects publish them.
 *
 * Its top directory, or the entry's `strip-prefix`, becomes `dir`. The configured archive limits apply.
 *
 * @param bytes The archive
 * @param dir The package's directory, which must not exist
 * @param version The index entry, for `strip-prefix`
 * @return Nothing, or an error for a damaged archive or one without a single top directory
 */
Result<void> unpack_archive(std::string_view bytes, const std::filesystem::path& dir, const IndexVersion& version);

/// The local path of a file:// URL ("file:///C:/x" is "C:/x" on Windows); nullopt for
/// anything else.
std::optional<std::filesystem::path> file_url_path(std::string_view url);

/**
 * @brief The directory that holds the registries' caches: `<cache>/registry`.
 *
 * `CX_REGISTRY_CACHE` moves it, for `cx index check`: each check gives the cx it starts an empty one.
 *
 * @return The directory, or an error when cx has no cache directory
 */
Result<std::filesystem::path> registry_caches();

/// Path of a package file inside the index ("fm/t/fmt" style, like crates.io).
std::string index_path(std::string_view name);

} // namespace cx::registry
