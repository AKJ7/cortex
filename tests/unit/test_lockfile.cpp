#include "test.hpp"

#include "cx/formats/toml.hpp"
#include "cx/resolve/lockfile.hpp"

using namespace cx;

namespace {
LockedPackage package(std::string name, std::string version, std::string source) {
    LockedPackage p;
    p.name = std::move(name);
    p.version = std::move(version);
    p.source = std::move(source);
    return p;
}
} // namespace

TEST_CASE("lockfile: serialize is sorted and parseable") {
    Lockfile lock;
    auto zeta = package("zeta", "1.0.0", "git+https://z");
    zeta.commit = "bbbb";
    zeta.dependencies = {"b", "a"};
    lock.packages.push_back(zeta);
    auto alpha = package("alpha", "2.1.0", "registry+file:///index");
    alpha.checksum = "sha256:00";
    lock.packages.push_back(alpha);
    const auto text = serialize_lockfile(lock);
    CHECK(text.find("alpha") < text.find("zeta"));
    CHECK(text.find("dependencies = [\"a\", \"b\"]") != std::string::npos);

    const auto doc = toml::parse(text);
    REQUIRE_OK(doc);
    const auto* version = toml::find(*doc, "version");
    CHECK(version != nullptr && version->is_integer() && version->as_integer() == Lockfile::kVersion);
    const auto* packages = toml::find(*doc, "package");
    CHECK(packages != nullptr && packages->is_array() && packages->as_array().size() == 2u);
}

TEST_CASE("lockfile: find") {
    Lockfile lock;
    lock.packages.push_back(package("fmt", "1.0.0", "git+https://f?tag=1"));
    CHECK(lock.find("fmt", "git+https://f?tag=1") != nullptr);
    CHECK(lock.find("fmt", "git+https://f?tag=2") == nullptr);
    CHECK(lock.find("fmt") != nullptr);
    CHECK(lock.find("other") == nullptr);
}
