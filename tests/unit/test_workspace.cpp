#include "test.hpp"

#include "cx/project/manifest.hpp"
#include "cx/project/workspace.hpp"
#include "cx/support/fs.hpp"

#include <filesystem>
#include <random>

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

void write(const TempDir& dir, const std::string& file, std::string_view text) {
    (void)fs::write_file(dir.path / file, text);
}

void member(const TempDir& dir, const std::string& rel, const std::string& name, std::string_view extra = "") {
    write(dir, rel + "/cx.toml", std::format("[package]\nname = \"{}\"\n{}", name, extra));
}

} // namespace

TEST_CASE("workspace: members, globs and exclude") {
    TempDir dir;
    write(dir, "cx.toml", "[workspace]\nmembers = [\"core\", \"plugins/*\"]\nexclude = [\"plugins/wip\"]\n");
    member(dir, "core", "core");
    member(dir, "plugins/a", "plugin-a");
    member(dir, "plugins/b", "plugin-b");
    member(dir, "plugins/wip", "wip");
    member(dir, "plugins/a/nested", "nested"); // `*` does not reach into subdirectories
    const auto ws = load_workspace(dir.path);
    REQUIRE_OK(ws);
    CHECK(ws->manifest.is_virtual);
    REQUIRE(ws->members.size() == 3u);
    CHECK_EQ(ws->members[0].name, "core");
    CHECK_EQ(ws->members[1].name, "plugin-a");
    CHECK_EQ(ws->members[2].name, "plugin-b");
}

TEST_CASE("workspace: the root package is a member") {
    TempDir dir;
    write(dir, "cx.toml", "[package]\nname = \"app\"\n[workspace]\nmembers = [\"lib\"]\n");
    member(dir, "lib", "lib");
    const auto ws = load_workspace(dir.path);
    REQUIRE_OK(ws);
    CHECK(!ws->manifest.is_virtual);
    REQUIRE(ws->members.size() == 2u);
    CHECK(ws->find("app") != nullptr);
    CHECK(ws->find("lib") != nullptr);
}

TEST_CASE("workspace: invalid workspaces") {
    {
        TempDir dir;
        write(dir, "cx.toml", "[workspace]\nmembers = [\"missing\"]\n");
        CHECK_ERR(load_workspace(dir.path));
    }
    {
        TempDir dir;
        write(dir, "cx.toml", "[workspace]\nmembers = [\"a\", \"b\"]\n");
        member(dir, "a", "same");
        member(dir, "b", "same");
        const auto ws = load_workspace(dir.path);
        REQUIRE(!ws);
        CHECK(ws.error().message().find("two workspace members are called `same`") != std::string::npos);
    }
    {
        TempDir dir;
        write(dir, "cx.toml", "[workspace]\nmembers = [\"w\"]\n");
        member(dir, "w", "workspace");
        CHECK_ERR(load_workspace(dir.path));
    }
    {
        TempDir dir;
        write(dir, "cx.toml", "[workspace]\nmembers = []\n[dependencies]\nfmt = \"1\"\n");
        CHECK_ERR(load_manifest(dir.path)); // a virtual workspace can't have dependencies
    }
    {
        TempDir dir;
        write(dir, "cx.toml", "[workspace]\n[workspace.dependencies]\nfmt = { version = \"1\", optional = true }\n");
        CHECK_ERR(load_manifest(dir.path));
    }
}

TEST_CASE("workspace: inherited dependencies") {
    TempDir dir;
    write(dir, "cx.toml", R"([workspace]
members = ["app"]

[workspace.dependencies]
fmt = { version = "^11.1", features = ["a"] }
local = { path = "libs/local" }
)");
    member(dir, "app", "app", R"(
[dependencies]
fmt = { workspace = true, features = ["b"], optional = true }
local = { workspace = true }

[features]
pretty = ["dep:fmt"]
)");
    const auto m = load_manifest(dir.path / "app");
    REQUIRE_OK(m);
    REQUIRE(m->dependencies.size() == 2u);
    const auto& fmt = m->dependencies[0];
    CHECK(fmt.inherited);
    CHECK(fmt.kind == Dependency::Kind::Registry);
    CHECK_EQ(fmt.registry.requirement, "^11.1");
    CHECK(fmt.features == std::vector<std::string>{"a", "b"});
    CHECK(fmt.optional);
    const auto& local = m->dependencies[1];
    CHECK(local.kind == Dependency::Kind::Path);
    // Paths in [workspace.dependencies] are relative to the workspace root.
    CHECK_EQ(local.path.path, dir.path / "libs" / "local");
}

