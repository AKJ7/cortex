#include "test.hpp"

#include "cx/buildsys/provision.hpp"
#include "cx/config/config.hpp"
#include "cx/formats/archive.hpp"
#include "cx/formats/zip.hpp"
#include "cx/support/fs.hpp"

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

// Test data made with Python's zlib and zipfile modules.

// "hello, hello, hello, hello!" with fixed Huffman codes (block type 1).
constexpr char kFixed[] = "\xcb\x48\xcd\xc9\xc9\xd7\x51\xc8\xc0\xa4\x14\x01";

// dynamic_text() with dynamic Huffman codes (block type 2), zlib level 9.
constexpr char kDynamic[] =
    "\x95\xd5\x59\x52\xc3\x30\x10\x45\xd1\xff\xac\x42\x4b\x88\xba\x2d\x59\x62\x37\x0c\x06\x02\x26\x86\x84\x30\xad\x9e"
    "\x02\xbd\x5e\xc0\xfd\x76\xdd\xd2\x74\x24\xaf\x87\xe3\x92\xf6\x57\xe9\xfd\x71\x49\x6f\x97\xc3\xed\x73\xba\x39\x6d"
    "\x9f\xc7\x74\xbf\x7d\xa5\xa7\xcb\xcb\xeb\x39\x6d\x1f\xcb\xe9\xff\xf3\x7a\xfd\xf3\x9d\xee\xb6\x87\xb4\xdf\xad\x7f"
    "\x55\x66\x55\x1e\x95\xb1\x6a\x1a\x95\xb3\xaa\x8f\x6a\x82\x33\xac\x23\x2b\x2c\xb3\x32\xb2\xca\x32\xd7\x68\x33\xdc"
    "\x10\xad\xad\xb1\xac\x6a\x23\x3b\xcb\x9a\x4e\x2d\x43\x22\xae\x0c\x1a\x31\xcd\x32\x53\x25\xb3\x3a\xe8\x64\x36\x75"
    "\x50\x4a\x64\x50\x8a\xc7\x6e\x42\x2a\x35\xc6\x83\x56\xba\x64\x66\x88\xc5\xe3\xf8\xa0\x96\x59\x2f\x83\x41\x2d\x59"
    "\xeb\x33\xc8\xa5\x68\x9e\x06\xb9\x74\x5d\x3d\x83\x5c\x26\xf1\x34\xc8\xa5\xc7\xdb\x07\xbd\x4c\xb1\x3e\xe8\xa5\xc7"
    "\x3c\xa1\x97\x12\xe7\x07\xbd\x34\x65\x90\x4b\x15\x4f\x87\x5c\x4c\xb7\xdd\x21\x97\xa6\x79\x3a\xe4\x52\xe2\x27\x04"
    "\xb9\x98\x58\x3b\xe4\xd2\xf4\xc4\x3b\xe4\x52\xc5\xcc\xe9\x9f\x28\xce\x01\x72\xc9\x31\x1e\xe5\xa2\xeb\xe7\xd4\x4b"
    "\xdd\xfd\x02";

std::string dynamic_text() {
    std::string out;
    for (int i = 0; i < 40; ++i) {
        out += std::format("line {}: the quick brown fox jumps over the lazy dog {}\n", i, i * i % 97);
    }
    return out;
}

