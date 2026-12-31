/**
 * @file test_revisions.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests of repaired index entries (`revision`) and of the signed list of an index's files (`files.toml`).
 */
#include "test.hpp"

#include "cx/commands/index_tools.hpp"
#include "cx/config/config.hpp"
#include "cx/formats/archive.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/signing.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/file_list.hpp"
#include "cx/registry/index.hpp"
#include "cx/registry/publish.hpp"
#include "cx/registry/search.hpp"
#include "cx/registry/server.hpp"
#include "cx/registry/site.hpp"
#include "cx/resolve/lockfile.hpp"
#include "cx/resolve/resolver.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/time.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

using namespace cx;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path(ec), ec) /
               std::format("cx-test-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

/** Sets an environment variable for the lifetime of the object, restoring it afterwards. */
class ScopedEnv {
public:
    ScopedEnv(std::string name, const std::string& value) : name_(std::move(name)) {
        if (const char* old = std::getenv(name_.c_str())) {
            old_ = old;
        }
        set(value.c_str());
    }
    ~ScopedEnv() { set(old_ ? old_->c_str() : nullptr); }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
    void set(const char* value) {
#ifdef _WIN32
        _putenv_s(name_.c_str(), value != nullptr ? value : "");
#else
        if (value != nullptr) {
            ::setenv(name_.c_str(), value, 1);
        } else {
            ::unsetenv(name_.c_str());
        }
#endif
    }

    std::string name_;
    std::optional<std::string> old_;
};

/** `fmt` 1.0.0 in three revisions, out of order, and 1.1.0. */
constexpr std::string_view kEntries = R"(
[[version]]
version = "1.1.0"
checksum = "sha256:11"

[[version]]
version = "1.0.0"
revision = 2
checksum = "sha256:10"
options = { A = "2" }

[[version]]
version = "1.0.0"
checksum = "sha256:10"
options = { A = "1" }

[[version]]
version = "1.0.0"
revision = 3
yanked = true
checksum = "sha256:10"
)";

/** An index of one package, signed with its own key, and a cache of its own. */
struct SignedIndex {
    TempDir dir;
    TempDir cache;
    ScopedEnv home{"CX_HOME", cache.path.string()};
    signing::SecretKey key = signing::generate();
    registry::LocalStorage storage{dir.path};
    std::string package = registry::index_path("fmt");

    SignedIndex() {
        put("config.toml", "dl = \"archives/{name}-{version}.tar.gz\"\n");
        put(package, "[[version]]\nversion = \"1.0.0\"\nchecksum = \"sha256:10\"\n");
    }
    void put(const std::string& file, const std::string& text) {
        (void)storage.write(file, text);
        (void)storage.write(file + ".sig", signing::sign(text, key));
    }
    /** Replaces the list by one made at `now`, whatever was there. */
    [[nodiscard]] Result<void> list(std::int64_t now, std::optional<std::int64_t> validity = std::nullopt) {
        (void)fs::remove_file(dir.path / registry::kFileList);
        return registry::write_file_list(storage, {"config.toml", package}, key, now, validity);
    }
    /** How many versions of a package a new cx finds, or the error. */
    [[nodiscard]] std::string versions(const std::string& name = "fmt") const {
        auto index = registry::Index::open(dir.path.string(), std::nullopt, {}, {signing::public_key(key)});
        if (!index) {
            return "error: " + index.error().message();
        }
        const auto found = index->versions(name);
        return found ? std::to_string((*found)->size()) : "error: " + found.error().message();
    }
};

} // namespace

