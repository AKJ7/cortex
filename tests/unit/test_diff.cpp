/**
 * @file test_diff.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for reading and applying unified diffs.
 */
#include "test.hpp"

#include "cx/fetch/patch.hpp"
#include "cx/formats/diff.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/project/manifest.hpp"
#include "cx/resolve/lockfile.hpp"
#include "cx/support/fs.hpp"

#include <cstdlib>

#include <filesystem>
#include <format>
#include <random>
#include <string>

using namespace cx;

namespace {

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

/// Points CX_HOME somewhere else for the lifetime of the object.
class ScopedHome {
public:
    explicit ScopedHome(const std::filesystem::path& dir) {
        if (const char* old = std::getenv("CX_HOME")) {
            old_ = old;
        }
        set(dir.string().c_str());
    }
    ~ScopedHome() { set(old_ ? old_->c_str() : nullptr); }
    ScopedHome(const ScopedHome&) = delete;
    ScopedHome& operator=(const ScopedHome&) = delete;

private:
    static void set(const char* value) {
#ifdef _WIN32
        _putenv_s("CX_HOME", value != nullptr ? value : "");
#else
        if (value != nullptr) {
            ::setenv("CX_HOME", value, 1);
        } else {
            ::unsetenv("CX_HOME");
        }
#endif
    }
    std::optional<std::string> old_;
};

constexpr std::string_view kOriginal = "one\ntwo\nthree\nfour\nfive\nsix\nseven\neight\nnine\nten\n";

/// What `git diff` writes for two changes, a new file and a deleted one.
constexpr std::string_view kGitDiff = R"(From 1234 Mon Sep 17 00:00:00 2001
Subject: [PATCH] fix things

diff --git a/src/numbers.txt b/src/numbers.txt
index 1111111..2222222 100644
--- a/src/numbers.txt
+++ b/src/numbers.txt
@@ -1,4 +1,4 @@
 one
-two
+TWO
 three
 four
@@ -7,4 +7,5 @@ six
 seven
 eight
 nine
+nine and a half
 ten
diff --git a/NEW.md b/NEW.md
new file mode 100644
index 0000000..3333333
--- /dev/null
+++ b/NEW.md
@@ -0,0 +1,2 @@
+# New
+file
diff --git a/old.txt b/old.txt
deleted file mode 100644
index 4444444..0000000
--- a/old.txt
+++ /dev/null
@@ -1 +0,0 @@
-bye
)";

} // namespace

TEST_CASE("diff: reading git diffs") {
    const auto parsed = diff::parse(kGitDiff, "fix.patch");
    REQUIRE_OK(parsed);
    REQUIRE(parsed->size() == 3u);
    const auto& numbers = (*parsed)[0];
    CHECK(numbers.git);
    CHECK_EQ(numbers.old_path, std::optional<std::string>{"a/src/numbers.txt"});
    REQUIRE(numbers.hunks.size() == 2u);
    CHECK_EQ(numbers.hunks[1].old_start, std::size_t{7});
    CHECK_EQ(numbers.hunks[1].new_count, std::size_t{5});
    CHECK(!(*parsed)[1].old_path.has_value());
    CHECK(!(*parsed)[2].new_path.has_value());
    CHECK_EQ((*parsed)[2].hunks.front().old_count, std::size_t{1});
}

TEST_CASE("diff: applying to a directory") {
    TempDir dir;
    REQUIRE_OK(fs::write_file(dir.path / "src/numbers.txt", kOriginal));
    REQUIRE_OK(fs::write_file(dir.path / "old.txt", "bye\n"));
    const auto parsed = diff::parse(kGitDiff, "fix.patch");
    REQUIRE_OK(parsed);
    REQUIRE_OK(diff::apply_to(*parsed, dir.path, "fix.patch"));
    CHECK_EQ(*fs::read_file(dir.path / "src/numbers.txt"),
             std::string{"one\nTWO\nthree\nfour\nfive\nsix\nseven\neight\nnine\nnine and a half\nten\n"});
    CHECK_EQ(*fs::read_file(dir.path / "NEW.md"), std::string{"# New\nfile\n"});
    CHECK(!fs::exists(dir.path / "old.txt"));
}

