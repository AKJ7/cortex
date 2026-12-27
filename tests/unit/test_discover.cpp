#include "test.hpp"

#include "cx/commands/discover.hpp"
#include "cx/registry/index.hpp"
#include "cx/registry/search.hpp"
#include "cx/support/fs.hpp"

#include <filesystem>
#include <format>
#include <random>
#include <string>
#include <vector>

using namespace cx;
using registry::IndexVersion;
using registry::SearchEntry;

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

IndexVersion version(std::string_view text, bool yanked = false, std::string description = "") {
    IndexVersion v;
    v.version = *Version::parse(text);
    v.yanked = yanked;
    if (!description.empty()) {
        v.description = std::move(description);
    }
    return v;
}

std::vector<std::string> names(const std::vector<SearchEntry>& entries) {
    std::vector<std::string> out;
    for (const auto& e : entries) {
        out.push_back(e.name);
    }
    return out;
}

} // namespace

TEST_CASE("search: ranking") {
    const std::vector<SearchEntry> all{
        {.name = "rapidjson", .version = "1.1.0", .description = "A fast JSON parser"},
        {.name = "json", .version = "3.11.3", .description = "JSON for modern C++"},
        {.name = "json_schema", .version = "2.3.0", .description = ""},
        {.name = "fmt", .version = "11.1.4", .description = "A formatting library"},
        {.name = "simdjson", .version = "3.10.0", .description = "Parsing gigabytes of JSON per second"},
        {.name = "yaml", .version = "0.8.0", .description = "Not quite JSON"},
        {.name = "json-schema-validator", .version = "2.3.0", .description = ""},
    };
    // Exact, then prefix, then substring, then description; by name within each.
    CHECK_EQ(
        names(registry::rank(all, "json", 50)),
        (std::vector<std::string>{"json", "json-schema-validator", "json_schema", "rapidjson", "simdjson", "yaml"}));
    CHECK_EQ(names(registry::rank(all, "JSON", 2)), (std::vector<std::string>{"json", "json-schema-validator"}));
    // `-` and `_` are the same.
    CHECK_EQ(names(registry::rank(all, "json-schema", 50)),
             (std::vector<std::string>{"json_schema", "json-schema-validator"}));
    CHECK_EQ(names(registry::rank(all, "formatting", 50)), (std::vector<std::string>{"fmt"}));
    CHECK(registry::rank(all, "nothing", 50).empty());
    CHECK_EQ(registry::rank(all, "", 50).size(), all.size()); // an empty query lists everything
}

TEST_CASE("search: a package's entry, and search.toml") {
    // The newest release wins over a newer pre-release; yanked versions never count.
    const auto entry = registry::search_entry("p", {version("1.0.0", false, "old"), version("1.2.0", false, "new"),
                                                    version("2.0.0", true), version("3.0.0-rc.1")});
    REQUIRE(entry.has_value());
    CHECK_EQ(entry->version, "1.2.0");
    CHECK_EQ(entry->description, "new");
    const auto pre = registry::search_entry("p", {version("1.0.0", true), version("2.0.0-rc.1")});
    REQUIRE(pre.has_value());
    CHECK_EQ(pre->version, "2.0.0-rc.1");
    CHECK(!registry::search_entry("p", {version("1.0.0", true)}).has_value());

    const std::vector<SearchEntry> entries{{.name = "zlib", .version = "1.3.1", .description = ""},
                                           {.name = "fmt", .version = "11.1.4", .description = "Formatting \"fast\""}};
    const auto text = registry::serialize_search_file(entries);
    const auto parsed = registry::parse_search_file(text, "search.toml");
    REQUIRE_OK(parsed);
    CHECK(*parsed == (std::vector<SearchEntry>{entries[1], entries[0]}));       // sorted by name
    CHECK_ERR(registry::parse_search_file("[[package]]\nname = \"x\"\n", "s")); // no version
    CHECK_ERR(registry::parse_search_file("package = 1\n", "s"));
    CHECK_EQ(registry::url_encode("a b/c+d"), "a%20b%2Fc%2Bd");
}

