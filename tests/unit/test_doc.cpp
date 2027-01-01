#include "test.hpp"

#include "cx/commands/doc.hpp"
#include "cx/support/fs.hpp"

#include <filesystem>
#include <random>

using namespace cx;

namespace {

/// A temporary directory that is removed at scope exit.
struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::temp_directory_path(ec) / std::format("cx-test-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

Manifest manifest(const std::filesystem::path& root, std::string name) {
    Manifest m;
    m.root = root;
    m.name = std::move(name);
    m.version = "1.2.3";
    return m;
}

ResolvedPackage native(const Manifest& m, std::vector<std::string> deps, std::vector<std::string> features = {}) {
    ResolvedPackage pkg;
    pkg.name = m.name;
    pkg.kind = ResolvedPackage::Kind::Native;
    pkg.manifest = m;
    pkg.dependencies = std::move(deps);
    pkg.features = std::move(features);
    return pkg;
}

bool contains(std::string_view text, std::string_view part) { return text.find(part) != std::string_view::npos; }

} // namespace

TEST_CASE("doc: plan follows normal dependencies to cx packages") {
    TempDir dir;
    auto root = manifest(dir.path / "app", "app");
    // app -> mid (cx) -> leaf (cx), app -> plain (CMake) -> nothing; test-only is a dev-dependency.
    Resolution res;
    res.packages.push_back(native(manifest(dir.path / "leaf", "leaf"), {}, {"fast"}));
    res.packages.push_back(native(manifest(dir.path / "mid", "mid"), {"leaf"}));
    ResolvedPackage plain;
    plain.name = "plain";
    plain.kind = ResolvedPackage::Kind::CMake;
    res.packages.push_back(plain);
    res.packages.push_back(native(manifest(dir.path / "testonly", "testonly"), {}));
    res.root_dependencies = {"mid", "plain"};
    res.root_dev_dependencies = {"testonly"};
    res.root_features = {"default"};

    const auto units = doc::plan(res, {"app"}, &root, {});
    REQUIRE(units.size() == 3U);
    CHECK_EQ(units[0].manifest->name, "leaf");
    CHECK(units[0].features == std::vector<std::string>{"fast"});
    CHECK(!units[0].root);
    CHECK_EQ(units[1].manifest->name, "mid");
    CHECK(units[1].dependencies == std::vector<std::string>{"leaf"});
    CHECK_EQ(units[2].manifest->name, "app");
    CHECK(units[2].root);
    // Links reach transitive dependencies too.
    CHECK(units[2].dependencies == (std::vector<std::string>{"leaf", "mid"}));
    CHECK(units[2].features == std::vector<std::string>{"default"});

    const auto alone = doc::plan(res, {"app"}, &root, {.no_deps = true, .private_items = false});
    REQUIRE(alone.size() == 1U);
    CHECK_EQ(alone[0].manifest->name, "app");
    CHECK(alone[0].dependencies.empty());
}

TEST_CASE("doc: the generated Doxyfile") {
    TempDir dir;
    auto m = manifest(dir.path / "my-lib", "my-lib");
    m.description = "A \"quoted\" library";
    REQUIRE_OK(fs::create_directories(m.root / "include" / "my-lib"));
    REQUIRE_OK(fs::create_directories(m.root / "src"));
    const doc::Unit unit{.manifest = &m, .features = {"fast"}, .dependencies = {"core"}, .root = false};
    const auto doc_dir = dir.path / "target" / "doc";

    const auto config = doc::doxyfile(unit, doc_dir, {}, std::nullopt);
    CHECK(contains(config, "PROJECT_NAME = \"my-lib\""));
    CHECK(contains(config, "PROJECT_BRIEF = \"A 'quoted' library\""));
    // The public API only: include/, not src/.
    CHECK(contains(config, (m.root / "include").generic_string()));
    CHECK(!contains(config, (m.root / "src").generic_string()));
    CHECK(contains(config, "EXTRACT_PRIVATE = NO"));
    CHECK(contains(config, "PREDEFINED += MY_LIB_EXPORT= MY_LIB_NO_EXPORT= CX_FEATURE_MY_LIB_FAST=1"));
    CHECK(contains(config, std::format("GENERATE_TAGFILE = \"{}\"", (doc_dir / "my-lib" / "my-lib.tag").generic_string())));
    CHECK(contains(config, std::format("TAGFILES = \"{}=../core\"", (doc_dir / "core" / "core.tag").generic_string())));
    CHECK(contains(config, "WARNINGS = NO")); // a dependency
    CHECK(contains(config, std::format("OUTPUT_DIRECTORY = \"{}\"", (doc_dir / "my-lib").generic_string())));

    const auto all = doc::doxyfile(unit, doc_dir, {.no_deps = false, .private_items = true}, std::nullopt);
    CHECK(contains(all, (m.root / "src").generic_string()));
    CHECK(contains(all, "EXTRACT_PRIVATE = YES"));

    // A package's own Doxyfile comes first; cx still sets the output and the links.
    REQUIRE_OK(fs::write_file(m.root / "Doxyfile", "PROJECT_NAME = custom\n"));
    const auto own = doc::doxyfile(unit, doc_dir, {}, std::nullopt);
    CHECK(contains(own, "@INCLUDE = "));
    CHECK(!contains(own, "PROJECT_NAME"));
    CHECK(contains(own, "TAGFILES = "));

    // A binary has no include/: its sources are what there is to document.
    auto bin = manifest(dir.path / "tool", "tool");
    REQUIRE_OK(fs::create_directories(bin.root / "src"));
    const doc::Unit bin_unit{.manifest = &bin, .features = {}, .dependencies = {}, .root = true};
    const auto bin_config = doc::doxyfile(bin_unit, doc_dir, {}, std::nullopt);
    CHECK(contains(bin_config, (bin.root / "src").generic_string()));
    CHECK(contains(bin_config, "WARNINGS = YES"));
}

TEST_CASE("doc: index entries and the index page") {
    const doc::Entry entry{.name = "core", .version = "0.2.0", .description = "Core <types>", .root = false};
    const auto parsed = doc::parse_entry(doc::entry_toml(entry));
    REQUIRE_OK(parsed);
    CHECK(*parsed == entry);
    CHECK_ERR(doc::parse_entry("version = \"1.0.0\"\n"));

    const auto html = doc::index_html({entry, {.name = "app", .version = "1.0.0", .description = {}, .root = true}});
    // The project's packages first, and text is escaped.
    CHECK(html.find("app/index.html") < html.find("core/index.html"));
    CHECK(contains(html, "Core &lt;types&gt;"));
    CHECK(contains(html, "<em>dependency</em>"));
}

TEST_CASE("doc: the INPUT of a package's own Doxyfile") {
    using P = std::filesystem::path;
    CHECK(doc::doxyfile_inputs("PROJECT_NAME = x\n").empty());
    CHECK(doc::doxyfile_inputs("INPUT = \"docs/src\"\n") == (std::vector<P>{"docs/src"}));
    CHECK(doc::doxyfile_inputs("  INPUT = a \\\n    b\nINPUT += c\nINPUT_ENCODING = UTF-8\n") ==
          (std::vector<P>{"a", "b", "c"}));
    CHECK(doc::doxyfile_inputs("INPUT = docs/src docs/design/pubgrub-resolver.md\n") ==
          (std::vector<P>{"docs/src", "docs/design/pubgrub-resolver.md"}));
}

TEST_CASE("doc: Clang's parser is off for packages with modules") {
    CHECK(doc::doxyfile_uses_clang("INPUT = src\n  CLANG_ASSISTED_PARSING = YES\n"));
    CHECK(!doc::doxyfile_uses_clang("CLANG_ASSISTED_PARSING = YES\nCLANG_ASSISTED_PARSING = NO\n"));
    CHECK(!doc::doxyfile_uses_clang("# CLANG_ASSISTED_PARSING = YES\nCLANG_OPTIONS = YES\n"));

    TempDir dir;
    auto m = manifest(dir.path / "mods", "mods");
    REQUIRE_OK(fs::write_file(m.root / "Doxyfile", "CLANG_ASSISTED_PARSING = YES\n"));
    doc::Unit unit{.manifest = &m, .features = {}, .dependencies = {}, .root = true, .modules = true};
    CHECK(contains(doc::doxyfile(unit, dir.path / "doc", {}, std::nullopt), "CLANG_ASSISTED_PARSING = NO"));
    unit.modules = false;
    CHECK(!contains(doc::doxyfile(unit, dir.path / "doc", {}, std::nullopt), "CLANG_ASSISTED_PARSING"));
    // Without the setting there is nothing to turn off (a Doxygen without Clang would warn).
    unit.modules = true;
    REQUIRE_OK(fs::write_file(m.root / "Doxyfile", "INPUT = src\n"));
    CHECK(!contains(doc::doxyfile(unit, dir.path / "doc", {}, std::nullopt), "CLANG_ASSISTED_PARSING"));
}
