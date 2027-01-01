/**
 * @file test_publish.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for package archives and index entries.
 */
#include "test.hpp"

#include "cx/formats/archive.hpp"
#include "cx/formats/deflate.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/zip.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/index.hpp"
#include "cx/registry/publish.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <map>
#include <random>
#include <string>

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

Result<Manifest> package(const TempDir& dir, std::string_view extra = "") {
    for (const auto* file : {"include/p/p.hpp", "src/p.cpp", "tests/t.cpp", "README.md", "LICENSE-MIT", "notes.txt",
                             "data/big.bin", "data/small.txt", "target/debug/junk", ".git/HEAD", "tools/gen/main.cpp",
                             "tools/gen/util.cpp", "src/generated/skip.cpp"}) {
        (void)fs::write_file(dir.path / file, std::string{file} + "\n");
    }
    return fs::write_file(dir.path / "cx.toml",
                          std::format("[package]\nname = \"p\"\nversion = \"1.2.0\"\n{}\n[[bin]]\nname = \"gen\"\n"
                                      "path = \"tools/gen/main.cpp\"\n",
                                      extra))
        .and_then([&] { return load_manifest(dir.path); });
}

} // namespace

TEST_CASE("archive: crc32 and gzip framing") {
    CHECK_EQ(archive::crc32("123456789"), 0xCBF43926U);
    CHECK_EQ(archive::crc32(""), 0U);
    const std::string big(200000, 'x');
    const auto gz = archive::gzip(big);
    CHECK_EQ(static_cast<unsigned char>(gz[0]), 0x1fU);
    CHECK_EQ(static_cast<unsigned char>(gz[1]), 0x8bU);
    CHECK(gz.size() < 2000u); // compressed now
    const auto body = zip::inflate(std::string_view{gz}.substr(10, gz.size() - 18));
    REQUIRE_OK(body);
    CHECK(*body == big);
}

TEST_CASE("deflate: round trips through the inflater") {
    std::mt19937 random{42}; // fixed seed: the same inputs every run
    std::vector<std::string> inputs{"", "a", "abcabcabcabcabc", std::string(70000, '\0')};
    std::string text;
    for (int i = 0; i < 4000; ++i) {
        text += std::format("line {} of a source file with some repetition {}\n", i % 97, i % 13);
    }
    inputs.push_back(text);
    std::string noise;
    for (int i = 0; i < 100000; ++i) {
        noise += static_cast<char>(random() & 0xFFU);
    }
    inputs.push_back(noise);
    std::string mixed = noise.substr(0, 40000) + text + noise.substr(0, 40000); // matches far back
    inputs.push_back(mixed);
    for (const auto& input : inputs) {
        const auto compressed = deflate::compress(input);
        const auto back = zip::inflate(compressed);
        REQUIRE_OK(back);
        CHECK(*back == input);
        CHECK_EQ(deflate::compress(input), compressed); // deterministic
    }
    CHECK(deflate::compress(text).size() * 5 < text.size());
    CHECK(deflate::compress(noise).size() < noise.size() + noise.size() / 100); // stored, barely larger
    // A golden checksum, so output changes are deliberate (they change package checksums).
    CHECK_EQ(sha256_hex(deflate::compress(text)), "200cb0f2ab5c69036c7c684dd921539d4451538a4430f44bff2e4da928e93a82");
}

TEST_CASE("archive: tar headers") {
    const auto tarball = archive::tar({{.path = "b/file.txt", .content = "hello"}, {.path = "a.txt", .content = ""}});
    REQUIRE_OK(tarball);
    CHECK_EQ(tarball->size(), 512u * 2 + 512u + 512u * 2); // two headers, one data block, end marker
    CHECK_EQ(tarball->substr(0, 5), "a.txt");               // sorted
    CHECK_EQ(tarball->substr(257, 5), "ustar");
    const std::string long_name = std::string(120, 'd') + "/" + std::string(90, 'f');
    const auto split = archive::tar({{.path = long_name, .content = "x"}});
    REQUIRE_OK(split);
    CHECK_EQ(split->substr(345, 120), std::string(120, 'd')); // prefix field
    CHECK_ERR(archive::tar({{.path = std::string(300, 'x'), .content = ""}}));
}

