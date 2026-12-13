#include "test.hpp"

#include "cx/buildsys/foreign.hpp"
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

ResolvedPackage vcpkg_package(std::string name, std::string port, std::vector<std::string> features = {},
                              bool default_features = true) {
    ResolvedPackage pkg;
    pkg.name = std::move(name);
    pkg.kind = ResolvedPackage::Kind::Vcpkg;
    pkg.declaration.kind = Dependency::Kind::Vcpkg;
    pkg.declaration.vcpkg.port = std::move(port);
    pkg.declaration.features = std::move(features);
    pkg.declaration.default_features = default_features;
    return pkg;
}

} // namespace

TEST_CASE("foreign: detect build systems") {
    TempDir dir;
    CHECK_ERR(foreign::detect(dir.path, BuildSystem::Auto, "dep"));
    REQUIRE_OK(fs::write_file(dir.path / "SConstruct", ""));
    CHECK(foreign::detect(dir.path, BuildSystem::Auto, "dep").value_or(BuildSystem::Auto) == BuildSystem::SCons);
    REQUIRE_OK(fs::write_file(dir.path / "configure.ac", ""));
    CHECK(foreign::detect(dir.path, BuildSystem::Auto, "dep").value_or(BuildSystem::Auto) == BuildSystem::Configure);
    // CMake wins when a project has several.
    REQUIRE_OK(fs::write_file(dir.path / "CMakeLists.txt", ""));
    CHECK(foreign::detect(dir.path, BuildSystem::Auto, "dep").value_or(BuildSystem::Auto) == BuildSystem::CMake);
    // ... unless the manifest says otherwise.
    CHECK(foreign::detect(dir.path, BuildSystem::SCons, "dep").value_or(BuildSystem::Auto) == BuildSystem::SCons);

    TempDir only_cmake;
    REQUIRE_OK(fs::write_file(only_cmake.path / "CMakeLists.txt", ""));
    const auto missing = foreign::detect(only_cmake.path, BuildSystem::Configure, "dep");
    REQUIRE(!missing);
    CHECK(missing.error().message().find("build-system = \"configure\"") != std::string::npos);
    CHECK_ERR(foreign::detect(only_cmake.path, BuildSystem::SCons, "dep"));
}

TEST_CASE("foreign: package kinds") {
    CHECK(foreign::package_kind(BuildSystem::CMake) == ResolvedPackage::Kind::CMake);
    CHECK(foreign::package_kind(BuildSystem::Configure) == ResolvedPackage::Kind::Configure);
    CHECK(foreign::package_kind(BuildSystem::SCons) == ResolvedPackage::Kind::SCons);
}

TEST_CASE("foreign: vcpkg triplets") {
    const auto triplet = [](std::string_view triple) {
        return foreign::vcpkg_triplet(cfg::from_triple(triple)).value_or("-");
    };
    CHECK_EQ(triplet("x86_64-unknown-linux-gnu"), "x64-linux");
    CHECK_EQ(triplet("aarch64-unknown-linux-gnu"), "arm64-linux");
    CHECK_EQ(triplet("arm64-apple-darwin"), "arm64-osx");
    CHECK_EQ(triplet("x86_64-apple-darwin"), "x64-osx");
    CHECK_EQ(triplet("x86_64-pc-windows-msvc"), "x64-windows-static-md");
    CHECK_EQ(triplet("aarch64-pc-windows-msvc"), "arm64-windows-static-md");
    CHECK_EQ(triplet("x86_64-w64-mingw32"), "x64-mingw-static");
    CHECK_EQ(triplet("aarch64-linux-android"), "arm64-android");
    CHECK_EQ(triplet("wasm32-unknown-emscripten"), "wasm32-emscripten"); // the Emscripten preset of `cx target`
    CHECK_EQ(triplet("wasm32-wasip1"), "-");
    CHECK(foreign::vcpkg_triplet(cfg::host()).has_value());
}

TEST_CASE("foreign: vcpkg manifest") {
    Resolution res;
    CHECK(!foreign::vcpkg_manifest(res));
    ResolvedPackage native;
    native.name = "native";
    res.packages.push_back(native);
    res.packages.push_back(vcpkg_package("zlib", "zlib"));
    res.packages.push_back(vcpkg_package("fmt", "fmt", {"b", "a"}, false));
    res.packages.push_back(vcpkg_package("curl", "curl", {}, false));
    const auto manifest = foreign::vcpkg_manifest(res);
    REQUIRE(manifest.has_value());
    // Sorted by port, features sorted, plain names when nothing else is asked for.
    CHECK_EQ(*manifest, "{\"dependencies\":[{\"name\":\"curl\",\"default-features\":false},"
                        "{\"name\":\"fmt\",\"default-features\":false,\"features\":[\"a\",\"b\"]},\"zlib\"]}\n");
}

TEST_CASE("foreign: libraries and include directories") {
    TempDir dir;
    ResolvedPackage pkg;
    pkg.name = "libpng";
    pkg.kind = ResolvedPackage::Kind::Configure;
    pkg.source_dir = dir.path;
    CHECK(foreign::libraries(pkg) == std::vector<std::string>{"png"});
    CHECK(foreign::include_dirs(pkg) == std::vector<std::string>{"include"});
    CHECK(!foreign::needs_autoreconf(pkg)); // nothing to run autoreconf on
    REQUIRE_OK(fs::write_file(dir.path / "configure.ac", ""));
    CHECK(foreign::needs_autoreconf(pkg));
    REQUIRE_OK(fs::write_file(dir.path / "configure", ""));
    CHECK(!foreign::needs_autoreconf(pkg));

    pkg.kind = ResolvedPackage::Kind::SCons;
    CHECK(foreign::include_dirs(pkg) == std::vector<std::string>{"."}); // no include/
    REQUIRE_OK(fs::create_directories(dir.path / "include"));
    CHECK(foreign::include_dirs(pkg) == std::vector<std::string>{"include"});
    pkg.declaration.libs = {"build/a", "b"};
    pkg.declaration.include_dirs = {"src"};
    CHECK(foreign::libraries(pkg) == std::vector<std::string>{"build/a", "b"});
    CHECK(foreign::include_dirs(pkg) == std::vector<std::string>{"src"});
}
