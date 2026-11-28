#include "test.hpp"

#include "cx/formats/archive.hpp"
#include "cx/support/fs.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <random>
#include <string>
#include <string_view>
#include <system_error>

using namespace cx;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        std::random_device rd;
        std::error_code ec;
        path = std::filesystem::temp_directory_path(ec) / std::format("cx-test-archive-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

void octal(std::string& header, std::size_t offset, std::size_t width, std::uint64_t value) {
    const auto digits = std::format("{:0{}o}", value, width - 1);
    header.replace(offset, width - 1, digits);
}

/// One tar entry as other writers make them, with any type, name and link name.
std::string entry(std::string_view name, char type, std::string_view content = {}, std::string_view link = {},
                  std::uint32_t mode = 0644, bool gnu_magic = false) {
    std::string header(512, '\0');
    header.replace(0, std::min<std::size_t>(name.size(), 100), name.substr(0, 100));
    octal(header, 100, 8, mode);
    octal(header, 108, 8, 0);
    octal(header, 116, 8, 0);
    octal(header, 124, 12, content.size());
    octal(header, 136, 12, 0);
    header[156] = type;
    header.replace(157, std::min<std::size_t>(link.size(), 100), link.substr(0, 100));
    header.replace(257, 8,
                   gnu_magic ? std::string_view{"ustar  \0", 8}
                             : std::string_view{"ustar\0"
                                                "00",
                                                8});
    header.replace(148, 8, 8, ' ');
    std::uint64_t sum = 0;
    for (const unsigned char c : header) {
        sum += c;
    }
    octal(header, 148, 7, sum);
    std::string out = header + std::string{content};
    out.append((512 - content.size() % 512) % 512, '\0');
    return out;
}

std::string pax_record(std::string_view key, std::string_view value) {
    // The length counts itself, so find the fixed point.
    std::size_t length = key.size() + value.size() + 3;
    while (std::format("{} {}={}\n", length, key, value).size() != length) {
        ++length;
    }
    return std::format("{} {}={}\n", length, key, value);
}

std::string end_marker() { return std::string(1024, '\0'); }

std::string read(const std::filesystem::path& file) { return fs::read_file(file).value_or("<missing>"); }

} // namespace

TEST_CASE("archive: cx's own .tar.gz unpacks to the same files") {
    std::string big;
    for (int i = 0; i < 200'000; ++i) {
        big += static_cast<char>(i * 31 % 253);
    }
    // Over ustar's 100 bytes, so it's split into prefix and name; short enough that the
    // extracted path stays under Windows' MAX_PATH (260) in the runner's temp directory.
    const auto long_path = std::string(70, 'd') + "/" + std::string(40, 'f');
    auto tar = archive::tar({{.path = "pkg-1.0.0/cx.toml", .content = "[package]\n"},
                             {.path = "pkg-1.0.0/bin/tool", .content = "#!/bin/sh\n", .executable = true},
                             {.path = "pkg-1.0.0/data.bin", .content = big},
                             {.path = "pkg-1.0.0/" + long_path, .content = "deep"}});
    REQUIRE_OK(tar);
    TempDir dir;
    REQUIRE_OK(archive::extract_tar_gz(archive::gzip(*tar), dir.path));
    CHECK_EQ(read(dir.path / "pkg-1.0.0/cx.toml"), std::string{"[package]\n"});
    CHECK(read(dir.path / "pkg-1.0.0/data.bin") == big);
    CHECK_EQ(read(dir.path / "pkg-1.0.0" / long_path), std::string{"deep"});
#ifndef _WIN32
    using std::filesystem::perms;
    std::error_code ec;
    const auto tool = std::filesystem::status(dir.path / "pkg-1.0.0/bin/tool", ec).permissions();
    CHECK((tool & perms::owner_exec) != perms::none);
    const auto toml = std::filesystem::status(dir.path / "pkg-1.0.0/cx.toml", ec).permissions();
    CHECK((toml & perms::owner_exec) == perms::none);
#endif
}

TEST_CASE("archive: strip_components and only") {
    auto tar = archive::tar({{.path = "top/a.txt", .content = "a"}, {.path = "top/sub/b.txt", .content = "b"}});
    REQUIRE_OK(tar);
    TempDir stripped;
    REQUIRE_OK(archive::untar(*tar, stripped.path, {.strip_components = 1}));
    CHECK_EQ(read(stripped.path / "a.txt"), std::string{"a"});
    CHECK_EQ(read(stripped.path / "sub/b.txt"), std::string{"b"});
    CHECK(!fs::exists(stripped.path / "top"));

    TempDir only;
    REQUIRE_OK(archive::untar(*tar, only.path, {.only = {"top/sub/b.txt"}}));
    CHECK_EQ(read(only.path / "top/sub/b.txt"), std::string{"b"});
    CHECK(!fs::exists(only.path / "top/a.txt"));

    TempDir missing;
    auto r = archive::untar(*tar, missing.path, {.only = {"top/nope"}});
    REQUIRE(!r);
    CHECK(r.error().message().find("has no `top/nope`") != std::string::npos);
}

