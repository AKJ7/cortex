/**
 * @file test_prebuilt.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests of prebuilt binaries in a registry: `[[version.binary]]`, choosing one, unpacking it and publishing it.
 */
#include "test.hpp"

#include "cx/buildsys/cache.hpp"
#include "cx/commands/dist.hpp"
#include "cx/commands/self_update.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/binary.hpp"
#include "cx/registry/index.hpp"
#include "cx/registry/publish.hpp"
#include "cx/registry/server.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/time.hpp"

#include <filesystem>
#include <format>
#include <random>
#include <string>
#include <system_error>
#include <vector>

using namespace cx;
using namespace cx::registry;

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

void put_le32(std::string& out, std::size_t value) {
    for (int i = 0; i < 4; ++i) {
        out += static_cast<char>((value >> (8 * i)) & 0xFFU);
    }
}

/** An upload: the entry, the archive, then (path, bytes) for each binary. */
std::string upload_body(std::string_view entry, std::string_view archive,
                        const std::vector<std::pair<std::string, std::string>>& binaries = {}) {
    std::string body;
    for (const auto part : {entry, archive}) {
        put_le32(body, part.size());
        body += part;
    }
    for (const auto& [path, bytes] : binaries) {
        put_le32(body, path.size());
        body += path;
        put_le32(body, bytes.size());
        body += bytes;
    }
    return body;
}

IndexBinary binary(std::string platform) {
    return {.platform = std::move(platform), .url = "u", .checksum = "sha256:00", .bins = {"tool"}};
}

/** A `cx dist` archive of one program. */
std::string tool_archive(std::string_view platform, std::string_view program = "tool") {
    return *dist::pack(
        {{.path = std::format("bin/{}", program), .content = "#!/bin/sh\necho prebuilt\n", .executable = true}},
        std::format("tool-1.0.0-{}", platform), false, 0);
}

} // namespace

TEST_CASE("prebuilt: [[version.binary]] round-trips through the index reader") {
    const auto text = "[[version]]\nversion = \"1.0.0\"\nchecksum = \"sha256:00\"\n\n[[version.binary]]\n"
                      "platform = \"linux-x86_64\"\nurl = \"binaries/tool/1.0.0/tool-1.0.0-linux-x86_64.tar.gz\"\n"
                      "checksum = \"sha256:ab\"\nbins = [\"tool\", \"helper\"]\n\n[[version.binary]]\n"
                      "platform = \"aarch64-apple-darwin\"\nurl = \"https://example.com/t.tar.gz\"\n"
                      "checksum = \"sha256:cd\"\nbins = [\"tool\"]\n";
    const auto parsed = parse_index_file(text, "tool", "test");
    REQUIRE_OK(parsed);
    REQUIRE(parsed->size() == 1);
    const auto& binaries = parsed->front().binaries;
    REQUIRE(binaries.size() == 2);
    CHECK_EQ(binaries[0].platform, "linux-x86_64");
    CHECK_EQ(binaries[0].bins, (std::vector<std::string>{"tool", "helper"}));
    CHECK_EQ(binaries[1].url, "https://example.com/t.tar.gz");
    const auto again = parse_index_file(serialize_index_version(parsed->front()), "tool", "test");
    REQUIRE_OK(again);
    CHECK_EQ(serialize_index_version(again->front()), serialize_index_version(parsed->front()));
    // Every field is needed, and a platform appears once.
    const auto missing =
        parse_index_file("[[version]]\nversion = \"1.0.0\"\n[[version.binary]]\nplatform = \"x\"\n", "tool", "test");
    REQUIRE(!missing);
    CHECK(missing.error().message().contains("needs `platform`, `url`"));
    const auto twice = parse_index_file(
        "[[version]]\nversion = \"1.0.0\"\n[[version.binary]]\nplatform = \"x\"\nurl = \"a\"\nchecksum = \"sha256:0\"\n"
        "bins = [\"t\"]\n[[version.binary]]\nplatform = \"x\"\nurl = \"b\"\nchecksum = \"sha256:0\"\nbins = [\"t\"]\n",
        "tool", "test");
    REQUIRE(!twice);
    CHECK(twice.error().message().contains("two `[[version.binary]]` entries for `x`"));
}

