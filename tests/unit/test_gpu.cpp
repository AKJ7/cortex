/**
 * @file test_gpu.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests of CUDA and HIP sources: `[build.cuda]`/`[build.hip]`, the layout, the generated
 *        CMake, the Ninja backend's fallback and index entries.
 */
#include "test.hpp"

#include "cx/buildsys/build_model.hpp"
#include "cx/buildsys/cmake_gen.hpp"
#include "cx/buildsys/ninja_gen.hpp"
#include "cx/project/layout.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/index.hpp"
#include "cx/registry/publish.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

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

/** A package `gpu` with a CUDA kernel, a C++ source, a binary and a CUDA example, plus `extra` in cx.toml. */
Result<Manifest> package(const TempDir& dir, std::string_view extra,
                         const std::vector<std::string>& files = {"src/kernel.cu", "src/host.cpp", "src/main.cpp",
                                                                  "examples/demo.cu", "include/gpu.hpp"}) {
    for (const auto& file : files) {
        if (auto written = fs::write_file(dir.path / file, "int f();\n"); !written) {
            return forward_error(written);
        }
    }
    return fs::write_file(dir.path / "cx.toml", std::format("[package]\nname = \"gpu\"\n{}", extra)).and_then([&] {
        return load_manifest(dir.path);
    });
}

Result<std::string> generated(const TempDir& dir, std::string_view extra, std::vector<std::string> features = {}) {
    return package(dir, extra).and_then([&](Manifest m) {
        Resolution res;
        res.root = std::move(m);
        res.root_features = std::move(features);
        return generate_cmake(res);
    });
}

Result<Manifest> parse(std::string_view text) { return parse_manifest(text, "/tmp/p"); }

} // namespace

TEST_CASE("gpu: [build.cuda] and [build.hip]") {
    const auto m = parse(R"([package]
name = "p"

[features]
cuda = []

[build.cuda]
architectures = ["80", "90a", "86-real"]
standard = 17
separable-compilation = true
compiler = "clang"
required-features = ["cuda"]

[build.hip]
architectures = ["gfx90a"]
)");
    REQUIRE_OK(m);
    REQUIRE(m->build.cuda.has_value());
    CHECK_EQ(m->build.cuda->architectures, (std::vector<std::string>{"80", "90a", "86-real"}));
    CHECK_EQ(m->build.cuda->standard, std::optional<int>{17});
    CHECK(m->build.cuda->separable_compilation);
    CHECK_EQ(m->build.cuda->compiler, std::optional<std::string>{"clang"});
    CHECK_EQ(m->build.cuda->required_features, std::vector<std::string>{"cuda"});
    REQUIRE(m->build.hip.has_value());
    CHECK_EQ(m->build.hip->architectures, std::vector<std::string>{"gfx90a"});
    CHECK_EQ(needed_cx_version(*m).first.to_string(), "1.4.0");

    CHECK_OK(parse("[package]\nname = \"p\"\n[build.cuda]\narchitectures = [\"native\"]\n"));
    CHECK_ERR(parse("[package]\nname = \"p\"\n[build.cuda]\narchitectures = [\"native\", \"80\"]\n"));
    CHECK_ERR(parse("[package]\nname = \"p\"\n[build.cuda]\narchitectures = [\"sm_80\"]\n"));
    CHECK_ERR(parse("[package]\nname = \"p\"\n[build.cuda]\narchitectures = [\"80;90\"]\n"));
    CHECK_ERR(parse("[package]\nname = \"p\"\n[build.hip]\narchitectures = [\"80\"]\n"));
    CHECK_ERR(parse("[package]\nname = \"p\"\n[build.cuda]\nstandard = 21\n"));
    CHECK_ERR(parse("[package]\nname = \"p\"\n[build.cuda]\ncompiler = \"gcc\"\n"));
    // nvcc's settings are CUDA's only: in [build.hip] they are unknown keys (a warning).
    const auto hip_only = parse("[package]\nname = \"p\"\n[build.hip]\nseparable-compilation = true\n");
    REQUIRE_OK(hip_only);
    CHECK(!hip_only->build.hip->separable_compilation);
    const auto undefined = parse("[package]\nname = \"p\"\n[build.cuda]\nrequired-features = [\"gpu\"]\n");
    REQUIRE(!undefined);
    CHECK(undefined.error().message().contains("`build.cuda.required-features` names the feature `gpu`"));
    CHECK_EQ(undefined.error().kind(), ErrorKind::Manifest);
}