// A zip made on Unix: `pkg/` (a directory), `pkg/bin/tool` (deflated, mode 755) and
// `pkg/README` (stored, mode 644).
constexpr char kZip[] =
    "\x50\x4b\x03\x04\x14\x00\x00\x00\x00\x00\x00\x00\x21\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x04\x00"
    "\x00\x00\x70\x6b\x67\x2f\x50\x4b\x03\x04\x14\x00\x00\x00\x08\x00\x00\x00\x21\x00\xf4\x48\x39\x12\x18\x00\x00\x00"
    "\x28\x00\x00\x00\x0c\x00\x00\x00\x70\x6b\x67\x2f\x62\x69\x6e\x2f\x74\x6f\x6f\x6c\x53\x56\xd4\x4f\xca\xcc\xd3\x2f"
    "\xce\xe0\x4a\x4d\xce\xc8\x57\x28\xc9\xcf\xcf\xc1\x46\x70\x01\x00\x50\x4b\x03\x04\x14\x00\x00\x00\x00\x00\x00\x00"
    "\x21\x00\x05\xa6\xa1\xe5\x08\x00\x00\x00\x08\x00\x00\x00\x0a\x00\x00\x00\x70\x6b\x67\x2f\x52\x45\x41\x44\x4d\x45"
    "\x72\x65\x61\x64\x20\x6d\x65\x0a\x50\x4b\x01\x02\x14\x03\x14\x00\x00\x00\x00\x00\x00\x00\x21\x00\x00\x00\x00\x00"
    "\x00\x00\x00\x00\x00\x00\x00\x00\x04\x00\x00\x00\x00\x00\x00\x00\x00\x00\x10\x00\xed\x41\x00\x00\x00\x00\x70\x6b"
    "\x67\x2f\x50\x4b\x01\x02\x14\x03\x14\x00\x00\x00\x08\x00\x00\x00\x21\x00\xf4\x48\x39\x12\x18\x00\x00\x00\x28\x00"
    "\x00\x00\x0c\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xed\x81\x22\x00\x00\x00\x70\x6b\x67\x2f\x62\x69\x6e\x2f"
    "\x74\x6f\x6f\x6c\x50\x4b\x01\x02\x14\x03\x14\x00\x00\x00\x00\x00\x00\x00\x21\x00\x05\xa6\xa1\xe5\x08\x00\x00\x00"
    "\x08\x00\x00\x00\x0a\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xa4\x81\x64\x00\x00\x00\x70\x6b\x67\x2f\x52\x45"
    "\x41\x44\x4d\x45\x50\x4b\x05\x06\x00\x00\x00\x00\x03\x00\x03\x00\xa4\x00\x00\x00\x94\x00\x00\x00\x00\x00";

// A zip whose only entry is `../evil`.
constexpr char kEvilZip[] =
    "\x50\x4b\x03\x04\x14\x00\x00\x00\x00\x00\xe3\x96\x7b\x5d\x83\x16\xdc\x8c\x01\x00\x00\x00\x01\x00\x00\x00\x07\x00"
    "\x00\x00\x2e\x2e\x2f\x65\x76\x69\x6c\x78\x50\x4b\x01\x02\x14\x03\x14\x00\x00\x00\x00\x00\xe3\x96\x7b\x5d\x83\x16"
    "\xdc\x8c\x01\x00\x00\x00\x01\x00\x00\x00\x07\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x80\x01\x00\x00\x00\x00"
    "\x2e\x2e\x2f\x65\x76\x69\x6c\x50\x4b\x05\x06\x00\x00\x00\x00\x01\x00\x01\x00\x35\x00\x00\x00\x26\x00\x00\x00\x00"
    "\x00";

template <std::size_t N>
std::string_view bytes(const char (&data)[N]) {
    return {data, N - 1}; // without the literal's terminating NUL
}

/// A fresh temporary directory, removed afterwards.
class TempDir {
public:
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path_ = std::filesystem::temp_directory_path(ec) / std::format("cx-test-{:x}", rd());
        std::filesystem::create_directories(path_, ec);
    }
    ~TempDir() { (void)fs::remove_all(path_); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

/// Sets an environment variable for the lifetime of the object, restoring it afterwards.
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

} // namespace

TEST_CASE("zip: inflate fixed and dynamic Huffman blocks") {
    auto fixed = zip::inflate(bytes(kFixed));
    REQUIRE_OK(fixed);
    CHECK_EQ(*fixed, std::string{"hello, hello, hello, hello!"});
    auto dynamic = zip::inflate(bytes(kDynamic));
    REQUIRE_OK(dynamic);
    CHECK_EQ(*dynamic, dynamic_text());
}