TEST_CASE("prebuilt: choosing the binary for a machine") {
    const Machine linux{.platform = "linux-x86_64", .arch = "x86_64", .os = "linux"};
    // The machine's own platform first.
    auto picked = pick_binary({binary("x86_64-unknown-linux-musl"), binary("linux-x86_64")}, linux);
    REQUIRE(picked.has_value());
    CHECK_EQ(picked->platform, "linux-x86_64");
    // Else a triple for it, statically linked first.
    picked = pick_binary(
        {binary("x86_64-unknown-linux-gnu"), binary("x86_64-unknown-linux-musl"), binary("aarch64-unknown-linux-musl")},
        linux);
    REQUIRE(picked.has_value());
    CHECK_EQ(picked->platform, "x86_64-unknown-linux-musl");
    picked = pick_binary({binary("x86_64-unknown-linux-gnu")}, linux);
    REQUIRE(picked.has_value());
    CHECK_EQ(picked->platform, "x86_64-unknown-linux-gnu");
    // Nothing for another architecture or system.
    CHECK(!pick_binary({binary("aarch64-unknown-linux-gnu"), binary("x86_64-pc-windows-msvc"), binary("macos-x86_64")},
                       linux));
    const Machine mac{.platform = "macos-aarch64", .arch = "aarch64", .os = "macos"};
    picked = pick_binary({binary("arm64-apple-darwin")}, mac);
    REQUIRE(picked.has_value());
    CHECK_EQ(picked->platform, "arm64-apple-darwin");
    CHECK(!this_machine().arch.empty());
}

TEST_CASE("prebuilt: unpacking checks the checksum and finds the programs") {
    TempDir dir;
    const auto root = dir.path / "index";
    REQUIRE_OK(fs::write_file(root / "config.toml", "dl = \"archives/{name}-{version}.tar.gz\"\n"));
    const auto archive = tool_archive("linux-x86_64");
    REQUIRE_OK(fs::write_file(root / "binaries" / "tool.tar.gz", archive));
    auto index = Index::open(root.string());
    REQUIRE_OK(index);
    IndexBinary good{.platform = "linux-x86_64",
                     .url = "binaries/tool.tar.gz",
                     .checksum = "sha256:" + sha256_hex(archive),
                     .bins = {"tool"}};
    CHECK_EQ(index->binary_location(good), (root / "binaries" / "tool.tar.gz").string());
    const auto programs = unpack_binary(*index, good, dir.path / "out");
    REQUIRE_OK(programs);
    REQUIRE(programs->size() == 1);
    CHECK_EQ(programs->front().filename().string(), "tool");
    CHECK_EQ(programs->front().parent_path().filename().string(), "bin");
    auto wrong = good;
    wrong.checksum = "sha256:" + sha256_hex("something else");
    const auto refused = unpack_binary(*index, wrong, dir.path / "out2");
    REQUIRE(!refused);
    CHECK(refused.error().message().contains("but the index says"));
    auto absent = good;
    absent.bins = {"other"};
    const auto missing = unpack_binary(*index, absent, dir.path / "out3");
    REQUIRE(!missing);
    CHECK(missing.error().message().contains("has no program `other`"));
}

TEST_CASE("prebuilt: cx dist's output becomes index entries, and registries store them") {
    TempDir dir;
    const auto out = dir.path / "dist";
    const auto archive = tool_archive("linux-x86_64");
    REQUIRE_OK(fs::write_file(out / "tool-1.0.0-linux-x86_64.tar.gz", archive));
    const auto release = dist::scan(out, "tool", Version{1, 0, 0, {}, {}});
    REQUIRE_OK(release);
    REQUIRE_OK(fs::write_file(out / dist::kManifestFile, self_update::format_release(*release)));
    const auto found = dist_binaries(out, "tool", "1.0.0", {"tool"});
    REQUIRE_OK(found);
    REQUIRE(found->first.size() == 1);
    CHECK_EQ(found->first.front().url, "binaries/tool/1.0.0/tool-1.0.0-linux-x86_64.tar.gz");
    CHECK_EQ(found->first.front().checksum, "sha256:" + sha256_hex(archive));
    CHECK_EQ(found->second.front().bytes, archive);
    CHECK_OK(check_binary_url(found->first.front(), "tool", "1.0.0"));
    CHECK_ERR(check_binary_url(found->first.front(), "tool", "2.0.0"));
    CHECK_ERR(check_binary_url({.platform = "x", .url = "https://elsewhere/t.tar.gz", .checksum = "", .bins = {}},
                               "tool", "1.0.0"));
    CHECK_ERR(check_binary_url({.platform = "x", .url = "binaries/tool/1.0.0/../x", .checksum = "", .bins = {}}, "tool",
                               "1.0.0"));
    const auto other_version = dist_binaries(out, "tool", "2.0.0", {"tool"});
    REQUIRE(!other_version);
    CHECK(other_version.error().message().contains("is for version 1.0.0, but the package is 2.0.0"));
    REQUIRE_OK(fs::write_file(out / "tool-1.0.0-linux-x86_64.tar.gz", "changed"));
    CHECK_ERR(dist_binaries(out, "tool", "1.0.0", {"tool"}));
}