TEST_CASE("gpu: .cu and .hip files are sources") {
    TempDir dir;
    (void)fs::write_file(dir.path / "src" / "x.hip", "\n");
    const auto m = package(dir, "[features]\ncuda = []\n[build.cuda]\nrequired-features = [\"cuda\"]\n");
    REQUIRE_OK(m);
    auto layout = scan_layout(*m);
    REQUIRE_OK(layout);
    CHECK(layout->uses_cuda);
    CHECK(layout->uses_hip);
    CHECK_EQ(gpu_languages(*layout), (std::vector<std::string>{"cuda", "hip"}));
    CHECK(std::ranges::contains(layout->library_sources, dir.path / "src" / "kernel.cu"));
    CHECK(gpu_language("a/b.cu") == GpuLanguage::Cuda);
    CHECK(!gpu_language("a/b.cuh").has_value());
    // A program with CUDA sources needs the CUDA section's features; the C++ binary doesn't.
    const auto* demo = layout->find(Target::Kind::Example, "demo");
    REQUIRE(demo != nullptr);
    CHECK_EQ(demo->required_features, std::vector<std::string>{"cuda"});
    const auto* main = layout->find(Target::Kind::Bin, "gpu");
    REQUIRE(main != nullptr);
    CHECK(main->required_features.empty());

    // Without the feature, the CUDA sources are left out (HIP has no section, so it stays).
    drop_disabled_gpu_sources(*layout, *m, {});
    CHECK(!layout->uses_cuda);
    CHECK(layout->uses_hip);
    CHECK(!std::ranges::contains(layout->library_sources, dir.path / "src" / "kernel.cu"));
    CHECK(std::ranges::contains(layout->library_sources, dir.path / "src" / "host.cpp"));
}

TEST_CASE("gpu: the generated CMake for CUDA") {
    TempDir dir;
    const auto text = generated(dir,
                                "[features]\ncuda = []\n[build.cuda]\narchitectures = [\"80\", \"90\"]\n"
                                "separable-compilation = true\nrequired-features = [\"cuda\"]\n",
                                {"cuda"});
    REQUIRE_OK(text);
    CHECK(text->contains("set(CMAKE_CUDA_ARCHITECTURES 80 90)"));
    CHECK(text->contains("set(CMAKE_CUDA_EXTENSIONS OFF)"));
    // nvcc's host compiler follows [toolchain]: it is the C++ compiler.
    CHECK(text->contains("  set(CMAKE_CUDA_HOST_COMPILER \"${CMAKE_CXX_COMPILER}\")"));
    CHECK(text->contains("check_language(CUDA)\nif(NOT CMAKE_CUDA_COMPILER)\n  message(FATAL_ERROR \"cx: `gpu` has "
                         "CUDA sources (.cu), but no CUDA compiler was found."));
    CHECK(text->contains("enable_language(CUDA)\nfind_package(CUDAToolkit REQUIRED)"));
    // The library: C++23 for C++ sources, at most C++20 for nvcc, the static runtime, device linking.
    CHECK(text->contains("target_compile_features(cx_gpu PRIVATE cuda_std_20)"));
    CHECK(text->contains("set_target_properties(cx_gpu PROPERTIES CUDA_SEPARABLE_COMPILATION ON "
                         "CUDA_RESOLVE_DEVICE_SYMBOLS ON)"));
    CHECK(text->contains("target_link_libraries(cx_gpu PUBLIC CUDA::cudart_static)"));
    CHECK(text->contains("target_compile_options(cx_gpu PRIVATE "
                         "\"$<$<COMPILE_LANGUAGE:C,CXX>:-Wall;-Wextra;-Wpedantic>\")"));
    // The C++ binary keeps its plain warnings; the CUDA example links the runtime itself.
    CHECK(text->contains("target_compile_options(cx_gpu_bin PRIVATE -Wall -Wextra -Wpedantic)"));
    CHECK(text->contains("target_link_libraries(cx_gpu_example_demo PRIVATE CUDA::cudart_static)"));

    // Without the feature there is no CUDA at all.
    TempDir off;
    const auto cpu = generated(off, "[features]\ncuda = []\n[build.cuda]\nrequired-features = [\"cuda\"]\n");
    REQUIRE_OK(cpu);
    CHECK(!cpu->contains("enable_language(CUDA)"));
    CHECK(!cpu->contains("cudart"));
    CHECK(!cpu->contains("kernel.cu"));
    CHECK(cpu->contains("# example `demo` is skipped: it requires the features \"cuda\""));
}