TEST_CASE("publish: globs") {
    using fs::glob_match;
    CHECK(glob_match("*.txt", "a.txt"));
    CHECK(!glob_match("*.txt", "dir/a.txt"));
    CHECK(glob_match("**/*.txt", "dir/sub/a.txt"));
    CHECK(glob_match("**/*.txt", "a.txt"));
    CHECK(glob_match("data/**", "data/x/y.bin"));
    CHECK(glob_match("data", "data/x/y.bin"));
    CHECK(glob_match("data/", "data/x"));
    CHECK(!glob_match("data", "database/x"));
    CHECK(glob_match("src/?.cpp", "src/a.cpp"));
    CHECK(!glob_match("src/?.cpp", "src/ab.cpp"));
    CHECK(glob_match("a/**/b", "a/b"));
    CHECK(glob_match("a/**/b", "a/x/y/b"));
    CHECK(!glob_match("a/**/b", "a/xb"));
}

TEST_CASE("publish: which files are packaged") {
    TempDir dir;
    const auto m = package(dir, "include = [\"data/small.txt\"]\nexclude = [\"src/generated\"]\n");
    REQUIRE_OK(m);
    const auto files = registry::package_files(*m);
    REQUIRE_OK(files);
    CHECK(*files == std::vector<std::string>{"LICENSE-MIT", "README.md", "cx.toml", "data/small.txt",
                                             "include/p/p.hpp", "src/p.cpp", "tests/t.cpp", "tools/gen/main.cpp",
                                             "tools/gen/util.cpp"});
}

TEST_CASE("publish: archives are reproducible") {
    TempDir dir;
    const auto m = package(dir);
    REQUIRE_OK(m);
    const auto first = registry::build_archive(*m, m->target_dir());
    REQUIRE_OK(first);
    // Touching files (new mtimes) must not change the bytes.
    (void)fs::write_file(dir.path / "src/p.cpp", "src/p.cpp\n");
    const auto second = registry::build_archive(*m, m->target_dir());
    REQUIRE_OK(second);
    CHECK(first->bytes == second->bytes);
    CHECK_EQ(first->checksum, second->checksum);
    CHECK(first->checksum.starts_with("sha256:"));
    CHECK_EQ(first->path, dir.path / "target" / "package" / "p-1.2.0.tar.gz");
}

TEST_CASE("publish: index entries round-trip through the reader") {
    TempDir dir;
    const auto m = package(dir, R"(description = "d"
license = "MIT"

[dependencies]
fmt = "^11"
opt = { version = "^2", optional = true, features = ["x"], default-features = false }
zlib = { system = true }

[features]
default = ["std"]
std = []
)");
    REQUIRE_OK(m);
    CHECK_OK(registry::check_publishable(*m));
    const auto url_of = [](const std::optional<std::string>&) -> Result<std::string> { return std::string{"R"}; };
    const auto entry = registry::make_index_entry(*m, "sha256:abc", "R", url_of);
    REQUIRE_OK(entry);
    CHECK_EQ(entry->dependencies.size(), 2u); // system dependencies stay out of the index
    const auto text = registry::serialize_index_version(*entry);
    const auto parsed = registry::parse_index_file(text, "p", "test");
    REQUIRE_OK(parsed);
    REQUIRE(parsed->size() == 1u);
    const auto& v = parsed->front();
    CHECK_EQ(v.version.to_string(), "1.2.0");
    CHECK_EQ(v.checksum, "sha256:abc");
    CHECK(v.cx_package);
    CHECK_EQ(v.language, std::optional<std::string>{"c++"}); // standards in resolution
    CHECK_EQ(v.standard, std::optional<int>{23});
    CHECK_EQ(v.cx_version, std::optional<std::string>{"1.0"}); // the minimum cx version: nothing newer is used
    CHECK(v.features == entry->features);
    REQUIRE(v.dependencies.size() == 2u);
    CHECK_EQ(v.dependencies[1].name, "opt");
    CHECK(v.dependencies[1].optional);
    CHECK(!v.dependencies[1].default_features);
    CHECK(v.dependencies[1].features == std::vector<std::string>{"x"});
    CHECK_EQ(registry::serialize_index_version(v), text);
    // What the public headers need, when it's less than what the package compiles with.
    CHECK(!v.interface_standard.has_value());
    CHECK_EQ(v.public_standard(), std::optional<int>{23});
    auto older = *m;
    older.interface_standard = 17;
    const auto older_entry = registry::make_index_entry(older, "sha256:abc", "R", url_of);
    REQUIRE_OK(older_entry);
    const auto older_text = registry::serialize_index_version(*older_entry);
    CHECK(older_text.contains("interface-standard = 17\n"));
    const auto older_parsed = registry::parse_index_file(older_text, "p", "test");
    REQUIRE_OK(older_parsed);
    REQUIRE(older_parsed->size() == 1u);
    CHECK_EQ(older_parsed->front().standard, std::optional<int>{23});
    CHECK_EQ(older_parsed->front().public_standard(), std::optional<int>{17});
    // Packages that run their own code while building say so in the index.
    auto with_script = *entry;
    with_script.build_script = true;
    const auto reparsed = registry::parse_index_file(registry::serialize_index_version(with_script), "p", "test");
    REQUIRE_OK(reparsed);
    CHECK(reparsed->front().build_script);
    CHECK(!v.build_script);
}