TEST_CASE("revisions: parsing, choosing and writing") {
    const auto all = registry::parse_index_file(kEntries, "fmt", "test");
    REQUIRE_OK(all);
    REQUIRE(all->size() == 4);
    CHECK_EQ((*all)[0].revision, 1);
    CHECK_EQ((*all)[1].revision, 2);
    CHECK_EQ((*all)[2].revision, 3);
    const auto current = registry::current_revisions(*all);
    REQUIRE(current.size() == 2);
    CHECK_EQ(current[0].revision, 2); // 3 is yanked
    CHECK_EQ(registry::revision_label(current[0]), std::string{"1.0.0~2"});
    CHECK_EQ(registry::revision_label(current[1]), std::string{"1.1.0"});
    // Written back, and left out when it is the first.
    CHECK(registry::serialize_index_version(current[0]).contains("version = \"1.0.0\"\nrevision = 2\n"));
    CHECK(!registry::serialize_index_version(current[1]).contains("revision"));
    const auto again = registry::parse_index_file(registry::serialize_index_version(current[0]), "fmt", "test");
    REQUIRE_OK(again);
    CHECK_EQ(again->front().revision, 2);
    for (const auto* bad : {"0", "-1", "\"2\"", "1.5"}) {
        CHECK_ERR(registry::parse_index_file(std::format("[[version]]\nversion = \"1.0.0\"\nrevision = {}\n", bad),
                                             "fmt", "test"));
    }
    // A version is only gone from new resolutions once all of its revisions are yanked.
    const auto yanked = registry::set_yanked(kEntries, *Version::parse("1.0.0"), true);
    REQUIRE_OK(yanked);
    const auto after = registry::parse_index_file(*yanked, "fmt", "test");
    REQUIRE_OK(after);
    CHECK(registry::current_revisions(*after)[0].yanked);
    CHECK(!registry::current_revisions(*after)[1].yanked);
    CHECK_EQ(std::ranges::count(*after, true, &registry::IndexVersion::yanked), 3);
}

TEST_CASE("revisions: an index has one per version, and finds the others") {
    TempDir dir;
    REQUIRE_OK(fs::write_file(dir.path / "config.toml", "dl = \"archives/{name}-{version}.tar.gz\"\n"));
    REQUIRE_OK(fs::write_file(dir.path / registry::index_path("fmt"), kEntries));
    auto index = registry::Index::open(dir.path.string());
    REQUIRE_OK(index);
    const auto versions = index->versions("fmt");
    REQUIRE_OK(versions);
    REQUIRE((*versions)->size() == 2);
    CHECK_EQ((**versions)[0].revision, 2);
    const auto first = index->find("fmt", "1.0.0", 1);
    REQUIRE_OK(first);
    REQUIRE(*first != nullptr);
    CHECK_EQ((*first)->options.at("A"), std::string{"1"});
    const auto none = index->find("fmt", "1.0.0", 9);
    REQUIRE_OK(none);
    CHECK(*none == nullptr);
    // The website shows one row per version.
    const auto packages = registry::collect_packages(dir.path);
    REQUIRE_OK(packages);
    REQUIRE(packages->size() == 1);
    CHECK_EQ(packages->front().versions.size(), std::size_t{2});
    CHECK_EQ(packages->front().revisions.size(), std::size_t{4});
}

TEST_CASE("revisions: cx.lock") {
    Lockfile lock;
    lock.packages.push_back({.name = "a", .version = "1.0.0", .source = "registry+x"});
    CHECK(serialize_lockfile(lock).contains("\nversion = 2\n"));
    CHECK(!serialize_lockfile(lock).contains("revision"));
    lock.packages.push_back({.name = "b", .version = "1.0.0", .revision = 2, .source = "registry+x"});
    const auto text = serialize_lockfile(lock);
    // An older cx would ignore the revision and build something else, so it must not read this.
    CHECK(text.contains("\nversion = 3\n"));
    CHECK(text.contains("version = \"1.0.0\"\nrevision = 2\n"));
    const auto parsed = parse_lockfile_text(text);
    REQUIRE_OK(parsed);
    CHECK(*parsed == lock);
    CHECK_ERR(parse_lockfile_text("version = 3\n[[package]]\nname = \"b\"\nversion = \"1.0.0\"\nsource = \"x\"\n"
                                  "revision = 0\n"));
    CHECK_ERR(parse_lockfile_text("version = 4\n"));
    // A merge takes the later revision.
    Lockfile theirs = lock;
    theirs.packages[1].revision = 3;
    const auto merged = merge_lockfiles(lock, theirs, std::nullopt);
    CHECK_EQ(merged.merged.find("b")->revision, 3);
    CHECK(merged.conflicts.empty());
}