TEST_CASE("archive: pax and GNU long names, directories, ./ prefixes") {
    const auto pax_name = "p/" + std::string(150, 'x') + ".txt";
    const auto gnu_name = "g/" + std::string(150, 'y') + ".txt";
    const auto tar = entry("./", '5') + entry("./p/", '5') +
                     entry("PaxHeaders/x", 'x', pax_record("path", pax_name) + pax_record("mtime", "1.5")) +
                     entry("truncated-name", '0', "from pax") +
                     entry("././@LongLink", 'L', gnu_name + std::string(1, '\0'), {}, 0644, true) +
                     entry("truncated-too", '0', "from gnu", {}, 0644, true) + entry("./plain.txt", '0', "plain") +
                     end_marker();
    TempDir dir;
    REQUIRE_OK(archive::untar(tar, dir.path));
    CHECK_EQ(read(dir.path / pax_name), std::string{"from pax"});
    CHECK_EQ(read(dir.path / gnu_name), std::string{"from gnu"});
    CHECK_EQ(read(dir.path / "plain.txt"), std::string{"plain"});
    CHECK(!fs::exists(dir.path / "truncated-name"));
}

TEST_CASE("archive: base-256 sizes, an archive without an end marker") {
    auto tar = entry("big.txt", '0', "0123456789");
    // GNU's base-256 form of 10: high bit set, big-endian.
    tar.replace(124, 12, std::string{"\x80\0\0\0\0\0\0\0\0\0\0\x0a", 12});
    tar.replace(148, 8, 8, ' ');
    std::uint64_t sum = 0;
    for (std::size_t i = 0; i < 512; ++i) {
        sum += static_cast<unsigned char>(tar[i]);
    }
    tar.replace(148, 7, std::format("{:06o}", sum) + std::string(1, '\0'));
    TempDir dir;
    REQUIRE_OK(archive::untar(tar, dir.path));
    CHECK_EQ(read(dir.path / "big.txt"), std::string{"0123456789"});
}

TEST_CASE("archive: hard and symbolic links") {
    const auto tar = entry("pkg/lib/real.txt", '0', "real") + entry("pkg/lib/hard.txt", '1', {}, "pkg/lib/real.txt") +
                     entry("pkg/bin/link", '2', {}, "../lib/real.txt") + entry("pkg/libdir", '2', {}, "lib") +
                     end_marker();
    TempDir dir;
    REQUIRE_OK(archive::untar(tar, dir.path));
    CHECK_EQ(read(dir.path / "pkg/lib/hard.txt"), std::string{"real"});
    CHECK_EQ(read(dir.path / "pkg/bin/link"), std::string{"real"});
    CHECK_EQ(read(dir.path / "pkg/libdir/real.txt"), std::string{"real"});

    // Stripped, a hard link's target is stripped too.
    TempDir stripped;
    REQUIRE_OK(archive::untar(tar, stripped.path, {.strip_components = 1}));
    CHECK_EQ(read(stripped.path / "lib/hard.txt"), std::string{"real"});
}

TEST_CASE("archive: names and links that would leave the destination") {
    for (const auto* name : {"../evil", "a/../../evil", "/etc/evil", "a\\..\\evil"}) {
        TempDir dir;
        auto r = archive::untar(entry(name, '0', "x") + end_marker(), dir.path);
        REQUIRE(!r);
        CHECK(r.error().message().find("outside its directory") != std::string::npos);
    }
    for (const auto* target : {"/etc/passwd", "../../outside", "a/../../.."}) {
        TempDir dir;
        auto r = archive::untar(entry("pkg/link", '2', {}, target) + end_marker(), dir.path);
        REQUIRE(!r);
        CHECK(r.error().message().find("outside the archive") != std::string::npos);
    }
    TempDir dir;
    auto r = archive::untar(entry("pkg/hard", '1', {}, "pkg/nothing") + end_marker(), dir.path);
    REQUIRE(!r);
    CHECK(r.error().message().find("not a file in it") != std::string::npos);
}

TEST_CASE("archive: damaged and unknown data") {
    TempDir dir;
    auto not_tar = archive::untar(std::string(512, 'x'), dir.path);
    REQUIRE(!not_tar);
    CHECK_EQ(not_tar.error().message(), std::string{"not a tar archive"});

    auto tar = entry("a.txt", '0', "hello") + end_marker();
    CHECK_ERR(archive::untar(std::string_view{tar}.substr(0, 512 + 3), dir.path)); // data cut off
    tar[0] = 'b';                                                                  // checksum no longer matches
    CHECK_ERR(archive::untar(tar, dir.path));
    CHECK_ERR(archive::untar(entry("sparse", 'S', "x") + end_marker(), dir.path));
    CHECK_ERR(archive::untar(entry("PaxHeaders/x", 'x', "nonsense") + end_marker(), dir.path));
    // Devices and FIFOs are skipped.
    REQUIRE_OK(archive::untar(entry("fifo", '6') + end_marker(), dir.path));
    CHECK(!fs::exists(dir.path / "fifo"));
}

TEST_CASE("archive: gunzip members, trailers and limits") {
    const std::string one = "first member ";
    const std::string two(70'000, 'z');
    const auto gz = archive::gzip(one) + archive::gzip(two);
    auto out = archive::gunzip(gz);
    REQUIRE_OK(out);
    CHECK(*out == one + two);
    CHECK_OK(archive::gunzip(archive::gzip(one) + std::string(16, '\0'))); // padding after the last member

    auto damaged = archive::gzip(two);
    damaged[damaged.size() - 6] ^= 1; // CRC-32
    auto crc = archive::gunzip(damaged);
    REQUIRE(!crc);
    CHECK(crc.error().message().find("CRC-32") != std::string::npos);

    CHECK_ERR(archive::gunzip(std::string_view{gz}.substr(0, 20)));
    CHECK_ERR(archive::gunzip("not gzip at all, not at all"));
    CHECK_ERR(archive::gunzip(archive::gzip(two), 1000));
    CHECK_OK(archive::gunzip(archive::gzip(two), two.size()));
}