TEST_CASE("index: upstream archives, options and overlays") {
    const std::string text = R"([[version]]
version = "11.1.4"
build = "cmake"
checksum = "sha256:aa"
targets = ["fmt::fmt"]
url = "https://github.com/fmtlib/fmt/releases/download/11.1.4/fmt-11.1.4.zip"
strip-prefix = "fmt-11.1.4"
options = { FMT_TEST = "OFF", FMT_DOC = false, FMT_LEVEL = 2 }

[version.overlay]
"CMakeLists.txt" = "sha256:bb"
"cmake/extra.cmake" = "sha256:cc"
)";
    const auto parsed = registry::parse_index_file(text, "fmt", "test");
    REQUIRE_OK(parsed);
    REQUIRE(parsed->size() == 1u);
    const auto& v = parsed->front();
    CHECK_EQ(v.url,
             std::optional<std::string>{"https://github.com/fmtlib/fmt/releases/download/11.1.4/fmt-11.1.4.zip"});
    CHECK_EQ(v.strip_prefix, std::optional<std::string>{"fmt-11.1.4"});
    CHECK(v.options ==
          (std::map<std::string, std::string>{{"FMT_DOC", "OFF"}, {"FMT_LEVEL", "2"}, {"FMT_TEST", "OFF"}}));
    CHECK(v.overlay ==
          (std::map<std::string, std::string>{{"CMakeLists.txt", "sha256:bb"}, {"cmake/extra.cmake", "sha256:cc"}}));
    // The writer keeps every field (cx vendor and cx-registry compare serialized entries).
    const auto again = registry::parse_index_file(registry::serialize_index_version(v), "fmt", "test");
    REQUIRE_OK(again);
    CHECK_EQ(registry::serialize_index_version(again->front()), registry::serialize_index_version(v));
    CHECK(again->front().options == v.options);
    CHECK(again->front().overlay == v.overlay);

    // An empty strip-prefix: the archive has no top directory.
    const auto flat = registry::parse_index_file("[[version]]\nversion = \"1.0.0\"\nstrip-prefix = \"\"\n", "x", "t");
    REQUIRE_OK(flat);
    CHECK_EQ(flat->front().strip_prefix, std::optional<std::string>{""});

    const auto bad = [](std::string_view fields) {
        return registry::parse_index_file(std::format("[[version]]\nversion = \"1.0.0\"\n{}\n", fields), "x", "t");
    };
    CHECK_ERR(bad("strip-prefix = \"../up\""));
    CHECK_ERR(bad("strip-prefix = \"/abs\""));
    CHECK_ERR(bad("url = \"\""));
    CHECK_ERR(bad("options = [\"A=B\"]"));
    CHECK_ERR(bad("options = { A = [1] }"));
    CHECK_ERR(bad("build = \"cmake\"\noverlay = { \"../x\" = \"sha256:aa\" }"));
    CHECK_ERR(bad("build = \"cmake\"\noverlay = { \"a//b\" = \"sha256:aa\" }"));
    CHECK_ERR(bad("build = \"cmake\"\noverlay = { \".cx-ok\" = \"sha256:aa\" }"));
    CHECK_ERR(bad("build = \"cmake\"\noverlay = { \"x.txt\" = \"md5:aa\" }"));
    // An overlay cx.toml makes the package native, which the entry must say.
    const auto wrong_kind = bad("build = \"cmake\"\noverlay = { \"cx.toml\" = \"sha256:aa\" }");
    REQUIRE(!wrong_kind.has_value());
    CHECK(wrong_kind.error().message().find("set `build = \"cx\"`") != std::string::npos);
    CHECK_OK(bad("build = \"cx\"\noverlay = { \"cx.toml\" = \"sha256:aa\" }"));
}