TEST_CASE("revisions: resolving keeps the locked one, and a cooldown holds back a repair") {
    TempDir cache;
    const ScopedEnv home{"CX_HOME", cache.path.string()};
    TempDir dir;
    const auto index = dir.path / "index";
    const auto archive =
        archive::tar({{.path = "fmt-1.0.0/cx.toml", .content = "[package]\nname = \"fmt\"\nversion = \"1.0.0\"\n"}})
            .transform([](const std::string& tar) { return archive::gzip(tar); });
    REQUIRE_OK(archive);
    REQUIRE_OK(fs::write_file(index / "archives" / "fmt-1.0.0.tar.gz", *archive));
    REQUIRE_OK(fs::write_file(index / "config.toml", "dl = \"archives/{name}-{version}.tar.gz\"\n"));
    const std::string note = "repaired\n";
    REQUIRE_OK(fs::write_file(index / "overlays" / "fmt" / "1.0.0~2" / "NOTE", note));
    const auto entry = std::format("[[version]]\nversion = \"1.0.0\"\nbuild = \"cx\"\nchecksum = \"sha256:{}\"\n",
                                   sha256_hex(*archive));
    const auto first = entry + "published = \"2026-11-01T00:00:00Z\"\n";
    REQUIRE_OK(fs::write_file(index / registry::index_path("fmt"), first));
    const ScopedEnv url{"CX_REGISTRY", index.string()};
    REQUIRE_OK(fs::write_file(dir.path / "app" / "cx.toml",
                              "[package]\nname = \"app\"\nversion = \"0.1.0\"\n\n[dependencies]\nfmt = \"^1\"\n"));
    const auto manifest = load_manifest(dir.path / "app");
    REQUIRE_OK(manifest);
    const auto resolved = [&](const ResolveOptions& options) -> std::string {
        const auto resolution = resolve(*manifest, options);
        if (!resolution) {
            return "error: " + resolution.error().message();
        }
        const bool repaired = fs::exists(resolution->packages.front().source_dir / "NOTE");
        return std::format("{} {}", resolution->lockfile.find("fmt")->revision, repaired ? "repaired" : "original");
    };
    const auto now = *time::parse_rfc3339("2026-12-01");
    CHECK_EQ(resolved({.now = now}), std::string{"1 original"});

    // Repaired yesterday: the lockfile keeps what it has, and so does `cx update` during a cooldown.
    REQUIRE_OK(fs::write_file(index / registry::index_path("fmt"),
                              std::format("{}\n{}revision = 2\npublished = \"2026-11-30T00:00:00Z\"\n"
                                          "[version.overlay]\nNOTE = \"sha256:{}\"\n",
                                          first, entry, sha256_hex(note))));
    CHECK_EQ(resolved({.now = now}), std::string{"1 original"});
    const ResolverTime week{.seconds = 7 * 86400, .text = "7d"};
    CHECK_EQ(resolved({.update = true, .cooldown = week, .now = now}), std::string{"1 original"});
    CHECK_EQ(resolved({.update = true, .now = now}), std::string{"2 repaired"});
    // Now it is what the lockfile has.
    CHECK_EQ(resolved({.locked = true, .now = now}), std::string{"2 repaired"});
    CHECK_EQ(resolved({.update = true, .cooldown = week, .now = now}), std::string{"2 repaired"});
}

TEST_CASE("revisions: cx index revise and lint") {
    TempDir dir;
    REQUIRE_OK(fs::write_file(dir.path / "config.toml", "dl = \"\"\n"));
    const std::string extra = "add_library(a a.c)\n";
    const auto entry = std::format("[[version]]\nversion = \"1.0.0\"\ndescription = \"A\"\nlicense = \"MIT\"\n"
                                   "build = \"cmake\"\nchecksum = \"sha256:{}\"\npublished = \"2026-01-01T00:00:00Z\"\n"
                                   "targets = [\"a::a\"]\n\n[version.overlay]\n\"CMakeLists.txt\" = \"sha256:{}\"\n",
                                   std::string(64, '0'), sha256_hex(extra));
    REQUIRE_OK(fs::write_file(dir.path / registry::index_path("alpha"), entry));
    REQUIRE_OK(fs::write_file(dir.path / "overlays" / "alpha" / "1.0.0" / "CMakeLists.txt", extra));
    const auto revision = index_tools::revise(dir.path, "alpha", std::nullopt);
    REQUIRE_OK(revision);
    CHECK_EQ(*revision, 2);
    const auto text = fs::read_file(dir.path / registry::index_path("alpha"));
    REQUIRE_OK(text);
    CHECK(text->starts_with(entry)); // what was published stays, byte for byte
    CHECK(fs::exists(dir.path / "overlays" / "alpha" / "1.0.0~2" / "CMakeLists.txt"));
    const auto problems = index_tools::lint(dir.path, std::nullopt);
    REQUIRE_OK(problems);
    CHECK(problems->empty());
    const auto third = index_tools::revise(dir.path, "alpha", "1.0.0");
    REQUIRE_OK(third);
    CHECK_EQ(*third, 3);
    CHECK_ERR(index_tools::revise(dir.path, "alpha", "2.0.0"));
    CHECK_ERR(index_tools::revise(dir.path, "beta", std::nullopt));
    // Two entries of one revision: cx would only see one of them.
    REQUIRE_OK(fs::write_file(dir.path / registry::index_path("alpha"), entry + "\n" + entry));
    const auto twice = index_tools::lint(dir.path, std::nullopt);
    REQUIRE_OK(twice);
    REQUIRE(twice->size() == 1);
    CHECK_EQ(twice->front().rule, std::string{"duplicate-version"});
}

