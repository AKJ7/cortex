/**
 * @file test_conan_xmake.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for Conan and xmake dependencies (roadmap 70).
 */
#include "test.hpp"

#include "cx/buildsys/conan_xmake.hpp"
#include "cx/project/manifest.hpp"
#include "cx/resolve/resolver.hpp"

#include <string>
#include <vector>

using namespace cx;

namespace {

using Strings = std::vector<std::string>;

cfg::Platform platform(std::string arch, std::string os, std::string env = "") {
    return {.arch = std::move(arch), .vendor = "unknown", .os = std::move(os), .env = std::move(env), .family = ""};
}

Result<Manifest> parse(std::string_view deps) {
    return parse_manifest(std::format("[package]\nname = \"app\"\n[dependencies]\n{}", deps), "/p");
}

} // namespace

TEST_CASE("conan_xmake: Conan references") {
    const auto plain = parse_conan_reference("openssl/3.3.2");
    REQUIRE_OK(plain);
    CHECK_EQ(plain->name, std::string{"openssl"});
    CHECK_EQ(plain->version, std::string{"3.3.2"});
    CHECK(!plain->user);
    const auto range = parse_conan_reference("boost/[>=1.83 <1.87]");
    REQUIRE_OK(range);
    CHECK_EQ(range->version, std::string{"[>=1.83 <1.87]"});
    const auto channel = parse_conan_reference("inhouse/2.1.0@acme/stable");
    REQUIRE_OK(channel);
    CHECK_EQ(channel->user.value_or(""), std::string{"acme"});
    CHECK_EQ(channel->channel.value_or(""), std::string{"stable"});
    CHECK_EQ(channel->to_string(), std::string{"inhouse/2.1.0@acme/stable"});
    CHECK_ERR(parse_conan_reference("openssl"));
    CHECK_ERR(parse_conan_reference("openssl/"));
    CHECK_ERR(parse_conan_reference("bad name/1.0"));
    CHECK_ERR(parse_conan_reference("boost/[>=1.83"));
    CHECK_ERR(parse_conan_reference("x/1.0@"));
}

TEST_CASE("conan_xmake: xrepo specs") {
    const auto spec = parse_xrepo_spec("glfw 3.4");
    REQUIRE_OK(spec);
    CHECK_EQ(spec->name, std::string{"glfw"});
    CHECK_EQ(spec->version.value_or(""), std::string{"3.4"});
    CHECK_EQ(parse_xrepo_spec("raylib")->to_string(), std::string{"raylib"});
    CHECK_ERR(parse_xrepo_spec(""));
    CHECK_ERR(parse_xrepo_spec("a b c"));
}