TEST_CASE("zip: inflate stored blocks (cx's own gzip writer)") {
    // archive::gzip writes stored blocks of up to 64 KiB: a gzip header of 10 bytes,
    // then raw deflate, then CRC-32 and size (8 bytes).
    std::string data;
    for (int i = 0; i < 100'000; ++i) {
        data += static_cast<char>(i * 7 % 251);
    }
    const auto gz = archive::gzip(data);
    auto out = zip::inflate(std::string_view{gz}.substr(10, gz.size() - 18));
    REQUIRE_OK(out);
    CHECK(*out == data);
}

TEST_CASE("zip: inflate rejects truncated, invalid and oversized data") {
    CHECK_ERR(zip::inflate(bytes(kDynamic).substr(0, 100)));
    CHECK_ERR(zip::inflate(bytes(kFixed).substr(0, 5)));
    CHECK_ERR(zip::inflate("\x07")); // block type 3
    CHECK_ERR(zip::inflate(""));
    auto limited = zip::inflate(bytes(kDynamic), 100);
    REQUIRE(!limited);
    CHECK(limited.error().message().find("larger than its recorded size") != std::string::npos);
}

TEST_CASE("zip: entries, contents and modes") {
    auto list = zip::entries(bytes(kZip));
    REQUIRE_OK(list);
    REQUIRE(list->size() == 3);
    CHECK_EQ((*list)[0].name, std::string{"pkg/"});
    CHECK((*list)[0].is_directory());
    CHECK_EQ((*list)[1].name, std::string{"pkg/bin/tool"});
    CHECK_EQ((*list)[1].method, std::uint16_t{8});
    CHECK_EQ((*list)[1].mode & 0777U, 0755U);
    CHECK_EQ((*list)[2].method, std::uint16_t{0});
    auto tool = zip::read(bytes(kZip), (*list)[1]);
    REQUIRE_OK(tool);
    CHECK_EQ(*tool, std::string{"#!/bin/sh\necho tool tool tool tool tool\n"});
    auto readme = zip::read(bytes(kZip), (*list)[2]);
    REQUIRE_OK(readme);
    CHECK_EQ(*readme, std::string{"read me\n"});
}

TEST_CASE("zip: a wrong CRC-32 is an error") {
    auto list = zip::entries(bytes(kZip));
    REQUIRE_OK(list);
    auto entry = (*list)[2];
    entry.crc ^= 1;
    auto content = zip::read(bytes(kZip), entry);
    REQUIRE(!content);
    CHECK(content.error().message().find("CRC-32") != std::string::npos);
}

TEST_CASE("zip: extract keeps executable bits") {
    TempDir dir;
    REQUIRE_OK(zip::extract(bytes(kZip), dir.path()));
    auto readme = fs::read_file(dir.path() / "pkg" / "README");
    REQUIRE_OK(readme);
    CHECK_EQ(*readme, std::string{"read me\n"});
#ifndef _WIN32
    std::error_code ec;
    const auto perms = std::filesystem::status(dir.path() / "pkg" / "bin" / "tool", ec).permissions();
    CHECK((perms & std::filesystem::perms::owner_exec) != std::filesystem::perms::none);
    const auto plain = std::filesystem::status(dir.path() / "pkg" / "README", ec).permissions();
    CHECK((plain & std::filesystem::perms::owner_exec) == std::filesystem::perms::none);
#endif
}

TEST_CASE("zip: extract refuses names outside the directory") {
    TempDir dir;
    auto r = zip::extract(bytes(kEvilZip), dir.path() / "inner");
    REQUIRE(!r);
    CHECK(r.error().message().find("outside its directory") != std::string::npos);
    CHECK(!fs::exists(dir.path() / "evil"));
}