TEST_CASE("publish: what a registry package may not have") {
    TempDir dir;
    const auto url_of = [](const std::optional<std::string>& name) -> Result<std::string> {
        return name ? std::string{"OTHER"} : std::string{"R"};
    };
    const auto no_license = package(dir);
    REQUIRE_OK(no_license);
    CHECK_ERR(registry::check_publishable(*no_license));
    (void)fs::create_directories(dir.path / "dep");
    const auto path_dep = package(dir, "[dependencies]\ndep = { path = \"dep\" }\n");
    REQUIRE_OK(path_dep);
    const auto e = registry::make_index_entry(*path_dep, "", "R", url_of);
    REQUIRE(!e);
    CHECK(e.error().message().find("is a path dependency") != std::string::npos);
    const auto other = package(dir, "[dependencies]\ndep = { version = \"1\", registry = \"o\" }\n");
    REQUIRE_OK(other);
    CHECK_ERR(registry::make_index_entry(*other, "", "R", url_of));
}

TEST_CASE("publish: yanking edits one line") {
    const std::string text = "[[version]]\nversion = \"1.0.0\"\nchecksum = \"a\"\n\n"
                             "[[version]]\nversion = \"1.1.0\"\nchecksum = \"b\"\n\n[version.dependencies]\nx = \"1\"\n";
    const auto yanked = registry::set_yanked(text, *Version::parse("1.1.0"), true);
    REQUIRE_OK(yanked);
    CHECK(yanked->find("version = \"1.1.0\"\nyanked = true\nchecksum") != std::string::npos);
    CHECK(yanked->find("version = \"1.0.0\"\nchecksum") != std::string::npos);
    const auto undone = registry::set_yanked(*yanked, *Version::parse("1.1.0"), false);
    REQUIRE_OK(undone);
    CHECK(undone->find("yanked = false") != std::string::npos);
    const auto parsed = registry::parse_index_file(*yanked, "x", "test");
    REQUIRE_OK(parsed);
    CHECK(parsed->back().yanked);
    CHECK_ERR(registry::set_yanked(text, *Version::parse("2.0.0"), true));
}

TEST_CASE("publish: platform-specific and public dependencies") {
    TempDir dir;
    const auto m = package(dir, R"(description = "d"
license = "MIT"

[dependencies]
fmt = { version = "^11", public = true }

[target.'cfg(windows)'.dependencies]
wil = "^1"

[build-dependencies]
protoc = "^29"
)");
    REQUIRE_OK(m);
    const auto url_of = [](const std::optional<std::string>&) -> Result<std::string> { return std::string{"R"}; };
    const auto entry = registry::make_index_entry(*m, "sha256:abc", "R", url_of);
    REQUIRE_OK(entry);
    const auto text = registry::serialize_index_version(*entry);
    CHECK(text.find("wil = { version = \"^1\", target = \"cfg(windows)\" }") != std::string::npos);
    CHECK(text.find("fmt = \"^11\"") != std::string::npos);
    CHECK(text.find("protoc = { version = \"^29\", build = true }") != std::string::npos);
    const auto parsed = registry::parse_index_file(text, "p", "test");
    REQUIRE_OK(parsed);
    const auto& deps = parsed->front().dependencies;
    REQUIRE(deps.size() == 3u);
    CHECK(deps[1].build);
    CHECK(!deps[0].build);
    CHECK_EQ(deps[2].platform, std::optional<std::string>{"cfg(windows)"});
    CHECK(!deps[0].platform);

    const auto fmt = std::ranges::find(m->dependencies, "fmt", &Dependency::name);
    const auto inline_fmt = registry::inline_dependency(*fmt);
    REQUIRE_OK(inline_fmt);
    CHECK_EQ(*inline_fmt, "{ version = \"^11\", public = true }");
}

namespace {

Manifest member(std::string name, std::vector<std::string> dependencies) {
    Manifest m;
    m.name = std::move(name);
    m.version = "1.2.0";
    for (auto& dep : dependencies) {
        Dependency d;
        d.name = std::move(dep);
        d.kind = Dependency::Kind::Registry;
        d.registry.requirement = "^1.0";
        d.registry.versions = *VersionSet::parse_requirement("^1.0");
        m.dependencies.push_back(std::move(d));
    }
    return m;
}

} // namespace

