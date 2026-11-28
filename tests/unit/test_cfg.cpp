#include "test.hpp"

#include "cx/project/cfg.hpp"

using namespace cx;

TEST_CASE("cfg: platforms from target triples") {
    const auto linux_gnu = cfg::from_triple("x86_64-unknown-linux-gnu");
    CHECK_EQ(linux_gnu.arch, "x86_64");
    CHECK_EQ(linux_gnu.vendor, "unknown");
    CHECK_EQ(linux_gnu.os, "linux");
    CHECK_EQ(linux_gnu.env, "gnu");
    CHECK_EQ(linux_gnu.family, "unix");

    const auto short_form = cfg::from_triple("aarch64-linux-gnu");
    CHECK_EQ(short_form.arch, "aarch64");
    CHECK_EQ(short_form.os, "linux");
    CHECK_EQ(short_form.env, "gnu");

    const auto msvc = cfg::from_triple("x86_64-pc-windows-msvc");
    CHECK_EQ(msvc.vendor, "pc");
    CHECK_EQ(msvc.os, "windows");
    CHECK_EQ(msvc.env, "msvc");
    CHECK_EQ(msvc.family, "windows");

    const auto mingw = cfg::from_triple("x86_64-w64-mingw32");
    CHECK_EQ(mingw.os, "windows");
    CHECK_EQ(mingw.env, "gnu");
    CHECK_EQ(mingw.vendor, "pc");

    const auto mac = cfg::from_triple("arm64-apple-darwin23.0");
    CHECK_EQ(mac.arch, "aarch64");
    CHECK_EQ(mac.vendor, "apple");
    CHECK_EQ(mac.os, "macos");

    CHECK_EQ(cfg::from_triple("arm-linux-gnueabihf").arch, "arm");
    CHECK_EQ(cfg::from_triple("arm-linux-gnueabihf").env, "gnu");
    CHECK_EQ(cfg::from_triple("aarch64-linux-android21").os, "android");
    CHECK_EQ(cfg::from_triple("x86_64-alpine-linux-musl").env, "musl");
    CHECK_EQ(cfg::from_triple("i686-pc-windows-msvc").arch, "x86");
    CHECK_EQ(cfg::from_triple("wasm32-unknown-unknown").family, "");
}

TEST_CASE("cfg: parsing and evaluating conditions") {
    const auto linux_gnu = cfg::from_triple("x86_64-unknown-linux-gnu");
    const auto windows = cfg::from_triple("x86_64-pc-windows-msvc");
    const auto holds = [](std::string_view text, const cfg::Platform& p) {
        auto expr = cfg::parse(text);
        return expr && cfg::evaluate(*expr, p);
    };
    CHECK(holds("cfg(unix)", linux_gnu));
    CHECK(!holds("cfg(unix)", windows));
    CHECK(holds("cfg(windows)", windows));
    CHECK(holds("cfg(target_os = \"linux\")", linux_gnu));
    CHECK(holds("cfg(target_env=\"msvc\")", windows));
    CHECK(holds("cfg(target_family = \"windows\")", windows));
    CHECK(holds("cfg(all(unix, target_arch = \"x86_64\", not(target_env = \"musl\")))", linux_gnu));
    CHECK(holds("cfg(any(windows, target_os = \"macos\"))", windows));
    CHECK(!holds("cfg(any())", linux_gnu));
    CHECK(holds("cfg(all())", linux_gnu));
    CHECK(holds("cfg(any(windows, unix,))", linux_gnu)); // a trailing comma

    CHECK_ERR(cfg::parse("cfg(linux)"));
    CHECK_ERR(cfg::parse("cfg(target_os = linux)"));
    CHECK_ERR(cfg::parse("cfg(target_cpu = \"x\")"));
    CHECK_ERR(cfg::parse("cfg(not(unix, windows))"));
    CHECK_ERR(cfg::parse("cfg(all(unix)"));
    CHECK_ERR(cfg::parse("cfg(unix) extra"));
    const auto unknown = cfg::parse("cfg(linux)");
    REQUIRE(!unknown);
    CHECK(unknown.error().message().find("unknown condition `linux`") != std::string::npos);
}

TEST_CASE("cfg: target keys") {
    CHECK_OK(cfg::check_key("cfg(unix)"));
    CHECK_OK(cfg::check_key("aarch64-linux-gnu"));
    CHECK_ERR(cfg::check_key("cfg(nope)"));
    CHECK_ERR(cfg::check_key("cfg windows"));
    CHECK_ERR(cfg::check_key("bad triple"));

    const auto linux_gnu = cfg::from_triple("x86_64-unknown-linux-gnu");
    CHECK(cfg::applies("cfg(unix)", linux_gnu));
    CHECK(cfg::applies("x86_64-linux-gnu", linux_gnu)); // the vendor may be left out
    CHECK(cfg::applies("x86_64-unknown-linux-gnu", linux_gnu));
    CHECK(!cfg::applies("aarch64-unknown-linux-gnu", linux_gnu));
    CHECK(!cfg::applies("x86_64-unknown-linux-musl", linux_gnu));
}

TEST_CASE("cfg: the host platform") {
    const auto host = cfg::host();
    CHECK(!host.arch.empty());
    CHECK(!host.os.empty());
#ifdef _WIN32
    CHECK_EQ(host.family, "windows");
#elif defined(__linux__) || defined(__APPLE__)
    CHECK_EQ(host.family, "unix");
#endif
}