TEST_CASE("gpu: Clang compiling CUDA, and HIP") {
    TempDir dir;
    const auto clang = generated(dir, "[build.cuda]\ncompiler = \"clang\"\nstandard = 23\n");
    REQUIRE_OK(clang);
    CHECK(clang->contains("set(CMAKE_CUDA_COMPILER \"${CMAKE_CXX_COMPILER}\")"));
    CHECK(!clang->contains("CMAKE_CUDA_HOST_COMPILER"));
    CHECK(!clang->contains("set(CMAKE_CUDA_ARCHITECTURES")); // the compiler's default
    CHECK(clang->contains("target_compile_features(cx_gpu PRIVATE cuda_std_23)"));

    TempDir hip_dir;
    const auto hip = package(hip_dir, "[build.hip]\narchitectures = [\"gfx90a\", \"gfx1100\"]\n",
                             {"src/k.hip", "src/main.cpp", "include/gpu.hpp"});
    REQUIRE_OK(hip);
    Resolution res;
    res.root = *hip;
    const auto text = generate_cmake(res);
    REQUIRE_OK(text);
    CHECK(text->contains("set(CMAKE_HIP_ARCHITECTURES gfx90a gfx1100)"));
    CHECK(text->contains("check_language(HIP)"));
    CHECK(text->contains("enable_language(HIP)\nfind_package(hip REQUIRED CONFIG)"));
    CHECK(text->contains("target_compile_features(cx_gpu PRIVATE hip_std_23)"));
    CHECK(text->contains("target_link_libraries(cx_gpu PUBLIC hip::host)"));
    CHECK(!text->contains("enable_language(CUDA)"));
}