TEST_CASE("zip: not a zip archive") {
    CHECK_ERR(zip::entries("hello"));
    CHECK_ERR(zip::entries(std::string(100, 'x')));
    // A truncated archive loses its end record.
    CHECK_ERR(zip::entries(bytes(kZip).substr(0, 200)));
}

TEST_CASE("provision: version numbers in --version output") {
    CHECK_EQ(provision::parse_version("cmake version 3.28.3\n\nCMake suite maintained by Kitware").value_or(""),
             std::string{"3.28.3"});
    CHECK_EQ(provision::parse_version("1.11.1\n").value_or(""), std::string{"1.11.1"});
    CHECK_EQ(provision::parse_version("Ubuntu clang-format version 18.1.3 (1ubuntu1)").value_or(""),
             std::string{"18.1.3"});
    CHECK_EQ(provision::parse_version("clang-format-19 version 19.1.0").value_or(""), std::string{"19.1.0"});
    CHECK_EQ(provision::parse_version("cmake3 version 3.20.2").value_or(""), std::string{"3.20.2"});
    CHECK(!provision::parse_version("no version here 42"));
}

TEST_CASE("provision: comparing versions") {
    CHECK(provision::at_least("3.25.0", "3.25"));
    CHECK(provision::at_least("3.28.3", "3.25"));
    CHECK(provision::at_least("4.0", "3.25"));
    CHECK(provision::at_least("3.25.0-rc1", "3.25"));
    CHECK(!provision::at_least("3.24.9", "3.25"));
    CHECK(!provision::at_least("3.9", "3.25"));
    CHECK(!provision::at_least("2.8.12", "3.25"));
}

TEST_CASE("provision: tool names") {
    for (const auto tool : provision::kTools) {
        CHECK(provision::from_name(provision::name(tool)) == tool);
    }
    // vcpkg, make and autoreconf are only ever found, never downloaded.
    for (const auto tool : {provision::Tool::Vcpkg, provision::Tool::Make, provision::Tool::Autoreconf}) {
        CHECK(provision::pinned_version(tool).empty());
        CHECK(!provision::downloadable(tool));
    }
    for (const auto tool : provision::kDefaultInstall) {
        CHECK(!provision::pinned_version(tool).empty());
    }
    CHECK(!provision::pinned_version(provision::Tool::Python).empty());
    CHECK(!provision::pinned_version(provision::Tool::SCons).empty());
    CHECK(!provision::from_name("gmake"));
}

TEST_CASE("provision: every pinned download exists for the common platforms") {
    // CI runs on these; a missing entry would make `auto` fail there.
    const auto platform = provision::host_platform();
    if (platform && (*platform == "linux-x86_64" || *platform == "macos-aarch64" || *platform == "windows-x86_64")) {
        for (const auto tool : provision::kTools) {
            CHECK(provision::downloadable(tool) == !provision::pinned_version(tool).empty());
        }
    }
}

TEST_CASE("provision: mirrors keep the file name") {
    const std::string url = "https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-linux.zip";
    CHECK_EQ(provision::download_url(url, provision::Tool::Ninja, ""), url);
    CHECK_EQ(provision::download_url(url, provision::Tool::Ninja, "https://mirror.example/tools/"),
             std::format("https://mirror.example/tools/ninja/{}/ninja-linux.zip",
                         provision::pinned_version(provision::Tool::Ninja)));
}

TEST_CASE("provision: settings come from CX_<TOOL> first") {
    {
        ScopedEnv env{"CX_CLANG_FORMAT", "managed"};
        const auto s = provision::setting(provision::Tool::ClangFormat);
        CHECK_EQ(s.value, std::string{"managed"});
        CHECK_EQ(s.origin, std::string{"environment variable `CX_CLANG_FORMAT`"});
    }
    ScopedEnv unset{"CX_CLANG_FORMAT", ""};
    const auto s = provision::setting(provision::Tool::ClangFormat);
    CHECK_EQ(s.value, std::string{"auto"});
    CHECK_EQ(s.origin, std::string{"default"});
}

