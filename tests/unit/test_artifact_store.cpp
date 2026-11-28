#include "test.hpp"

#include "cx/buildsys/artifact_store.hpp"
#include "cx/formats/archive.hpp"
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
        path = std::filesystem::temp_directory_path(ec) / std::format("cx-test-{:x}", rd());
        (void)fs::create_directories(path);
    }
    ~TempDir() { (void)fs::remove_all(path); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

void make_artifact(const std::filesystem::path& dir) {
    (void)fs::write_file(dir / "library.a", "objects");
    (void)fs::write_file(dir / "export" / "x" / "export.hpp", "#define X_EXPORT\n");
    (void)fs::write_file(dir / "cx-artifact.ok", "");
    (void)fs::write_file(dir / "cx-artifact.used", ""); // local bookkeeping, never stored
}

} // namespace

TEST_CASE("artifact store: packing and checking entries") {
    TempDir dir;
    const auto artifact = dir.path / "artifacts" / "x-key";
    make_artifact(artifact);
    const auto entry = artifact_store::pack(artifact);
    REQUIRE_OK(entry);
    CHECK_EQ(*artifact_store::pack(artifact), *entry); // reproducible

    const auto other = dir.path / "other" / "x-key";
    REQUIRE_OK(artifact_store::unpack(*entry, other));
    CHECK_EQ(*fs::read_file(other / "library.a"), "objects");
    CHECK(fs::exists(other / "export" / "x" / "export.hpp"));
    CHECK(fs::exists(other / ".cx-stored")); // it came from the store
    CHECK(!fs::exists(other / "cx-artifact.used"));

    // A file that doesn't match the entry's checksums is refused, and nothing is left behind.
    const auto bad = archive::tar({{.path = "cx-artifact.toml",
                                    .content = "[files]\n\"library.a\" = \"sha256:00\"\n\"cx-artifact.ok\" = \"sha256:00\"\n"},
                                   {.path = "library.a", .content = "evil"},
                                   {.path = "cx-artifact.ok", .content = ""}});
    REQUIRE_OK(bad);
    const auto refused = dir.path / "refused" / "x-key";
    CHECK_ERR(artifact_store::unpack(archive::gzip(*bad), refused));
    CHECK(!fs::exists(refused));
    CHECK_ERR(artifact_store::unpack("not a gzip file", refused));
}

TEST_CASE("artifact store: a directory store, with signatures") {
    TempDir dir;
    const auto key = signing::generate();
    const auto artifact = dir.path / "a" / "artifacts" / "x-key";
    make_artifact(artifact);
    const artifact_store::Settings writer{
        .url = (dir.path / "store").string(), .write = true, .keys = {}, .signing_key = key};
    (void)fs::create_directories(dir.path / "store");
    const auto stored = artifact_store::store(writer, {artifact});
    REQUIRE_OK(stored);
    CHECK_EQ(*stored, 1u);
    CHECK(fs::exists(dir.path / "store" / "x-key.tar.gz"));
    CHECK(fs::exists(dir.path / "store" / "x-key.tar.gz.sig"));
    CHECK_EQ(*artifact_store::store(writer, {artifact}), 0u); // already stored

    const auto wanted = dir.path / "b" / "artifacts" / "x-key";
    const artifact_store::Settings reader{
        .url = (dir.path / "store").string(), .write = false, .keys = {signing::public_key(key)}, .signing_key = {}};
    CHECK_EQ(artifact_store::fetch(reader, {wanted}), 1u);
    CHECK(fs::exists(wanted / "cx-artifact.ok"));
    CHECK_EQ(artifact_store::fetch(reader, {wanted}), 0u); // present locally now

    // Signed by someone else: refused (a warning), so the dependency is built locally.
    const auto stranger = artifact_store::Settings{.url = reader.url,
                                                   .write = false,
                                                   .keys = {signing::public_key(signing::generate())},
                                                   .signing_key = {}};
    CHECK_EQ(artifact_store::fetch(stranger, {dir.path / "c" / "artifacts" / "x-key"}), 0u);
    CHECK(!fs::exists(dir.path / "c" / "artifacts" / "x-key"));
    // Not in the store at all.
    CHECK_EQ(artifact_store::fetch(reader, {dir.path / "c" / "artifacts" / "y-key"}), 0u);
}