TEST_CASE("file list: reading and writing") {
    const registry::FileList list{.created = 1795996800,
                                  .expires = 1795996800 + 86400,
                                  .files = {{"config.toml", "sha256:aa"}, {"fm/t/fmt", "sha256:bb"}}};
    const auto parsed = registry::parse_file_list(registry::serialize_file_list(list), "files.toml");
    REQUIRE_OK(parsed);
    CHECK(*parsed == list);
    for (const auto* bad : {"", "[files]\n", "created = \"2026-01-01T00:00:00Z\"\n", "created = \"soon\"\n[files]\n",
                            "created = 5\n[files]\n", "created = \"2026-01-01T00:00:00Z\"\n[files]\na = \"md5:1\"\n"}) {
        CHECK_ERR(registry::parse_file_list(bad, "files.toml"));
    }
}

TEST_CASE("file list: old copies, missing files and expired lists are refused") {
    SignedIndex index;
    const auto now = time::system_now();
    const auto old = *index.storage.read(index.package);
    const auto old_signature = *index.storage.read(index.package + ".sig");
    // An index without a list works as before.
    CHECK_EQ(index.versions(), std::string{"1"});
    REQUIRE_OK(index.list(now - 10, 3600));
    CHECK_EQ(index.versions(), std::string{"1"});
    CHECK_EQ(index.versions("nothing"), std::string{"0"});

    // Yanked in a new version of the file; then somebody serves the old one, whose signature is still valid.
    index.put(index.package, *old + "yanked = true\n");
    REQUIRE_OK(registry::update_file_list(index.storage, {index.package}, index.key, now - 5));
    CHECK_EQ(index.versions(), std::string{"1"});
    REQUIRE_OK(index.storage.write(index.package, *old));
    REQUIRE_OK(index.storage.write(index.package + ".sig", *old_signature));
    CHECK(index.versions().contains("isn't the one its signed list (`files.toml`) names"));
    // Another signed file in its place, and none at all.
    index.put(index.package, "dl = \"archives/{name}-{version}.tar.gz\"\n");
    CHECK(index.versions().contains("isn't the one"));
    REQUIRE_OK(fs::remove_file(index.dir.path / index.package));
    CHECK(index.versions().contains("is missing, but its signed list"));
    // A file the list doesn't name isn't there for cx.
    index.put(registry::index_path("extra"), "[[version]]\nversion = \"1.0.0\"\n");
    CHECK_EQ(index.versions("extra"), std::string{"0"});

    // The old list with the old file: the newer list that cx has seen still counts.
    index.put(index.package, *old);
    REQUIRE_OK(index.list(now - 10, 3600));
    CHECK(index.versions().contains("isn't the one"));
    // No list any more.
    REQUIRE_OK(fs::remove_file(index.dir.path / "files.toml"));
    CHECK(index.versions().contains("has no signed list of its files (`files.toml`) any more"));
    // Expired.
    REQUIRE_OK(index.list(now, -1));
    CHECK(index.versions().contains("and that expired on"));
    REQUIRE_OK(index.list(now + 1, 3600));
    CHECK_EQ(index.versions(), std::string{"1"});
    // From the future: cx must not remember it, or no real list would count any more.
    REQUIRE_OK(index.list(now + 3 * 86400));
    CHECK(index.versions().contains("which is in the future"));
    REQUIRE_OK(index.list(now + 2, 3600));
    CHECK_EQ(index.versions(), std::string{"1"});
    // Changed without the key.
    const auto text = *index.storage.read("files.toml");
    REQUIRE_OK(index.storage.write("files.toml", *text + "\"x\" = \"sha256:00\"\n"));
    CHECK(index.versions().contains("doesn't match any trusted key"));
}