TEST_CASE("gpu: the plan's GPU targets, and what the Ninja backend writes for them") {
    TempDir dir;
    const auto m = package(dir, "standard = 23\n");
    REQUIRE_OK(m);
    Resolution res;
    res.root = *m;
    const auto layouts = build_model::scan_layouts(res);
    REQUIRE_OK(layouts);
    const auto plan = build_model::plan(res, *layouts, {.warn = false});
    REQUIRE_OK(plan);
    // CUDA at most C++20, and the runtime linked publicly by the library (CMake provides it).
    const auto lib = plan->find("cx_gpu");
    REQUIRE(lib.has_value());
    CHECK(lib->get().settings.cuda_standard == std::optional<int>{20});
    CHECK(std::ranges::any_of(lib->get().settings.links, [](const build_model::Scoped<build_model::Link>& l) {
        return l.value.name == "CUDA::cudart_static" && l.scope == build_model::Scope::Public;
    }));
    CHECK_EQ(plan->gpu_runtimes, (std::vector<std::string>{"CUDA::cudart_static"}));
    CHECK(!ninja_gen::unsupported(*plan, {}).has_value());
#ifndef _WIN32
    // nvcc's rule and command: the probe's architecture flags, the standard, -fPIC through
    // -Xcompiler, and no warnings; the runtime's libraries on the link line.
    ninja_gen::Settings s{.profile = {},
                          .build_dir = dir.path / "target" / "debug" / "cx-ninja",
                          .output_dir = dir.path / "target" / "debug",
                          .cxx = {.program = "/usr/bin/g++", .kind = std_module::Kind::Gcc, .version = "15"},
                          .ar = "/usr/bin/ar"};
    s.profile.name = "debug";
    s.gpu["CUDA"] = {.compiler = "/usr/local/cuda/bin/nvcc",
                     .id = "NVIDIA",
                     .flags = {"-g", "--generate-code=arch=compute_86,code=[compute_86,sm_86]"}};
    s.external_packages["CUDA::cudart_static"] = {.includes = {{.dir = "/usr/local/cuda/include", .system = true}},
                                                  .defines = {},
                                                  .flags = {},
                                                  .libraries = {"/usr/local/cuda/lib64/libcudart_static.a"},
                                                  .link_items = {"-ldl", "-lrt"}};
    const auto out = ninja_gen::generate(*plan, s);
    REQUIRE_OK(out);
    const auto& n = out->build_ninja;
    CHECK(n.contains("command = $cuda_compiler -forward-unknown-to-host-compiler $flags -MD -MT $out -MF $out.d -x cu "
                     "-c $in -o $out"));
    CHECK(n.contains("build obj/cx_gpu.dir/src/kernel.cu.o: cuda"));
    CHECK(n.contains("-g '--generate-code=arch=compute_86,code=[compute_86,sm_86]' -std=c++20 -Xcompiler=-fPIC"));
    const auto kernel = n.find("src/kernel.cu.o: cuda");
    const auto kernel_flags = n.substr(kernel, n.find('\n', n.find("  flags", kernel)) - kernel);
    CHECK(!kernel_flags.contains("-Wall"));
    // Host code of the library sees the toolkit's headers, and programs link the runtime.
    CHECK(n.contains("-isystem /usr/local/cuda/include"));
    CHECK(n.contains("/usr/local/cuda/lib64/libcudart_static.a"));
    CHECK(n.contains("libs = -ldl -lrt"));
    // Each framework keeps its -framework; repeated items appear once.
    s.external_packages["CUDA::cudart_static"].link_items = {"-framework", "A", "-framework", "B", "-ldl",
                                                             "-framework", "A"};
    const auto frameworks = ninja_gen::generate(*plan, s);
    REQUIRE_OK(frameworks);
    CHECK(frameworks->build_ninja.contains("libs = -framework A -framework B -ldl\n"));
    s.external_packages["CUDA::cudart_static"].link_items = {"-ldl", "-lrt"};
    // Clang compiling CUDA: its own rule.
    s.gpu["CUDA"].id = "Clang";
    s.gpu["CUDA"].compiler = "/usr/bin/clang++";
    const auto clang = ninja_gen::generate(*plan, s);
    REQUIRE_OK(clang);
    CHECK(clang->build_ninja.contains("-x cuda -c $in -o $out"));
    CHECK(clang->build_ninja.contains("-std=c++20 -fPIC"));
#endif
    // Separable compilation needs a device link step, which CMake does.
    const auto separable = package(dir, "standard = 23\n[build.cuda]\nseparable-compilation = true\n");
    REQUIRE_OK(separable);
    res.root = *separable;
    const auto separable_plan = build_model::plan(res, *layouts, {.warn = false});
    REQUIRE_OK(separable_plan);
    const auto reason = ninja_gen::unsupported(*separable_plan, {});
    REQUIRE(reason.has_value());
    CHECK(reason->contains("separable compilation"));
}