TEST_CASE("workspace: inheritance errors") {
    TempDir dir;
    write(dir, "cx.toml", "[workspace]\nmembers = [\"app\"]\n[workspace.dependencies]\nfmt = \"1\"\n");
    member(dir, "app", "app", "[dependencies]\nzlib = { workspace = true }\n");
    const auto missing = load_manifest(dir.path / "app");
    REQUIRE(!missing);
    CHECK(missing.error().message().find("has no `zlib` in [workspace.dependencies]") != std::string::npos);
    member(dir, "app", "app", "[dependencies]\nfmt = { workspace = true, git = \"x\" }\n");
    CHECK_ERR(load_manifest(dir.path / "app"));
    member(dir, "app", "app", "[dependencies]\nfmt = { workspace = false }\n");
    CHECK_ERR(load_manifest(dir.path / "app"));
    TempDir alone;
    member(alone, "x", "x", "[dependencies]\nfmt = { workspace = true }\n");
    CHECK_ERR(load_manifest(alone.path / "x"));
}

TEST_CASE("workspace: finding the project") {
    TempDir dir;
    write(dir, "cx.toml", "[workspace]\nmembers = [\"a\"]\nexclude = [\"tools\"]\n");
    member(dir, "a", "a");
    member(dir, "stray", "stray");
    member(dir, "tools", "tools");
    (void)fs::create_directories(dir.path / "a" / "src");

    const auto at_root = find_project(dir.path);
    REQUIRE_OK(at_root);
    CHECK(at_root->at_workspace_root);
    CHECK(!at_root->package);

    const auto in_member = find_project(dir.path / "a" / "src");
    REQUIRE_OK(in_member);
    CHECK(!in_member->at_workspace_root);
    REQUIRE(in_member->package.has_value());
    CHECK_EQ(in_member->package->name, "a");
    CHECK(in_member->workspace.has_value());

    const auto stray = find_project(dir.path / "stray");
    REQUIRE(!stray);
    CHECK(stray.error().message().find("doesn't list it") != std::string::npos);

    const auto excluded = find_project(dir.path / "tools");
    REQUIRE_OK(excluded);
    CHECK(!excluded->workspace);
}

TEST_CASE("workspace: finding the project from another spelling of its directory") {
    TempDir dir;
    write(dir, "ws/cx.toml", "[workspace]\nmembers = [\"a\"]\nexclude = [\"tools\"]\n");
    member(dir, "ws/a", "a");
    member(dir, "ws/stray", "stray");
    member(dir, "ws/tools", "tools");
#ifdef _WIN32
    // The drive letter in the other case, as VS Code writes it.
    auto text = (dir.path / "ws").string();
    text[0] = static_cast<char>(text[0] ^ 0x20);
    const std::filesystem::path other{text};
#else
    const auto other = dir.path / "link";
    std::error_code ec;
    std::filesystem::create_directory_symlink(dir.path / "ws", other, ec);
    REQUIRE(!ec);
#endif
    const auto at_root = find_project(other);
    REQUIRE_OK(at_root);
    CHECK(at_root->at_workspace_root);

    const auto in_member = find_project(other / "a");
    REQUIRE_OK(in_member);
    REQUIRE(in_member->package.has_value());
    CHECK_EQ(in_member->package->name, "a");

    const auto excluded = find_project(other / "tools");
    REQUIRE_OK(excluded);
    CHECK(!excluded->workspace);

    const auto stray = find_project(other / "stray");
    REQUIRE(!stray);
    CHECK(stray.error().message().find("add \"stray\" to `members`") != std::string::npos);
}

TEST_CASE("workspace: the resolution root") {
    TempDir dir;
    write(dir, "cx.toml", "[workspace]\nmembers = [\"a\", \"b\"]\n[profile.fast]\ninherits = \"release\"\n");
    member(dir, "a", "a", "[features]\nx = []\n[dev-dependencies]\nchk = { path = \"../chk\" }\n");
    member(dir, "b", "b", "[dev-dependencies]\nchk = { path = \"../chk\" }\n");
    const auto ws = load_workspace(dir.path);
    REQUIRE_OK(ws);
    const auto root = workspace_root_manifest(*ws, {.member = "a", .features = {.all_features = true}});
    CHECK(root.is_workspace_resolution());
    CHECK_EQ(root.name, std::string{kWorkspaceRootName});
    CHECK_EQ(root.root, dir.path);
    CHECK(root.workspace_members == std::vector<std::string>{"a", "b"});
    REQUIRE(root.dependencies.size() == 2u);
    CHECK(root.dependencies[0].kind == Dependency::Kind::Path);
    CHECK(root.dependencies[0].features == std::vector<std::string>{"x"});
    CHECK(root.dependencies[1].features.empty());
    CHECK_EQ(root.dev_dependencies.size(), 1u); // shared dev-dependencies are declared once
    CHECK(root.profiles.contains("fast"));
}