TEST_CASE("diff: hunks that moved apply with an offset, changed context doesn't") {
    const auto parsed = diff::parse("--- a/f\n+++ b/f\n@@ -3,3 +3,3 @@\n three\n-four\n+FOUR\n five\n", "p");
    REQUIRE_OK(parsed);
    // Two lines were added at the top since the patch was written.
    const auto moved = diff::apply(parsed->front(), std::string{"zero\nhalf\n"} + std::string{kOriginal}, "f");
    REQUIRE_OK(moved);
    CHECK(moved->value().find("three\nFOUR\nfive") != std::string::npos);
    // The context changed: no fuzz, so it doesn't apply, and the message says where.
    const auto changed = diff::apply(parsed->front(), std::string{"one\ntwo\nTHREE\nfour\nfive\n"}, "f");
    REQUIRE(!changed);
    CHECK(changed.error().message().find("hunk #1 of `f` (patch line 3) doesn't apply") != std::string::npos);
}

TEST_CASE("diff: files without a final newline") {
    const auto text = std::string{"--- a/f\n+++ b/f\n@@ -1,2 +1,2 @@\n a\n-b\n\\ No newline at end of file\n+b\n"};
    const auto parsed = diff::parse(text, "p");
    REQUIRE_OK(parsed);
    CHECK(parsed->front().hunks.front().old_no_newline);
    CHECK(!parsed->front().hunks.front().new_no_newline);
    const auto fixed = diff::apply(parsed->front(), std::string{"a\nb"}, "f");
    REQUIRE_OK(fixed);
    CHECK_EQ(fixed->value(), std::string{"a\nb\n"});
    // The file has a newline, so the hunk's claim that it doesn't is wrong.
    CHECK_ERR(diff::apply(parsed->front(), std::string{"a\nb\n"}, "f"));
    // The other way round: a newline is removed.
    const auto removing = diff::parse("--- a/f\n+++ b/f\n@@ -1 +1 @@\n-x\n+x\n\\ No newline at end of file\n", "p");
    REQUIRE_OK(removing);
    CHECK_EQ(diff::apply(removing->front(), std::string{"x\n"}, "f")->value(), std::string{"x"});
}

TEST_CASE("diff: paths of diff -u and errors") {
    TempDir dir;
    REQUIRE_OK(fs::write_file(dir.path / "x.c", "int x;\n"));
    REQUIRE_OK(fs::write_file(dir.path / "src/y.c", "int y;\n"));
    const auto one = diff::parse("--- x.c\n+++ x.c.new\n@@ -1 +1 @@\n-int x;\n+long x;\n", "p");
    REQUIRE_OK(one);
    CHECK_EQ(*diff::target_path(one->front(), dir.path), std::string{"x.c"});
    const auto trees =
        diff::parse("--- zlib-1.3/src/y.c\t2026-01-01\n+++ zlib-fixed/src/y.c\n@@ -1 +1 @@\n-int y;\n+long y;\n", "p");
    REQUIRE_OK(trees);
    CHECK_EQ(*diff::target_path(trees->front(), dir.path), std::string{"src/y.c"});
    const auto escape = diff::parse("--- a/../../etc/passwd\n+++ b/../../etc/passwd\n@@ -1 +1 @@\n-a\n+b\n", "p");
    REQUIRE_OK(escape);
    CHECK_ERR(diff::apply_to(*escape, dir.path, "p"));

    CHECK_ERR(diff::parse("just some text\n", "p"));
    CHECK_ERR(diff::parse("diff --git a/i.png b/i.png\nGIT binary patch\nliteral 10\n", "p"));
    CHECK_ERR(diff::parse("--- a/f\n+++ b/f\n@@ -1,3 +1,3 @@\n a\n-b\n", "p")); // cut off
    // Changing a file that doesn't exist, or creating one that does.
    const auto missing = diff::parse("--- a/nope\n+++ b/nope\n@@ -1 +1 @@\n-a\n+b\n", "p");
    REQUIRE_OK(missing);
    CHECK_ERR(diff::apply_to(*missing, dir.path, "p"));
    const auto exists = diff::parse("--- /dev/null\n+++ b/x.c\n@@ -0,0 +1 @@\n+int x;\n", "p");
    REQUIRE_OK(exists);
    CHECK_ERR(diff::apply_to(*exists, dir.path, "p"));
}

TEST_CASE("diff: CRLF files keep their line endings") {
    const auto parsed = diff::parse("--- a/f\n+++ b/f\n@@ -1,2 +1,2 @@\n a\r\n-b\r\n+c\r\n", "p");
    REQUIRE_OK(parsed);
    const auto out = diff::apply(parsed->front(), std::string{"a\r\nb\r\n"}, "f");
    REQUIRE_OK(out);
    CHECK_EQ(out->value(), std::string{"a\r\nc\r\n"});
}