TEST_CASE("publish: members in dependency order") {
    std::vector<Manifest> members{member("app", {"http", "fmt"}), member("core", {}), member("http", {"core"}),
                                  member("zoo", {})};
    auto order = registry::publish_order(members);
    REQUIRE_OK(order);
    CHECK(*order == (std::vector<std::size_t>{1, 2, 0, 3}));
    // Build-dependencies count, dev-dependencies aren't published.
    members[1].build_dependencies = member("", {"zoo"}).dependencies;
    members[1].dev_dependencies = member("", {"app"}).dependencies;
    order = registry::publish_order(members);
    REQUIRE_OK(order);
    CHECK(*order == (std::vector<std::size_t>{3, 1, 2, 0}));

    members[1] = member("core", {"app"});
    const auto cycle = registry::publish_order(members);
    REQUIRE(!cycle);
    CHECK(cycle.error().message().ends_with("published first: app -> http -> core -> app"));
}

TEST_CASE("publish: a member's dependencies on other members") {
    std::vector<Manifest> members{member("core", {}), member("http", {"core", "fmt"})};
    std::vector<Version> in_registry;
    const auto published = [&](const std::string&) -> Result<std::vector<Version>> { return in_registry; };
    const auto check = [&](std::vector<std::string> publishing) {
        return registry::check_member_dependencies(members[1], members, publishing, published);
    };
    CHECK_OK(check({"core", "http"}));
    auto missing = check({"http"});
    REQUIRE(!missing);
    CHECK_EQ(missing.error().message(), "`http` depends on the member `core` ^1.0, which the registry doesn't have; "
                                        "publish it too (`-p core`, or `--workspace`)");
    members[0].publish = false;
    missing = check({"http"});
    REQUIRE(!missing);
    CHECK(missing.error().message().ends_with("and the member has `publish = false`"));
    in_registry = {*Version::parse("1.1.0")};
    CHECK_OK(check({"http"}));
    // The member's own version must fit the requirement, or an older one in the registry.
    members[0].version = "2.0.0";
    CHECK_OK(check({"core", "http"}));
    in_registry.clear();
    CHECK_ERR(check({"core", "http"}));

    members[1].dependencies[0].kind = Dependency::Kind::Path;
    const auto path = check({"core", "http"});
    REQUIRE(!path);
    CHECK(path.error().message().find("write `core = \"^2.0.0\"` in its cx.toml instead") != std::string::npos);
}

TEST_CASE("publish: versions the registry has, and staged versions over an index") {
    registry::IndexVersion v;
    v.version = *Version::parse("1.0.0");
    v.yanked = true;
    CHECK(registry::has_version({v}, "1.0.0")); // a yanked version can't be published again either
    CHECK(!registry::has_version({v}, "1.0.1"));
    CHECK(!registry::has_version({}, "1.0.0"));

    const TempDir dir;
    REQUIRE_OK(fs::write_file(dir.path / "config.toml", "dl = \"archives/{name}-{version}.tar.gz\"\n"));
    REQUIRE_OK(fs::write_file(dir.path / registry::index_path("core"),
                              "[[version]]\nversion = \"1.0.0\"\nchecksum = \"sha256:00\"\n"
                              "[[version]]\nversion = \"2.0.0\"\nchecksum = \"sha256:01\"\n"));
    auto index = registry::Index::open(dir.path.string());
    REQUIRE_OK(index);
    const auto staged = [&](std::string_view version) {
        registry::IndexVersion entry;
        entry.version = *Version::parse(version);
        entry.checksum = "sha256:staged";
        entry.cx_package = true;
        return registry::StagedPackage{.name = "core", .version = entry, .dir = dir.path / "unpacked"};
    };
    index->stage({staged("1.5.0"), staged("2.0.0")});
    const auto versions = index->versions("core");
    REQUIRE_OK(versions);
    REQUIRE((*versions)->size() == 3);
    CHECK_EQ((**versions)[1].version.to_string(), "1.5.0");
    CHECK_EQ((**versions)[2].checksum, "sha256:staged"); // replaces the published one
    const auto fetched = index->fetch("core", (**versions)[1]);
    REQUIRE_OK(fetched);
    CHECK(*fetched == dir.path / "unpacked"); // used where it is, never copied into the cache
}

TEST_CASE("publish: package.publish") {
    const auto closed = parse_manifest("[package]\nname = \"a\"\npublish = false\n", "/tmp/a");
    REQUIRE_OK(closed);
    CHECK(!closed->publish);
    CHECK_EQ(needed_cx_version(*closed).second, "package.publish");
    const auto open = parse_manifest("[package]\nname = \"a\"\n", "/tmp/a");
    REQUIRE_OK(open);
    CHECK(open->publish);
}