TEST_CASE("gpu: index entries list the GPU languages") {
    TempDir dir;
    const auto m = package(dir, "description = \"d\"\nlicense = \"MIT\"\n");
    REQUIRE_OK(m);
    const auto url_of = [](const std::optional<std::string>&) -> Result<std::string> { return std::string{"R"}; };
    const auto entry = registry::make_index_entry(*m, "sha256:abc", "R", url_of);
    REQUIRE_OK(entry);
    CHECK_EQ(entry->languages, std::vector<std::string>{"cuda"});
    const auto text = registry::serialize_index_version(*entry);
    CHECK(text.contains("languages = [\"cuda\"]\n"));
    const auto parsed = registry::parse_index_file(text, "gpu", "test");
    REQUIRE_OK(parsed);
    REQUIRE(parsed->size() == 1u);
    CHECK_EQ(parsed->front().languages, std::vector<std::string>{"cuda"});
}

TEST_CASE("gpu: a missing toolkit is looked for again, and switching compilers needs no cx clean") {
    TempDir dir;
    const auto text = generated(dir, "");
    REQUIRE_OK(text);
    CHECK(text->contains("if(NOT CMAKE_CUDA_COMPILER)\n  unset(CMAKE_CUDA_COMPILER CACHE)\nendif()\n"
                         "check_language(CUDA)"));
    CHECK(!text->contains("cx clean"));
}

TEST_CASE("gpu: GPU dependencies come from the artifact cache, keyed by the toolkit and architectures") {
    TempDir dir;
    const auto kern_dir = dir.path / "kern";
    REQUIRE_OK(fs::write_file(kern_dir / "cx.toml", "[package]\nname = \"kern\"\nversion = \"1.0.0\"\n"));
    REQUIRE_OK(fs::write_file(kern_dir / "include" / "kern.hpp", "int k();\n"));
    REQUIRE_OK(fs::write_file(kern_dir / "src" / "k.cu", "int k() { return 1; }\n"));
    const auto app_dir = dir.path / "app";
    REQUIRE_OK(fs::write_file(app_dir / "src" / "main.cpp", "int main() {}\n"));
    const auto with_root = [&](std::string_view root_extra) -> Result<std::string> {
        if (auto written =
                fs::write_file(app_dir / "cx.toml", std::format("[package]\nname = \"app\"\n{}", root_extra));
            !written) {
            return forward_error(written);
        }
        auto root = load_manifest(app_dir);
        auto kern = load_manifest(kern_dir);
        if (!root || !kern) {
            return fail("could not load the test manifests");
        }
        Resolution res;
        res.root = std::move(*root);
        res.root_dependencies = {"kern"};
        ResolvedPackage pkg;
        pkg.name = "kern";
        pkg.declaration.kind = Dependency::Kind::Registry;
        pkg.source_dir = kern_dir;
        pkg.manifest = std::move(*kern);
        pkg.version = Version{1, 0, 0, {}, {}};
        res.packages.push_back(std::move(pkg));
        res.lockfile.packages.push_back(
            {.name = "kern", .version = "1.0.0", .source = "registry+file:///r", .checksum = "sha256:00"});
        return generate_cmake(res);
    };
    const auto text = with_root("[build.cuda]\narchitectures = [\"80\"]\n");
    REQUIRE_OK(text);
    CHECK(text->contains("string(APPEND _cx_gpu_identity \"cuda ${CMAKE_CUDA_COMPILER_ID} "
                         "${CMAKE_CUDA_COMPILER_VERSION} ${CUDAToolkit_VERSION} ${CMAKE_CUDA_ARCHITECTURES}|\")"));
    CHECK(text->contains(";${_cx_toolchain_identity};${_cx_gpu_identity}\")"));
    // Built from source: its standard; either way: the runtime.
    CHECK(text->contains("target_compile_features(cx_kern PRIVATE cuda_std_20)"));
    CHECK(text->contains("target_link_libraries(cx_kern ${_cx_scope} CUDA::cudart_static)"));
    // "native" is another GPU on every machine: never cached.
    const auto native = with_root("[build.cuda]\narchitectures = [\"native\"]\n");
    REQUIRE_OK(native);
    CHECK(!native->contains("_cx_key_kern"));
    CHECK(native->contains("target_link_libraries(cx_kern PUBLIC CUDA::cudart_static)"));
}