TEST_CASE("patch: [patch.<name>] in cx.toml") {
    TempDir dir;
    const auto parse = [&](std::string_view extra) {
        return parse_manifest(std::format("[package]\nname = \"app\"\n[dependencies]\nzlib = \"^1\"\n{}", extra),
                              dir.path);
    };
    const auto files = parse("[patch.zlib]\nfiles = [\"patches/a.patch\", \"patches/b.patch\"]\n");
    REQUIRE_OK(files);
    REQUIRE(files->patches.contains("zlib"));
    const auto& spec = files->patches.at("zlib");
    CHECK_EQ(spec.files.size(), std::size_t{2});
    CHECK_EQ(spec.files.front(), (dir.path / "patches/a.patch").lexically_normal());
    CHECK(!spec.source.has_value());
    CHECK_EQ(needed_cx_version(*files).second, std::string{"[patch.<name>]"});

    const auto git = parse("[patch.fmt]\ngit = \"https://example.com/fmt\"\nbranch = \"fix\"\nfiles = [\"x.patch\"]\n");
    REQUIRE_OK(git);
    REQUIRE(git->patches.at("fmt").source.has_value());
    CHECK(git->patches.at("fmt").source->kind == Dependency::Kind::Git);
    CHECK_EQ(git->patches.at("fmt").source->git.branch, std::optional<std::string>{"fix"});

    CHECK_ERR(parse("[patch.zlib]\n"));                                             // nothing to do
    CHECK_ERR(parse("[patch.zlib]\npath = \"../z\"\nfiles = [\"a.patch\"]\n"));     // edit a path directly
    CHECK_ERR(parse("[patch.zlib]\npath = \"../z\"\ngit = \"https://x\"\n"));       // one source
    CHECK_ERR(parse("[patch.zlib]\ntag = \"v1\"\nfiles = [\"a.patch\"]\n"));        // tag without git
    CHECK_ERR(parse("[patch.zlib]\nfiles = [\"a.patch\"]\nversion = \"1.0.0\"\n")); // version without a source
    CHECK_ERR(parse("[patch.zlib]\nfile = [\"a.patch\"]\n"));                       // unknown key
    CHECK_ERR(parse_manifest("[package]\nname = \"app\"\n[dependencies]\nzlib = { path = \"../z\" }\n"
                             "[patch.zlib]\ngit = \"https://x\"\n",
                             dir.path)); // two sources for one name
}

TEST_CASE("patch: cx.lock records the patches' hashes") {
    Lockfile lock;
    lock.packages.push_back({.name = "zlib",
                             .version = "1.3.1",
                             .source = "registry+file:///index",
                             .commit = std::nullopt,
                             .checksum = "sha256:aa",
                             .dependencies = {},
                             .patches = {"sha256:bb", "sha256:cc"}});
    lock.packages.push_back({.name = "fmt", .version = "11.0.0", .source = "registry+file:///index"});
    const auto text = serialize_lockfile(lock);
    CHECK(text.find("patches = [\"sha256:bb\", \"sha256:cc\"]\n") != std::string::npos);
    const auto fmt_start = text.find("name = \"fmt\"");
    const auto fmt_block = text.substr(fmt_start, text.find("[[package]]", fmt_start) - fmt_start);
    CHECK_EQ(fmt_block.find("patches"), std::string::npos); // no patches: no line
    TempDir dir;
    REQUIRE_OK(fs::write_file(dir.path / "cx.lock", text));
    const auto again = load_lockfile(dir.path / "cx.lock");
    REQUIRE_OK(again);
    CHECK(again->find("zlib")->patches == (std::vector<std::string>{"sha256:bb", "sha256:cc"}));
    CHECK(again->find("fmt")->patches.empty());
}

