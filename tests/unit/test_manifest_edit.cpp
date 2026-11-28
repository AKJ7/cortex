#include "test.hpp"

#include "cx/project/manifest_edit.hpp"

using namespace cx;

namespace {
constexpr std::string_view kManifest = R"([package]
name = "demo"

[dependencies]
# a comment
fmt = { git = "https://github.com/fmtlib/fmt", tag = "11.0.0" }

[build]
flags = []
)";
}

TEST_CASE("manifest_edit: insert after last entry") {
    const auto out = upsert_dependency(kManifest, "dependencies", "zlib", "{ system = true }");
    REQUIRE_OK(out);
    CHECK(out->find("tag = \"11.0.0\" }\nzlib = { system = true }\n\n[build]") != std::string::npos);
}

TEST_CASE("manifest_edit: replace existing entry") {
    const auto out = upsert_dependency(kManifest, "dependencies", "fmt", "{ path = \"../fmt\" }");
    REQUIRE_OK(out);
    CHECK(out->find("fmt = { path = \"../fmt\" }") != std::string::npos);
    CHECK(out->find("11.0.0") == std::string::npos);
    CHECK(out->find("# a comment") != std::string::npos);
}

TEST_CASE("manifest_edit: create missing section") {
    const auto out = upsert_dependency(kManifest, "dev-dependencies", "doctest", "{ path = \"x\" }");
    REQUIRE_OK(out);
    CHECK(out->ends_with("flags = []\n\n[dev-dependencies]\ndoctest = { path = \"x\" }\n"));
}

TEST_CASE("manifest_edit: remove") {
    const auto out = remove_dependency(kManifest, "dependencies", "fmt");
    REQUIRE_OK(out);
    CHECK(out->find("fmt") == std::string::npos);
    CHECK(out->find("[build]") != std::string::npos);
    CHECK_ERR(remove_dependency(kManifest, "dependencies", "nope"));
    CHECK_ERR(remove_dependency(kManifest, "dev-dependencies", "fmt"));
}

TEST_CASE("manifest_edit: table-form dependencies are rejected") {
    constexpr std::string_view manifest = "[dependencies.fmt]\ngit = \"x\"\n";
    CHECK_ERR(upsert_dependency(manifest, "dependencies", "fmt", "{ path = \"x\" }"));
}

TEST_CASE("manifest_edit: platform sections match however they are quoted") {
    constexpr std::string_view text = "[package]\nname = \"p\"\n\n[target.'cfg(all(unix, not(windows)))'.dependencies]\n"
                                      "a = \"1\"\n";
    const auto added = upsert_dependency(text, "target.\"cfg(all(unix, not(windows)))\".dependencies", "b", "\"2\"");
    REQUIRE_OK(added);
    CHECK(added->find("a = \"1\"\nb = \"2\"\n") != std::string::npos);
    const auto removed = remove_dependency(*added, "target.\"cfg(all(unix, not(windows)))\".dependencies", "a");
    REQUIRE_OK(removed);
    CHECK(removed->find("a = ") == std::string::npos);
    const auto created = upsert_dependency("[package]\nname = \"p\"\n", "target.\"cfg(windows)\".dependencies", "w", "\"1\"");
    REQUIRE_OK(created);
    CHECK(created->find("[target.\"cfg(windows)\".dependencies]\nw = \"1\"\n") != std::string::npos);
}