TEST_CASE("prebuilt: cx-registry stores uploaded binaries and records the publication time itself") {
    TempDir dir;
    const auto root = dir.path / "index";
    REQUIRE_OK(fs::write_file(root / "config.toml", "dl = \"archives/{name}-{version}.tar.gz\"\napi = \"api\"\n"));
    const std::string token = "pub-token";
    REQUIRE_OK(fs::write_file(
        root / ".cx-registry" / "tokens.toml",
        server::format_tokens({{.name = "pub", .sha256 = sha256_hex(token), .scopes = {"publish"}, .packages = {}}})));
    auto opened = server::Registry::open({.root = root, .tokens_file = {}});
    REQUIRE_OK(opened);
    auto& reg = *opened;
    const auto src = dir.path / "tool";
    REQUIRE_OK(fs::write_file(src / "cx.toml", "[package]\nname = \"tool\"\nversion = \"1.0.0\"\ndescription = \"d\"\n"
                                               "license = \"MIT\"\n"));
    REQUIRE_OK(fs::write_file(src / "src" / "main.cpp", "int main() {}\n"));
    auto manifest = load_manifest(src);
    REQUIRE_OK(manifest);
    auto source = build_archive(*manifest, src / "target");
    REQUIRE_OK(source);
    auto entry = make_index_entry(*manifest, source->checksum, "x", [](const std::optional<std::string>&) {
        return Result<std::string>{std::string{"x"}};
    });
    REQUIRE_OK(entry);
    const auto binary = tool_archive("linux-x86_64");
    const std::string path = "binaries/tool/1.0.0/tool-1.0.0-linux-x86_64.tar.gz";
    entry->binaries = {
        {.platform = "linux-x86_64", .url = path, .checksum = "sha256:" + sha256_hex(binary), .bins = {"tool"}}};
    // A publication time sent by the client is replaced.
    entry->published = *time::parse_rfc3339("2001-01-01");
    const auto put = [&](std::string body) {
        return reg.handle({.method = "PUT",
                           .target = "/api/v1/packages/tool/1.0.0",
                           .headers = {{"authorization", "Bearer " + token}},
                           .body = std::move(body)});
    };
    const auto text = serialize_index_version(*entry);
    // Listed but not uploaded, uploaded but tampered, uploaded but not listed: all refused.
    CHECK_EQ(put(upload_body(text, source->bytes)).status, 400);
    CHECK_EQ(put(upload_body(text, source->bytes, {{path, binary + "x"}})).status, 400);
    CHECK_EQ(put(upload_body(text, source->bytes, {{path, binary}, {path + ".extra", binary}})).status, 400);
    CHECK_EQ(put(upload_body(text, source->bytes, {{path, binary}}) + "x").status, 400);
    CHECK(!fs::exists(root / path));
    // What `cx publish --binaries` sends.
    auto with_binaries = *source;
    with_binaries.binaries = {{.path = path, .bytes = binary}};
    CHECK_EQ(registry::upload_body(text, with_binaries), upload_body(text, source->bytes, {{path, binary}}));
    const auto published = put(registry::upload_body(text, with_binaries));
    CHECK_EQ(published.status, 201);
    CHECK_EQ(fs::read_file(root / path).value_or(""), binary);
    const auto index_text = fs::read_file(root / index_path("tool"));
    REQUIRE_OK(index_text);
    CHECK(index_text->contains("[[version.binary]]\nplatform = \"linux-x86_64\""));
    CHECK(!index_text->contains("published = \"2001-01-01"));
    CHECK(index_text->contains("published = \"20"));
}

TEST_CASE("prebuilt: cx x's cache kind") {
    CHECK_EQ(cache::to_string(cache::Kind::Runs), "runs");
    CHECK(cache::parse_kind("runs").has_value());
}