TEST_CASE("conan_xmake: manifest keys and their errors") {
    const auto m = parse(R"(openssl = { conan = "openssl/3.3.2", options = ["no_deprecated=True"], package = "OpenSSL" }
inhouse = { conan = "inhouse/2.1.0@acme/stable", remote = "acme" }
zlib = { conan = true, version = "1.3.1" }
glfw = { xmake = "glfw 3.4", options = ["wayland=true"] }
raylib = { xmake = true, version = "5.x" }
)");
    REQUIRE_OK(m);
    REQUIRE(m->dependencies.size() == 5);
    const auto& glfw = m->dependencies[0];
    CHECK(glfw.kind == Dependency::Kind::Xmake);
    CHECK(glfw.is_external());
    CHECK_EQ(glfw.xmake.to_string(), std::string{"glfw 3.4"});
    CHECK_EQ(glfw.system.package, std::string{"glfw"});
    const auto& inhouse = m->dependencies[1];
    CHECK(inhouse.kind == Dependency::Kind::Conan);
    CHECK_EQ(inhouse.conan.remote.value_or(""), std::string{"acme"});
    const auto& openssl = m->dependencies[2];
    CHECK_EQ(openssl.system.package, std::string{"OpenSSL"});
    CHECK_EQ(external_source_id(openssl), std::string{"conan+openssl/3.3.2"});
    CHECK_EQ(m->dependencies[3].xmake.to_string(), std::string{"raylib 5.x"});
    CHECK_EQ(m->dependencies[4].conan.reference.to_string(), std::string{"zlib/1.3.1"});
    CHECK_EQ(needed_cx_version(*m).first.minor, std::uint64_t{3});

    CHECK_EQ(parse("z = { conan = true }")->dependencies[0].conan.reference.to_string(), std::string{"z/[*]"});
    CHECK_ERR(parse("z = { conan = \"z/1\", xmake = true }")); // two sources
    CHECK_ERR(parse("z = { conan = \"z/1\", vcpkg = true }"));
    CHECK_ERR(parse("z = { xmake = true, remote = \"acme\" }"));      // remote without conan
    CHECK_ERR(parse("z = { conan = \"z/1.0\", version = \"1.0\" }")); // the version is in the reference
    CHECK_ERR(parse("z = { xmake = \"z 1.0\", version = \"1.0\" }"));
    CHECK_ERR(parse("z = { conan = \"nope\" }"));
    CHECK_ERR(parse("z = { conan = 1 }"));
    CHECK_ERR(parse("z = { xmake = \"z\", components = [\"a\"] }"));
    CHECK_ERR(parse("z = { conan = \"z/1\", features = [\"a\"] }"));
    // Features set options (`dep/KEY=VALUE`), never features.
    CHECK_OK(parse("z = { conan = \"z/1\" }\n[features]\nfast = [\"z/fast=True\"]\n"));
    CHECK_ERR(parse("z = { conan = \"z/1\" }\n[features]\nfast = [\"z/fast\"]\n"));
}

TEST_CASE("conan_xmake: Conan settings per platform and compiler") {
    Manifest cxx;
    cxx.standard = 20;
    const auto linux_settings = conan_xmake::conan_settings(
        {.arch = "x86_64", .vendor = "unknown", .os = "linux", .env = "gnu", .family = "unix"}, cxx, std::nullopt,
        "Release");
    CHECK(linux_settings ==
          (conan_xmake::Settings{
              {"os", "Linux"}, {"arch", "x86_64"}, {"build_type", "Release"}, {"compiler.cppstd", "20"}}));
    Manifest c;
    c.language = Language::C;
    c.standard = 17;
    const auto mac =
        conan_xmake::conan_settings({.arch = "aarch64", .vendor = "apple", .os = "macos", .env = "", .family = "unix"},
                                    c, std::string{"22"}, "Debug");
    CHECK(mac == (conan_xmake::Settings{{"os", "Macos"},
                                        {"arch", "armv8"},
                                        {"build_type", "Debug"},
                                        {"compiler", "clang"},
                                        {"compiler.version", "22"},
                                        {"compiler.cstd", "17"}}));
}

TEST_CASE("conan_xmake: the generated conanfile.txt") {
    Resolution res;
    CHECK(!conan_xmake::conanfile(res));
    for (const auto* text : {"zlib/1.3.1", "openssl/3.3.2"}) {
        ResolvedPackage pkg;
        pkg.kind = ResolvedPackage::Kind::Conan;
        auto ref = parse_conan_reference(text);
        REQUIRE_OK(ref);
        pkg.name = ref->name;
        pkg.declaration.conan.reference = *ref;
        res.packages.push_back(pkg);
    }
    res.packages[1].declaration.options = {"no_deprecated=True", "*:fPIC=True"};
    res.packages[1].feature_options = {"no_asm=True"};
    const auto text = conan_xmake::conanfile(res);
    REQUIRE(text.has_value());
    CHECK(text->find("[requires]\nopenssl/3.3.2\nzlib/1.3.1\n") != std::string::npos);
    CHECK(text->find("[generators]\nCMakeDeps\n") != std::string::npos);
    CHECK(text->find("*:shared=False\nopenssl/*:no_deprecated=True\n*:fPIC=True\nopenssl/*:no_asm=True\n") !=
          std::string::npos);
    CHECK(text->find("CMakeToolchain") == std::string::npos);
}