TEST_CASE("search: search.toml follows the index files") {
    TempDir dir;
    const auto root = dir.path;
    REQUIRE_OK(fs::write_file(root / "config.toml", "dl = \"archives/{name}-{version}.tar.gz\"\n"));
    REQUIRE_OK(fs::write_file(root / registry::index_path("fmt"),
                              "[[version]]\nversion = \"11.0.0\"\ndescription = \"Formatting\"\nchecksum = \"x\"\n"));
    REQUIRE_OK(
        fs::write_file(root / registry::index_path("zlib"), "[[version]]\nversion = \"1.3.1\"\nchecksum = \"x\"\n"));
    // Not package files: in the wrong place for their name, or archives and signatures.
    REQUIRE_OK(fs::write_file(root / "archives" / "fmt", "not an index file"));
    REQUIRE_OK(fs::write_file(root / registry::index_path("fmt") += ".sig", "sig"));
    auto count = registry::rebuild_search_file(root);
    REQUIRE_OK(count);
    CHECK_EQ(*count, 2u);
    // One package changes; only its entry does.
    REQUIRE_OK(fs::write_file(root / registry::index_path("fmt"),
                              "[[version]]\nversion = \"11.0.0\"\nchecksum = \"x\"\n\n[[version]]\nversion = "
                              "\"11.1.0\"\ndescription = \"Formatting, faster\"\nchecksum = \"x\"\n"));
    REQUIRE_OK(registry::update_search_file(root, "fmt"));
    auto text = fs::read_file(root / "search.toml");
    REQUIRE_OK(text);
    auto parsed = registry::parse_search_file(*text, "search.toml");
    REQUIRE_OK(parsed);
    CHECK(*parsed ==
          (std::vector<SearchEntry>{{.name = "fmt", .version = "11.1.0", .description = "Formatting, faster"},
                                    {.name = "zlib", .version = "1.3.1", .description = ""}}));
}

TEST_CASE("discover: cx search lines, versions for cx info, and the outdated table") {
    CHECK_EQ(discover::format_search({{.name = "fmt", .version = "11.1.4", .description = "Formatting"},
                                      {.name = "nlohmann_json", .version = "3.11.3", .description = "JSON"},
                                      {.name = "zlib", .version = "1.3.1", .description = ""}}),
             "fmt = \"11.1.4\"            # Formatting\n"
             "nlohmann_json = \"3.11.3\"  # JSON\n"
             "zlib = \"1.3.1\"\n");
    // With `--registry`, the lines name it.
    CHECK_EQ(discover::format_search({{.name = "acme/fmt", .version = "11.1.4", .description = "Formatting"},
                                      {.name = "zlib", .version = "1.3.1", .description = "Compression"}},
                                     "corp"),
             "\"acme/fmt\" = { version = \"11.1.4\", registry = \"corp\" }  # Formatting\n"
             "zlib = { version = \"1.3.1\", registry = \"corp\" }         # Compression\n");

    const std::vector<IndexVersion> versions{version("1.0.0"), version("1.5.0"), version("2.0.0", true),
                                             version("2.1.0-beta.1")};
    // The line to add names a registry that isn't the default one.
    CHECK(discover::format_info("p", versions, versions[1], "source", "url").contains("p = \"^1.5.0\"\n"));
    CHECK(discover::format_info("acme/p", versions, versions[1], "source", "url", "demo")
              .contains("\"acme/p\" = { version = \"^1.5.0\", registry = \"demo\" }\n"));

    const auto pick = [&](std::optional<std::string> req) -> std::string {
        auto r = discover::pick_version("p", versions, req);
        return r ? (*r)->version.to_string() : "error";
    };
    CHECK_EQ(pick(std::nullopt), "1.5.0"); // newest release that isn't yanked
    CHECK_EQ(pick("2.0.0"), "2.0.0");      // an exact version, yanked or not
    CHECK_EQ(pick("^1.0"), "1.5.0");
    CHECK_EQ(pick("=1.0.0"), "1.0.0");
    CHECK_EQ(pick("3.0.0"), "error");
    CHECK_EQ(pick("^9"), "error");
    CHECK_EQ(discover::newest(versions, false), std::optional{*Version::parse("1.5.0")});
    CHECK_EQ(discover::newest(versions, true), std::optional{*Version::parse("2.1.0-beta.1")});

    const discover::OutdatedRow fmt{
        .member = "", .name = "fmt", .kind = "normal", .locked = "11.0.2", .compatible = "11.1.4", .latest = "12.0.0"};
    const discover::OutdatedRow catch2{
        .member = "", .name = "catch2", .kind = "dev", .locked = "3.5.0", .compatible = "3.5.0", .latest = "3.7.1"};
    const discover::OutdatedRow current{
        .member = "", .name = "zlib", .kind = "normal", .locked = "1.3.1", .compatible = "1.3.1", .latest = "1.3.1"};
    CHECK(fmt.outdated());
    CHECK(catch2.outdated());
    CHECK(!current.outdated());
    CHECK_EQ(discover::format_outdated({fmt, catch2}), "Name     Locked   Compatible   Latest   Kind\n"
                                                       "fmt      11.0.2   11.1.4       12.0.0   normal\n"
                                                       "catch2   3.5.0    3.5.0        3.7.1    dev\n");
    auto in_member = fmt;
    in_member.member = "app";
    in_member.locked = std::nullopt;
    CHECK_EQ(discover::format_outdated({in_member}), "Member   Name   Locked   Compatible   Latest   Kind\n"
                                                     "app      fmt    -        11.1.4       12.0.0   normal\n");
    CHECK_EQ(discover::outdated_message(in_member).dump(),
             "{\"reason\":\"outdated-dependency\",\"format_version\":1,\"member\":\"app\",\"name\":\"fmt\",\"kind\":"
             "\"normal\",\"locked\":null,\"compatible\":\"11.1.4\",\"latest\":\"12.0.0\"}");
}