TEST_CASE("gpu: [build.sycl]") {
    const auto m = parse("[package]\nname = \"p\"\n[features]\nsycl = []\n[build.sycl]\n"
                         "targets = [\"spir64\", \"nvptx64-nvidia-cuda\"]\nrequired-features = [\"sycl\"]\n");
    REQUIRE_OK(m);
    REQUIRE(m->build.sycl.has_value());
    CHECK_EQ(m->build.sycl->targets, (std::vector<std::string>{"spir64", "nvptx64-nvidia-cuda"}));
    CHECK_EQ(needed_cx_version(*m).first.to_string(), "1.4.0");
    CHECK_ERR(parse("[package]\nname = \"p\"\n[build.sycl]\ntargets = [\"spir64 -O0\"]\n"));
    CHECK_ERR(parse("[package]\nname = \"p\"\n[build.sycl]\nrequired-features = [\"none\"]\n"));

    TempDir dir;
    const auto extra = "[features]\nsycl = []\n[build.sycl]\ntargets = [\"spir64\"]\nrequired-features = [\"sycl\"]\n";
    const std::vector<std::string> files{"src/lib.cpp", "src/main.cpp", "include/gpu.hpp"};
    const auto on = package(dir, extra, files).and_then([](Manifest root) {
        Resolution res;
        res.root = std::move(root);
        res.root_features = {"sycl"};
        return generate_cmake(res);
    });
    REQUIRE_OK(on);
    CHECK(on->contains("check_cxx_source_compiles(\"int main() { return 0; }\" CX_CXX_BUILDS_SYCL)"));
    CHECK(on->contains("set(CMAKE_REQUIRED_LINK_OPTIONS -fsycl"));
    CHECK(on->contains("target_compile_options(cx_gpu PUBLIC -fsycl -fsycl-targets=spir64)"));
    CHECK(on->contains("target_link_options(cx_gpu PUBLIC -fsycl -fsycl-targets=spir64)"));
    CHECK(on->contains("target_link_options(cx_gpu_bin PRIVATE -fsycl -fsycl-targets=spir64)"));
    TempDir off_dir;
    const auto off = package(off_dir, extra, files).and_then([](Manifest root) {
        Resolution res;
        res.root = std::move(root);
        return generate_cmake(res);
    });
    REQUIRE_OK(off);
    CHECK(!off->contains("-fsycl"));
}

TEST_CASE("gpu: [build.sycl] in the plan: -fsycl and the targets, compiling and linking, passed on by the library") {
    TempDir dir;
    const auto m = package(dir, "[build.sycl]\ntargets = [\"spir64\", \"nvptx64-nvidia-cuda\"]\n",
                           {"src/lib.cpp", "src/main.cpp", "include/s.hpp"});
    REQUIRE_OK(m);
    Resolution res;
    res.root = *m;
    const auto layouts = build_model::scan_layouts(res);
    REQUIRE_OK(layouts);
    const auto plan = build_model::plan(res, *layouts, {.warn = false});
    REQUIRE_OK(plan);
    const auto lib = plan->find("cx_gpu");
    REQUIRE(lib.has_value());
    const auto has = [](const std::vector<build_model::Scoped<std::string>>& list, std::string_view value) {
        return std::ranges::any_of(list, [&](const build_model::Scoped<std::string>& s) {
            return s.value == value && s.scope == build_model::Scope::Public;
        });
    };
    CHECK(has(lib->get().settings.flags, "-fsycl"));
    CHECK(has(lib->get().settings.flags, "-fsycl-targets=spir64,nvptx64-nvidia-cuda"));
    CHECK(has(lib->get().settings.link_options, "-fsycl"));
    // The program gets them from the library too.
    const auto bin = plan->find("cx_gpu_bin");
    REQUIRE(bin.has_value());
    CHECK(std::ranges::contains(build_model::usage(*plan, bin->get()).flags, std::string{"-fsycl"}));
    CHECK(!ninja_gen::unsupported(*plan, {}).has_value());
}