TEST_CASE("conan_xmake: xrepo targets and arguments") {
    const auto linux_debug = conan_xmake::xrepo_target(platform("x86_64", "linux"), "Debug");
    REQUIRE(linux_debug.has_value());
    CHECK_EQ(linux_debug->plat, std::string{"linux"});
    CHECK_EQ(linux_debug->mode, std::string{"debug"});
    const auto win = conan_xmake::xrepo_target(platform("x86_64", "windows", "msvc"), "RelWithDebInfo");
    REQUIRE(win.has_value());
    CHECK_EQ(win->arch, std::string{"x64"});
    CHECK_EQ(win->mode, std::string{"release"});
    CHECK_EQ(conan_xmake::xrepo_target(platform("aarch64", "android"), "Debug")->arch, std::string{"arm64-v8a"});
    CHECK(!conan_xmake::xrepo_target(platform("x86_64", "haiku"), "Debug"));
    CHECK_EQ(conan_xmake::xrepo_arguments(*linux_debug, {"a=1", "b=2"}, true, "glfw 3.4"),
             (Strings{"-p", "linux", "-a", "x86_64", "-m", "debug", "-k", "static", "--configs=a=1,b=2",
                      "--toolchain=clang", "glfw 3.4"}));
}

TEST_CASE("conan_xmake: imported targets from xrepo fetch") {
    const auto fetched = conan_xmake::parse_fetch(R"(note: something
[{"version": "3.4", "includedirs": ["/x/glfw/include"], "linkdirs": ["/x/glfw/lib"], "links": ["glfw3"],
  "syslinks": ["dl", "pthread"], "defines": ["GLFW_X=1"]},
 {"version": "1.0", "includedirs": "/x/dep/include", "links": ["dep"], "syslinks": ["dl"]}])");
    REQUIRE_OK(fetched);
    CHECK_EQ(fetched->version, std::string{"3.4"});
    CHECK_EQ(fetched->include_dirs, (Strings{"/x/glfw/include", "/x/dep/include"}));
    CHECK_EQ(fetched->links, (Strings{"glfw3", "dl", "pthread", "dep"}));
    const auto cmake = conan_xmake::imported_target("glfw", *fetched);
    CHECK(cmake.find("add_library(glfw::glfw INTERFACE IMPORTED)") != std::string::npos);
    CHECK(cmake.find("INTERFACE_LINK_LIBRARIES \"glfw3;dl;pthread;dep\"") != std::string::npos);
    CHECK(cmake.find("INTERFACE_COMPILE_DEFINITIONS \"GLFW_X=1\"") != std::string::npos);
    CHECK_ERR(conan_xmake::parse_fetch("nothing here"));
    CHECK_ERR(conan_xmake::parse_fetch("[]"));
}

TEST_CASE("conan_xmake: cx-xmake.lock") {
    const std::vector<conan_xmake::XmakePin> pins{
        {.name = "zz", .spec = "zz", .version = "1.0", .configs = {}},
        {.name = "glfw", .spec = "glfw 3.4", .version = "3.4", .configs = {"wayland=true"}},
    };
    const auto text = conan_xmake::write_xmake_lock(pins);
    CHECK(text.find("name = \"glfw\"") < text.find("name = \"zz\""));
    const auto read = conan_xmake::parse_xmake_lock(text);
    REQUIRE_OK(read);
    REQUIRE(read->size() == 2);
    CHECK(read->front() == pins[1]);
    CHECK_ERR(conan_xmake::parse_xmake_lock("[[package]]\nname = \"x\"\n"));
    CHECK(conan_xmake::parse_xmake_lock("")->empty());
}
