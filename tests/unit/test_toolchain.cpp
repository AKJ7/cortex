#include "test.hpp"

#include "cx/buildsys/toolchain.hpp"
#include "cx/config/config.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"

#include <cstdlib>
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

Result<Manifest> load(const TempDir& dir, std::string_view extra) {
    return fs::write_file(dir.path / "cx.toml", std::format("[package]\nname = \"p\"\n{}", extra)).and_then([&] {
        return load_manifest(dir.path);
    });
}

config::Config config_of(std::string_view text) {
    auto table = toml::parse(text);
    auto merged = config::merge({{.origin = "test", .table = table ? *table : toml::Table{}, .base = "/cfg"}});
    return merged ? *merged : config::Config{};
}

/// Unsets an environment variable (CI sets CC and CXX) and restores it afterwards.
class Unset {
public:
    explicit Unset(std::string name) : name_(std::move(name)) {
        if (const char* old = std::getenv(name_.c_str())) {
            old_ = old;
        }
        set(nullptr);
    }
    ~Unset() { set(old_ ? old_->c_str() : nullptr); }
    Unset(const Unset&) = delete;
    Unset& operator=(const Unset&) = delete;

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

// A program that exists everywhere the tests run, standing in for a compiler.
#ifdef _WIN32
constexpr std::string_view kProgram = "cmd";
#else
constexpr std::string_view kProgram = "sh";
#endif

} // namespace

TEST_CASE("toolchain: manifest, then config, then the environment") {
    const Unset cc{"CC"};
    const Unset cxx{"CXX"};
    TempDir dir;
    (void)fs::write_file(dir.path / "cmake" / "arm.cmake", "\n");
    const auto m = load(dir, std::format(R"(
[toolchain]
cxx = "{0}"
min-version = "14"

[target.aarch64-linux-gnu]
cmake-toolchain-file = "cmake/arm.cmake"
runner = "qemu-aarch64 -L /sysroot"
)",
                                         kProgram));
    REQUIRE_OK(m);
    const auto plain = resolve_toolchain(*m, config::Config{}, std::nullopt);
    REQUIRE_OK(plain);
    CHECK(plain->cxx.has_value());
    CHECK_EQ(plain->min_version, std::optional<std::string>{"14"});
    CHECK(!plain->triple);
    CHECK_EQ(plain->output_dir("t", "debug"), std::filesystem::path{"t"} / "debug");

    const auto cross = resolve_toolchain(*m, config::Config{}, "aarch64-linux-gnu");
    REQUIRE_OK(cross);
    CHECK_EQ(cross->toolchain_file, std::optional{dir.path / "cmake" / "arm.cmake"});
    CHECK(cross->runner == std::vector<std::string>{"qemu-aarch64", "-L", "/sysroot"});
    CHECK_EQ(cross->output_dir("t", "debug"), std::filesystem::path{"t"} / "aarch64-linux-gnu" / "debug");
    bool emulator = false;
    for (const auto& arg : cross->cmake_args()) {
        emulator = emulator || arg == "-DCMAKE_CROSSCOMPILING_EMULATOR=qemu-aarch64;-L;/sysroot";
    }
    CHECK(emulator);

    // The configuration files win over cx.toml.
    const auto cfg = config_of("[toolchain]\nmin-version = \"16\"\n[target.aarch64-linux-gnu]\nrunner = [\"emu\"]\n");
    const auto overridden = resolve_toolchain(*m, cfg, "aarch64-linux-gnu");
    REQUIRE_OK(overridden);
    CHECK_EQ(overridden->min_version, std::optional<std::string>{"16"});
    CHECK(overridden->runner == std::vector<std::string>{"emu"});
}

TEST_CASE("toolchain: errors") {
    const Unset cc{"CC"};
    const Unset cxx{"CXX"};
    TempDir dir;
    const auto unknown_compiler = load(dir, "[toolchain]\ncxx = \"no-such-compiler-xyz\"\n");
    REQUIRE_OK(unknown_compiler);
    const auto missing = resolve_toolchain(*unknown_compiler, config::Config{}, std::nullopt);
    REQUIRE(!missing);
    CHECK(missing.error().message().find("`no-such-compiler-xyz` (`toolchain.cxx`) was not found") !=
          std::string::npos);
    const auto plain = load(dir, "");
    REQUIRE_OK(plain);
    const auto triple = resolve_toolchain(*plain, config::Config{}, "riscv64-elf");
    REQUIRE(!triple);
    CHECK(triple.error().message().find("unknown target `riscv64-elf`") != std::string::npos);
    CHECK_ERR(load(dir, "[toolchain]\nmin-version = \"new\"\n"));
    CHECK_ERR(load(dir, "[target.\"bad triple\"]\nsysroot = \"/x\"\n"));
    CHECK_ERR(load(dir, "[target.x]\nrunner = 3\n"));
    CHECK_ERR(load(dir, "[target.x]\ncmake-toolchain-file = \"missing.cmake\"\n").and_then([](const Manifest& m) {
        return resolve_toolchain(m, config::Config{}, "x");
    }));
}