TEST_CASE("patch: patched copies in the cache") {
    TempDir dir;
    const ScopedHome home{dir.path / "home"};
    const auto source = dir.path / "zlib-1.0.0";
    REQUIRE_OK(fs::write_file(source / "cx.toml", "[package]\nname = \"zlib\"\n"));
    REQUIRE_OK(fs::write_file(source / "src/numbers.txt", kOriginal));
    REQUIRE_OK(fs::write_file(source / "old.txt", "bye\n"));
    REQUIRE_OK(fs::write_file(dir.path / "fix.patch", kGitDiff));
    PatchSpec spec{.name = "zlib", .files = {dir.path / "fix.patch"}, .files_as_written = {"fix.patch"}, .source = {}};
    const auto hashes = patch::hashes(spec);
    REQUIRE_OK(hashes);
    CHECK_EQ(hashes->front(), "sha256:" + sha256_hex(kGitDiff));
    const patch::Request request{
        .name = "zlib", .version = "1.0.0", .source = source, .identity = "sha256:aa", .spec = spec, .hashes = *hashes};
    const auto patched = patch::apply(request);
    REQUIRE_OK(patched);
    CHECK(patched->string().find("patched") != std::string::npos);
    CHECK(fs::read_file(*patched / "src/numbers.txt")->find("TWO") != std::string::npos);
    CHECK(fs::exists(*patched / "NEW.md"));
    CHECK(!fs::exists(*patched / "old.txt"));
    // The pristine sources are untouched, and the copy is reused.
    CHECK_EQ(*fs::read_file(source / "src/numbers.txt"), std::string{kOriginal});
    const auto again = patch::apply(request);
    REQUIRE_OK(again);
    CHECK_EQ(*again, *patched);

    // A patch for another version: the message says which patch, where, and what to check.
    PatchSpec stale = spec;
    REQUIRE_OK(fs::write_file(dir.path / "stale.patch", "--- a/src/numbers.txt\n+++ b/src/numbers.txt\n@@ -1 +1 @@\n"
                                                        "-uno\n+UNO\n"));
    stale.files = {dir.path / "stale.patch"};
    stale.files_as_written = {"stale.patch"};
    const auto stale_hashes = patch::hashes(stale);
    REQUIRE_OK(stale_hashes);
    const auto failed = patch::apply({.name = "zlib",
                                      .version = "1.0.0",
                                      .source = source,
                                      .identity = "sha256:aa",
                                      .spec = stale,
                                      .hashes = *stale_hashes});
    REQUIRE(!failed);
    CHECK(failed.error().message().find("`stale.patch`") != std::string::npos);
    CHECK(failed.error().message().find("cx tree -i zlib") != std::string::npos);
    // A missing patch file.
    PatchSpec missing = spec;
    missing.files = {dir.path / "nope.patch"};
    missing.files_as_written = {"nope.patch"};
    CHECK_ERR(patch::hashes(missing));
}

TEST_CASE("patch: a patch file checked out with CRLF line ends") {
    const auto crlf = [](std::string_view text) {
        std::string out;
        for (const char c : text) {
            out += c == '\n' ? std::string{"\r\n"} : std::string{c};
        }
        return out;
    };
    TempDir dir;
    const ScopedHome home{dir.path / "home"};
    const auto file = dir.path / "fix.patch";
    const PatchSpec spec{.name = "p", .files = {file}, .files_as_written = {"fix.patch"}, .source = {}};
    const auto patched = [&](const std::string& name, const std::string& source) -> Result<std::string> {
        return fs::write_file(dir.path / name / "a.txt", source)
            .and_then([&] { return patch::hashes(spec); })
            .and_then([&](const std::vector<std::string>& hashes) {
                return patch::apply({.name = name,
                                     .version = "1.0.0",
                                     .source = dir.path / name,
                                     .identity = "sha256:aa",
                                     .spec = spec,
                                     .hashes = hashes});
            })
            .and_then([](const std::filesystem::path& copy) { return fs::read_file(copy / "a.txt"); });
    };
    const std::string headers = "--- a/a.txt\n+++ b/a.txt\n@@ -1,2 +1,2 @@\n";
    const std::string body = " one\n-two\n+TWO\n";
    // The lockfile's hash is the committed file's, and the patch applies to sources with LF.
    REQUIRE_OK(fs::write_file(file, crlf(headers + body)));
    const auto hashes = patch::hashes(spec);
    REQUIRE_OK(hashes);
    CHECK_EQ(hashes->front(), "sha256:" + sha256_hex(headers + body));
    const auto lf = patched("lf", "one\ntwo\n");
    REQUIRE_OK(lf);
    CHECK_EQ(*lf, std::string{"one\nTWO\n"});
    // Sources with CRLF themselves: also with the LF headers `git diff` writes.
    const auto same = patched("crlf", "one\r\ntwo\r\n");
    REQUIRE_OK(same);
    CHECK_EQ(*same, std::string{"one\r\nTWO\r\n"});
    REQUIRE_OK(fs::write_file(file, headers + crlf(body)));
    const auto git = patched("git", "one\r\ntwo\r\n");
    REQUIRE_OK(git);
    CHECK_EQ(*git, std::string{"one\r\nTWO\r\n"});
    const auto git_hashes = patch::hashes(spec);
    REQUIRE_OK(git_hashes);
    CHECK_EQ(git_hashes->front(), "sha256:" + sha256_hex(headers + crlf(body)));
}