TEST_CASE("provision: a configured program that does not exist is an error") {
    ScopedEnv env{"CX_CLANG_TIDY", "/nonexistent/clang-tidy"};
    auto choice = provision::choose(provision::Tool::ClangTidy);
    REQUIRE(!choice);
    CHECK(choice.error().message().find("`tools.clang-tidy` is set to `/nonexistent/clang-tidy`") !=
          std::string::npos);
    CHECK(choice.error().message().find("CX_CLANG_TIDY") != std::string::npos);
}

TEST_CASE("provision: managed tools are downloaded only when missing") {
    TempDir home;
    ScopedEnv cache{"CX_HOME", home.path().string()};
    ScopedEnv env{"CX_NINJA", "managed"};
    if (!provision::downloadable(provision::Tool::Ninja)) {
        return;
    }
    auto choice = provision::choose(provision::Tool::Ninja);
    REQUIRE_OK(choice);
    CHECK(choice->download);
    CHECK(!choice->found);
}

TEST_CASE("provision: Ninja with \"system\" falls back to CMake's default generator") {
    ScopedEnv env{"CX_NINJA", "system"};
    ScopedEnv path{"PATH", "/nonexistent"};
    auto choice = provision::choose(provision::Tool::Ninja);
    REQUIRE_OK(choice);
    CHECK(!choice->found);
    CHECK(!choice->download);
}

TEST_CASE("provision: CMake with \"system\" and none in PATH says how to fix it") {
    ScopedEnv env{"CX_CMAKE", "system"};
    ScopedEnv path{"PATH", "/nonexistent"};
    auto choice = provision::choose(provision::Tool::CMake);
    REQUIRE(!choice);
    CHECK(choice.error().message().find("`tools.cmake = \"managed\"`") != std::string::npos);
}

TEST_CASE("config: [tools] settings, paths relative to the project") {
    auto table = toml::parse("[tools]\ncmake = \"managed\"\nclang-format = \"bin/clang-format\"\n"
                             "clang-tidy = \"clang-tidy-18\"\nmirror = \"mirror\"\n");
    REQUIRE_OK(table);
    const auto base = std::filesystem::path{"/proj"};
    auto c = config::merge({{.origin = "project config", .table = std::move(*table), .base = base}});
    REQUIRE_OK(c);
    ScopedEnv unset_cmake{"CX_CMAKE", ""};
    ScopedEnv unset_ninja{"CX_NINJA", ""};
    ScopedEnv unset_format{"CX_CLANG_FORMAT", ""};
    ScopedEnv unset_tidy{"CX_CLANG_TIDY", ""};
    ScopedEnv unset_mirror{"CX_TOOLS_MIRROR", ""};
    const auto value = [&](std::string_view name) {
        auto entry = c->tool(name);
        return entry && entry->value.is_string() ? entry->value.as_string() : std::string{"<unset>"};
    };
    CHECK_EQ(value("cmake"), std::string{"managed"});
    CHECK_EQ(value("clang-format"),
             (base / "bin/clang-format").lexically_normal().string());
    CHECK_EQ(value("clang-tidy"), std::string{"clang-tidy-18"});
    CHECK(!c->tool("ninja"));
    CHECK_EQ(c->tools_mirror().value_or(""), (base / "mirror").lexically_normal().string());
    {
        ScopedEnv env{"CX_CMAKE", "/opt/cmake/bin/cmake"};
        CHECK_EQ(value("cmake"), std::string{"/opt/cmake/bin/cmake"});
    }
    CHECK_OK(config::check_key("tools.clang-tidy"));
    CHECK_OK(config::check_key("tools.make"));
    CHECK_ERR(config::check_key("tools.bazel"));
    CHECK_ERR(config::parse_setting("tools.cmake", ""));
}