TEST_CASE("file list: updates keep how long it is valid, and a new key in config.toml signs it") {
    SignedIndex index;
    REQUIRE_OK(registry::update_file_list(index.storage, {index.package}, index.key, 1000));
    CHECK(!fs::exists(index.dir.path / "files.toml")); // only an index that has one
    REQUIRE_OK(index.list(1000, 500));
    REQUIRE_OK(registry::update_file_list(index.storage, {index.package, "gone"}, index.key, 2000));
    const auto list = registry::load_file_list(index.storage, index.key);
    REQUIRE_OK(list);
    REQUIRE(list->has_value());
    CHECK_EQ((*list)->created, std::int64_t{2000});
    CHECK_EQ((*list)->expires, std::optional<std::int64_t>{2500});
    CHECK_EQ((*list)->files.size(), std::size_t{2});
    // Within the same second, the later one is still the newer one.
    REQUIRE_OK(registry::update_file_list(index.storage, {index.package}, index.key, 2000));
    const auto newer = registry::load_file_list(index.storage, index.key);
    REQUIRE_OK(newer);
    REQUIRE(newer->has_value());
    CHECK_EQ((*newer)->created, std::int64_t{2001});
    const auto other = signing::generate();
    CHECK_ERR(registry::load_file_list(index.storage, other));
    CHECK_ERR(registry::update_file_list(index.storage, {index.package}, other, 2000));

    // config.toml, signed with the known key, names the one that signs the rest from now on.
    index.put("config.toml", std::format("dl = \"archives/{{name}}-{{version}}.tar.gz\"\nkeys = [\"{}\"]\n",
                                         signing::format_public_key(signing::public_key(other))));
    REQUIRE_OK(registry::write_file_list(index.storage, {"config.toml", index.package}, other, time::system_now(),
                                         std::nullopt));
    CHECK_EQ(index.versions(), std::string{"1"});
}

TEST_CASE("file list: `signed-list` and the public index require one") {
    const auto layer = [](std::string_view text) {
        return config::Layer{.origin = "test", .table = *toml::parse(text)};
    };
    const auto c = config::merge({layer("[registries.corp]\nindex = \"https://a.example\"\nsigned-list = true\n"
                                        "[registries.other]\nindex = \"https://b.example\"\n")});
    REQUIRE_OK(c);
    CHECK(c->requires_signed_list("corp"));
    CHECK(!c->requires_signed_list("other"));
    CHECK_ERR(config::merge({layer("[registries.corp]\nindex = \"https://a.example\"\nsigned-list = \"yes\"\n")}));
    CHECK_OK(config::check_key("registries.corp.signed-list"));
}

TEST_CASE("file list: cx-registry writes, updates and renews it") {
    SignedIndex index;
    REQUIRE_OK(index.storage.write(registry::index_path("theirs"), "[[version]]\nversion = \"1.0.0\"\n"));
    REQUIRE_OK(index.storage.write(registry::index_path("theirs") + ".sig", "ed25519:AAAA\n"));
    REQUIRE_OK(fs::write_file(
        index.dir.path / ".cx-registry" / "tokens.toml",
        registry::server::format_tokens({{.name = "y", .sha256 = sha256_hex("t"), .scopes = {"yank"}}})));
    auto server =
        registry::server::Registry::open({.root = index.dir.path, .tokens_file = {}, .signing_key = index.key});
    REQUIRE_OK(server);
    const auto now = time::system_now();
    REQUIRE_OK(server->renew_file_list(now - 100));
    auto list = registry::load_file_list(index.storage, index.key);
    REQUIRE_OK(list);
    REQUIRE(list->has_value());
    CHECK_EQ((*list)->files.size(), std::size_t{2}); // not the file with somebody else's signature
    REQUIRE((*list)->expires.has_value());
    CHECK(index.versions() == "1");

    const auto before = (*list)->files.at(index.package);
    registry::server::HttpRequest yank{
        .method = "PUT", .target = "/api/v1/packages/fmt/1.0.0/yank", .headers = {}, .body = {}};
    yank.headers.emplace("authorization", "Bearer t");
    CHECK_EQ(server->handle(yank).status, 200);
    list = registry::load_file_list(index.storage, index.key);
    REQUIRE_OK(list);
    REQUIRE(list->has_value());
    CHECK((*list)->files.at(index.package) != before);
    CHECK((*list)->files.contains("search.toml"));
    CHECK_EQ(index.versions(), std::string{"1"});

    // Renewed: the same files, valid for longer.
    const auto files = (*list)->files;
    REQUIRE_OK(server->renew_file_list(now + 1000));
    list = registry::load_file_list(index.storage, index.key);
    REQUIRE_OK(list);
    REQUIRE(list->has_value());
    CHECK((*list)->files == files);
    CHECK_EQ((*list)->created, now + 1000);
}