TEST_CASE("provision: tools without downloads say how to install them") {
    ScopedEnv path{"PATH", "/nonexistent"};
    ScopedEnv root{"VCPKG_ROOT", ""};
    auto make = provision::choose(provision::Tool::Make);
    REQUIRE(!make);
    CHECK(make.error().message().find("`make` was not found in PATH; install GNU make") != std::string::npos);
    ScopedEnv managed{"CX_VCPKG", "managed"};
    auto vcpkg = provision::choose(provision::Tool::Vcpkg);
    REQUIRE(!vcpkg);
    CHECK(vcpkg.error().message().find("cx never downloads vcpkg") != std::string::npos);
}

TEST_CASE("provision: vcpkg is found through VCPKG_ROOT") {
    TempDir root;
#ifdef _WIN32
    const auto program = root.path() / "vcpkg.exe";
#else
    const auto program = root.path() / "vcpkg";
#endif
    REQUIRE_OK(fs::write_file(program, ""));
    ScopedEnv path{"PATH", "/nonexistent"};
    ScopedEnv env{"VCPKG_ROOT", root.path().string()};
    auto choice = provision::choose(provision::Tool::Vcpkg);
    REQUIRE_OK(choice);
    REQUIRE(choice->found.has_value());
    CHECK_EQ(choice->found->program, program);
}

TEST_CASE("provision: a configured SCons runs as it is") {
    TempDir dir;
    const auto program = dir.path() / "my-scons";
    REQUIRE_OK(fs::write_file(program, ""));
    ScopedEnv env{"CX_SCONS", program.string()};
    auto command = provision::scons_command();
    REQUIRE_OK(command);
    CHECK(*command == std::vector<std::string>{program.string()});
}

#ifndef _WIN32
namespace {

/// Writes an executable `conan` into `dir` that prints `version` as Conan does.
void write_conan(const std::filesystem::path& dir, std::string_view version) {
    const auto program = dir / "conan";
    (void)fs::write_file(program, std::format("#!/bin/sh\necho 'Conan version {}'\n", version));
    std::error_code ec;
    std::filesystem::permissions(program, std::filesystem::perms::owner_all, std::filesystem::perm_options::add, ec);
}

} // namespace

TEST_CASE("provision: Conan 1 in PATH is skipped for the pinned Conan 2") {
    TempDir dir;
    TempDir home;
    write_conan(dir.path(), "1.66.0");
    ScopedEnv cache{"CX_HOME", home.path().string()};
    ScopedEnv path{"PATH", dir.path().string()};
    ScopedEnv env{"CX_CONAN", "auto"};
    auto choice = provision::choose(provision::Tool::Conan);
    if (!provision::downloadable(provision::Tool::Conan)) {
        REQUIRE(!choice);
        CHECK(choice.error().message().find("Conan 1.66.0, but cx needs 2.0 or newer") != std::string::npos);
        return;
    }
    REQUIRE_OK(choice);
    CHECK(!choice->found);
    CHECK(choice->download);
    CHECK(choice->reason.find("Conan 1.66.0, but cx needs 2.0 or newer") != std::string::npos);
}

TEST_CASE("provision: a Conan 2 in PATH is used") {
    TempDir dir;
    write_conan(dir.path(), "2.35.0");
    ScopedEnv path{"PATH", dir.path().string()};
    ScopedEnv env{"CX_CONAN", "system"};
    auto choice = provision::choose(provision::Tool::Conan);
    REQUIRE_OK(choice);
    REQUIRE(choice->found.has_value());
    CHECK_EQ(choice->found->version, std::string{"2.35.0"});
}

TEST_CASE("provision: a configured Conan 1 is an error") {
    TempDir dir;
    write_conan(dir.path(), "1.66.0");
    ScopedEnv env{"CX_CONAN", (dir.path() / "conan").string()};
    auto choice = provision::choose(provision::Tool::Conan);
    REQUIRE(!choice);
    CHECK(choice.error().message().find("is Conan 1.66.0, but cx needs 2.0 or newer") != std::string::npos);
}
#endif
