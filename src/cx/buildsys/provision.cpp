/**
 * @file provision.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The external tools cx runs: settings, pinned releases, PATH lookup and downloads.
 */
#include "cx/buildsys/provision.hpp"

#include "cx/buildsys/cache.hpp"
#include "cx/config/config.hpp"
#include "cx/fetch/http.hpp"
#include "cx/formats/archive.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/zip.hpp"
#include "cx/registry/index.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>
#include <random>
#include <span>

namespace cx::provision {

namespace {

using std::filesystem::path;

struct Download {
    std::string_view platform;
    std::string_view url;
    std::string_view sha256;
    std::string_view program; // inside the unpacked archive
    /// Unpack only `program` (a .tar.gz with much else in it: Doxygen's has doxywizard,
    /// the search tools and the manual, 120 MB that cx never runs).
    bool program_only = false;
    /** The download is the program itself, not an archive (xmake's single-file bundle). */
    bool raw = false;
};

// The pinned releases. To update one, take the URLs and SHA-256 sums from
// https://github.com/Kitware/CMake/releases (cmake-<v>-SHA-256.txt),
// https://github.com/ninja-build/ninja/releases, and the PyPI JSON API
// (https://pypi.org/pypi/clang-format/json, .../clang-tidy/json), whose wheels are
// self-contained builds of the LLVM tools. Python comes from
// https://github.com/astral-sh/python-build-standalone/releases (the release's SHA256SUMS,
// `install_only_stripped` archives), SCons from https://pypi.org/pypi/SCons/json (its
// wheel is pure Python, the same file everywhere), Doxygen from
// https://github.com/doxygen/doxygen/releases (the assets' sha256 digests; there are no
// Linux AArch64 or Windows Arm64 builds), Conan from https://github.com/conan-io/conan/releases
// and xmake from https://github.com/xmake-io/xmake/releases (the assets' sha256 digests;
// xmake's Linux and macOS downloads are single-file bundles, and there is no Linux AArch64
// one). Then check the program paths inside.
constexpr std::string_view kCMakeVersion = "4.5.1";
constexpr std::array<Download, 6> kCMakeDownloads{{
    {"linux-x86_64", "https://github.com/Kitware/CMake/releases/download/v4.5.1/cmake-4.5.1-linux-x86_64.tar.gz",
     "83b71181fb62b4fe8f26067a9321448572e7a43bd04ff6c7f54a24c33698f16d", "cmake-4.5.1-linux-x86_64/bin/cmake"},
    {"linux-aarch64", "https://github.com/Kitware/CMake/releases/download/v4.5.1/cmake-4.5.1-linux-aarch64.tar.gz",
     "3bec208f11ed96c173032eeaf97937c54dd246acefee22acd7794a6b4e70d536", "cmake-4.5.1-linux-aarch64/bin/cmake"},
    {"macos-x86_64", "https://github.com/Kitware/CMake/releases/download/v4.5.1/cmake-4.5.1-macos-universal.tar.gz",
     "e1fb288543e4eb2a410e385ecebc64323bda51f0205782f2b094ccd5d572ca2d",
     "cmake-4.5.1-macos-universal/CMake.app/Contents/bin/cmake"},
    {"macos-aarch64", "https://github.com/Kitware/CMake/releases/download/v4.5.1/cmake-4.5.1-macos-universal.tar.gz",
     "e1fb288543e4eb2a410e385ecebc64323bda51f0205782f2b094ccd5d572ca2d",
     "cmake-4.5.1-macos-universal/CMake.app/Contents/bin/cmake"},
    {"windows-x86_64", "https://github.com/Kitware/CMake/releases/download/v4.5.1/cmake-4.5.1-windows-x86_64.zip",
     "bfe6eadb245dc8213e0d3feea316b520cb2aae92f5667ffd76059ba6b05c430c", "cmake-4.5.1-windows-x86_64/bin/cmake.exe"},
    {"windows-aarch64", "https://github.com/Kitware/CMake/releases/download/v4.5.1/cmake-4.5.1-windows-arm64.zip",
     "6782f11382941bb85c406eb3bd32a702222d8956535ae9cec5ee77395be2cc78", "cmake-4.5.1-windows-arm64/bin/cmake.exe"},
}};

constexpr std::string_view kNinjaVersion = "1.13.2";
constexpr std::array<Download, 6> kNinjaDownloads{{
    {"linux-x86_64", "https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-linux.zip",
     "5749cbc4e668273514150a80e387a957f933c6ed3f5f11e03fb30955e2bbead6", "ninja"},
    {"linux-aarch64", "https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-linux-aarch64.zip",
     "fd2cacc8050a7f12a16a2e48f9e06fca5c14fc4c2bee2babb67b58be17a607fc", "ninja"},
    {"macos-x86_64", "https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-mac.zip",
     "c99048673aa765960a99cf10c6ddb9f1fad506099ff0a0e137ad8960a88f321b", "ninja"},
    {"macos-aarch64", "https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-mac.zip",
     "c99048673aa765960a99cf10c6ddb9f1fad506099ff0a0e137ad8960a88f321b", "ninja"},
    {"windows-x86_64", "https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip",
     "07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65", "ninja.exe"},
    {"windows-aarch64", "https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-winarm64.zip",
     "e52f0bdef9dfb1003229dbd6508a508c4073fd017247002adc66e5e806cb0391", "ninja.exe"},
}};

constexpr std::string_view kClangFormatVersion = "23.1.5";
constexpr std::array<Download, 6> kClangFormatDownloads{{
    {"linux-x86_64",
     "https://files.pythonhosted.org/packages/0e/cc/06adcfb7dfaea4d2c1929202021d4afcdc26915dc75fc0c72d63855da553/"
     "clang_format-23.1.5-py2.py3-none-manylinux_2_27_x86_64.manylinux_2_28_x86_64.whl",
     "d97ce49911ba8c89ef3f3c0735a9c7818e4780ab4812c67d1c5fcd829d16ae52", "clang_format/data/bin/clang-format"},
    {"linux-aarch64",
     "https://files.pythonhosted.org/packages/24/6c/ecb0739fb3f1798098f4b63c0e22aa0fd5a1d639f3ae4235f8155935a1ef/"
     "clang_format-23.1.5-py2.py3-none-manylinux_2_26_aarch64.manylinux_2_28_aarch64.whl",
     "e8037e12eae19a9779e01ca6719b8d7f6a939ade8869b061912551c9748a27ad", "clang_format/data/bin/clang-format"},
    {"macos-x86_64",
     "https://files.pythonhosted.org/packages/61/b0/a1d8cd44d504469b4e11d39bb56b7201f8680cbf611d22c8aa3b29cc57fd/"
     "clang_format-23.1.5-py2.py3-none-macosx_10_9_x86_64.whl",
     "32ec7498f9f1672dff2e65624cf317a1fd64e48a4f582d6c172d440c511bff00", "clang_format/data/bin/clang-format"},
    {"macos-aarch64",
     "https://files.pythonhosted.org/packages/0a/a9/3a17b3eac861ae4d67dd1bed59672028ac66007da056691553ab6cfa1be5/"
     "clang_format-23.1.5-py2.py3-none-macosx_11_0_arm64.whl",
     "3fb740335d939dd02252cd5075050fc8858466b16cf9c1efa2f52da3baa816a7", "clang_format/data/bin/clang-format"},
    {"windows-x86_64",
     "https://files.pythonhosted.org/packages/7b/67/b91fb3483ca5cdb468fa5e72d836736de5ec29154cc3f58718de6192bc12/"
     "clang_format-23.1.5-py2.py3-none-win_amd64.whl",
     "18a4a1a698dd52ed4e288c97d99e93910f8f9d0128b266f65021ecf39c85d034", "clang_format/data/bin/clang-format.exe"},
    {"windows-aarch64",
     "https://files.pythonhosted.org/packages/1a/67/91bb628e4dc1fe02b1682da34eb4297851f43bc423788f83530fb5036d46/"
     "clang_format-23.1.5-py2.py3-none-win_arm64.whl",
     "9318d1c237b05539b18ecb779575caf92e7cc7b7ceb39250ff01557fa7a6b0b1", "clang_format/data/bin/clang-format.exe"},
}};

// The clang-tidy wheels include Clang's own headers (lib/clang/<v>/include), which it needs.
// There is no Windows on Arm wheel.
constexpr std::string_view kClangTidyVersion = "23.1.4";
constexpr std::array<Download, 5> kClangTidyDownloads{{
    {"linux-x86_64",
     "https://files.pythonhosted.org/packages/80/85/9b483f300124a9245ec6da8975612f1841e26da13b27ad8d17f2006e13bd/"
     "clang_tidy-23.1.4-py2.py3-none-manylinux_2_27_x86_64.manylinux_2_28_x86_64.whl",
     "6bb31e4f319ecbe14acb75f23c3050d0f1d4b1d92ea1c66091bc76e4eac2c1ac", "clang_tidy/data/bin/clang-tidy"},
    {"linux-aarch64",
     "https://files.pythonhosted.org/packages/7d/95/ba9463f94319dddd0c3a9d3f65d432ddf71fe9b203dcd7ea63bcff8999e2/"
     "clang_tidy-23.1.4-py2.py3-none-manylinux_2_26_aarch64.manylinux_2_28_aarch64.whl",
     "87596cd77dedfdea23ced1d13e57e869dcaee99745bfe942796196da3c197671", "clang_tidy/data/bin/clang-tidy"},
    {"macos-x86_64",
     "https://files.pythonhosted.org/packages/aa/18/581961a934c9df0861fa91dcf2e6c553e1d4e194de10fd80c1c633b731be/"
     "clang_tidy-23.1.4-py2.py3-none-macosx_10_9_x86_64.whl",
     "16be65b3396d096826cda8b94e7734913b4e2ffe0053fac6b8ccb2efc8d68cb1", "clang_tidy/data/bin/clang-tidy"},
    {"macos-aarch64",
     "https://files.pythonhosted.org/packages/0c/59/637ce45a6cfa15ddb926e1feeee8077b9ebeb2956548375f24e16d51a908/"
     "clang_tidy-23.1.4-py2.py3-none-macosx_11_0_arm64.whl",
     "08e977575e9f800c1c806f2001a3cdfd01323491aec05e86dd24be9a5c2585f4", "clang_tidy/data/bin/clang-tidy"},
    {"windows-x86_64",
     "https://files.pythonhosted.org/packages/c0/49/b2adbdedbe430d0cce9b354a679d57e28692ce2fb59a575486784d438125/"
     "clang_tidy-23.1.4-py2.py3-none-win_amd64.whl",
     "8107e05930f53dc477dbb5fb8108d7c10464176fc95d3e58f4ee7317887aed59", "clang_tidy/data/bin/clang-tidy.exe"},
}};

#define CX_DOXYGEN "https://github.com/doxygen/doxygen/releases/download/Release_1_18_0/doxygen-1.18.0"
constexpr std::string_view kDoxygenVersion = "1.18.0";
constexpr std::array<Download, 4> kDoxygenDownloads{{
    {"linux-x86_64", CX_DOXYGEN ".linux.bin.tar.gz", "14fa81bdc34171edb5f1f02b1d60e74802f0439b77fa44e592565d517d72df90",
     "doxygen-1.18.0/bin/doxygen", true},
    {"macos-x86_64", CX_DOXYGEN "-mac-intel.zip", "8045d72f6f900fd430042339c1493d6eefcc85a7f990361fb57685682f16a2f9",
     "doxygen-1.18.0/doxygen"},
    {"macos-aarch64", CX_DOXYGEN "-mac-arm.zip", "31d1c74467a9f6f456b4e6a4eff0c03e93d1ffa92da5fdf2d53a2f14ebaabbd7",
     "doxygen-1.18.0/doxygen"},
    {"windows-x86_64", CX_DOXYGEN ".windows.x64.bin.zip",
     "e84f54cfd49ef06b0b16536056dbec0c496323de28abcce53a4269463de35eaf", "doxygen.exe"},
}};
#undef CX_DOXYGEN

#define CX_PBS "https://github.com/astral-sh/python-build-standalone/releases/download/20261124/cpython-3.13.18%2B20261124-"
constexpr std::string_view kPythonVersion = "3.13.18";
constexpr std::array<Download, 6> kPythonDownloads{{
    {"linux-x86_64", CX_PBS "x86_64-unknown-linux-gnu-install_only_stripped.tar.gz",
     "b56ceb4fc1d8f0c49b7bd4dc91cd176bad7b86a88b9fc509bae6b10b3ee36692", "python/bin/python3"},
    {"linux-aarch64", CX_PBS "aarch64-unknown-linux-gnu-install_only_stripped.tar.gz",
     "300d388cef58ff23f101e1a41512dc51db9adae136b138c61af9ae1b1d9703a7", "python/bin/python3"},
    {"macos-x86_64", CX_PBS "x86_64-apple-darwin-install_only_stripped.tar.gz",
     "bb16e167ec9e38368118ce3e43ba2c7852fea2cdba16e1852555a8997747f78a", "python/bin/python3"},
    {"macos-aarch64", CX_PBS "aarch64-apple-darwin-install_only_stripped.tar.gz",
     "296f0903cccda15a5c9d3d8393cd2204718aeffd9b095a00f812d75c7b1c0967", "python/bin/python3"},
    {"windows-x86_64", CX_PBS "x86_64-pc-windows-msvc-install_only_stripped.tar.gz",
     "a455077dd29dd8637b3ab6d745fc0a210d3504a0dd6bd31195ce1e11a81ec9ae", "python/python.exe"},
    {"windows-aarch64", CX_PBS "aarch64-pc-windows-msvc-install_only_stripped.tar.gz",
     "cacad3e38a40d320a9c0ef604efba46b3126239eeaa7cd4ad8765af9382d7e21", "python/python.exe"},
}};
#undef CX_PBS

// The "program" is a file of the wheel: SCons runs with Python (see scons_command()).
#define CX_SCONS_WHEEL                                                                                                 \
    "https://files.pythonhosted.org/packages/8e/43/d6285848e893c19682c06e92679dc1a07d37ff7ea148747b1df681ec496c/"     \
    "scons-4.11.1-py3-none-any.whl"
#define CX_SCONS_SHA256 "454cef364348053422696e3d2ecb4fa593c96a624f955842eaaea64f95c8d11d"
constexpr std::string_view kSConsVersion = "4.11.1";
constexpr std::array<Download, 6> kSConsDownloads{{
    {"linux-x86_64", CX_SCONS_WHEEL, CX_SCONS_SHA256, "SCons/__main__.py"},
    {"linux-aarch64", CX_SCONS_WHEEL, CX_SCONS_SHA256, "SCons/__main__.py"},
    {"macos-x86_64", CX_SCONS_WHEEL, CX_SCONS_SHA256, "SCons/__main__.py"},
    {"macos-aarch64", CX_SCONS_WHEEL, CX_SCONS_SHA256, "SCons/__main__.py"},
    {"windows-x86_64", CX_SCONS_WHEEL, CX_SCONS_SHA256, "SCons/__main__.py"},
    {"windows-aarch64", CX_SCONS_WHEEL, CX_SCONS_SHA256, "SCons/__main__.py"},
}};
#undef CX_SCONS_WHEEL
#undef CX_SCONS_SHA256

// Conan's self-contained executables need the `_internal/` directory next to them.
#define CX_CONAN "https://github.com/conan-io/conan/releases/download/2.35.0/conan-2.35.0-"
constexpr std::string_view kConanVersion = "2.35.0";
constexpr std::array<Download, 6> kConanDownloads{{
    {"linux-x86_64", CX_CONAN "linux-x86_64.tgz", "686271a6d00cf0f37673c93682d4ef87bbb0c5107997124c24dca912494ef520",
     "bin/conan"},
    {"linux-aarch64", CX_CONAN "linux-aarch64.tgz", "d32c3e4d69fa7f300c1a2e45ee0def12b4fac4b4d8e1d7aa8ad6a4e767230305",
     "bin/conan"},
    {"macos-x86_64", CX_CONAN "macos-x86_64.tgz", "d792ffb48f2f0a4352fd5c2e1bc8366473e3743d173c219977d22ac1e7dbdda3",
     "bin/conan"},
    {"macos-aarch64", CX_CONAN "macos-arm64.tgz", "659ba5be052b8b94ba18d46d841d0965e3de324511b6f27f4c1afae77df7381f",
     "bin/conan"},
    {"windows-x86_64", CX_CONAN "windows-x86_64.zip",
     "f2d5b4a5d8c4b38422f8c312fe2776b32adcbb4a8f65c6e571ce741760fd7d4d", "conan.exe"},
    {"windows-aarch64", CX_CONAN "windows-arm64.zip",
     "b4688d86a9f149414fb800ab7bd24e98cd0b7ae7e0577c1acc28cf2635976a53", "conan.exe"},
}};
#undef CX_CONAN

#define CX_XMAKE "https://github.com/xmake-io/xmake/releases/download/v3.1.3/"
constexpr std::string_view kXmakeVersion = "3.1.3";
constexpr std::array<Download, 5> kXmakeDownloads{{
    {"linux-x86_64", CX_XMAKE "xmake-bundle-v3.1.3.linux.x86_64",
     "7bafe5bfde5cd57bc961c4fd6fe1b8bc20b349ee02cdbc9b45d63f44daa621af", "xmake", false, true},
    {"macos-x86_64", CX_XMAKE "xmake-bundle-v3.1.3.macos.x86_64",
     "87683694c27528a203d8a1a1d621cb54e4e3a87e3e0973024d2d427a04a1c542", "xmake", false, true},
    {"macos-aarch64", CX_XMAKE "xmake-bundle-v3.1.3.macos.arm64",
     "6d32c0c94b2c4dcc3a6bad691f7cad84de4d3868a42682c70ad307b5ed34e3b8", "xmake", false, true},
    {"windows-x86_64", CX_XMAKE "xmake-v3.1.3.win64.zip",
     "8f16f3753b4df38b2f5dc45c106d7ff853dbd8cffc406b6c70c7eda909e5eb3f", "xmake/xmake.exe"},
    {"windows-aarch64", CX_XMAKE "xmake-v3.1.3.arm64.zip",
     "83af05f04048314355a94fca7b9c99cea81174b6f3eaf11c6384fef3851c58e1", "xmake/xmake.exe"},
}};
#undef CX_XMAKE

std::span<const Download> downloads(Tool tool) {
    switch (tool) {
    case Tool::CMake: return kCMakeDownloads;
    case Tool::Ninja: return kNinjaDownloads;
    case Tool::ClangFormat: return kClangFormatDownloads;
    case Tool::ClangTidy: return kClangTidyDownloads;
    case Tool::Doxygen: return kDoxygenDownloads;
    case Tool::Python: return kPythonDownloads;
    case Tool::SCons: return kSConsDownloads;
    case Tool::Conan: return kConanDownloads;
    case Tool::Xmake: return kXmakeDownloads;
    case Tool::Gdb:
    case Tool::Lldb:
    case Tool::Devenv:
    case Tool::Vcpkg:
    case Tool::Make:
    case Tool::Autoreconf:
    case Tool::LlvmProfdata:
    case Tool::LlvmCov:
    case Tool::Gcov:
    case Tool::PkgConfig: return {}; // only found, never downloaded
    }
    return {};
}

const Download* host_download(Tool tool) {
    const auto platform = host_platform();
    if (!platform) {
        return nullptr;
    }
    const auto list = downloads(tool);
    const auto it = std::ranges::find(list, *platform, &Download::platform);
    return it != list.end() ? &*it : nullptr;
}

/// What to install to get the tool yourself, for "not found" messages.
std::string_view install_hint(Tool tool) {
    switch (tool) {
    case Tool::CMake: return "install CMake 3.25 or newer (https://cmake.org/download/)";
    case Tool::Ninja: return "install Ninja (https://ninja-build.org)";
    case Tool::ClangFormat:
    case Tool::ClangTidy:
        return "install it, e.g. `apt install clang-format clang-tidy`, `brew install llvm`, or "
               "`pip install clang-format clang-tidy`";
    case Tool::Doxygen: return "install Doxygen (https://www.doxygen.nl/download.html, `apt install doxygen` or `brew install doxygen`)";
    case Tool::Python: return "install Python 3.7 or newer (https://www.python.org/downloads/)";
    case Tool::SCons: return "install SCons, e.g. `pip install scons`";
    case Tool::Vcpkg:
        return "install vcpkg (`git clone https://github.com/microsoft/vcpkg` and run its `bootstrap-vcpkg` "
               "script), then set `VCPKG_ROOT` to its directory";
    case Tool::Make: return "install GNU make, e.g. `apt install make` or `xcode-select --install`";
    case Tool::Autoreconf:
        return "install Autoconf, Automake and Libtool (e.g. `apt install autoconf automake libtool`), or depend on "
               "a release archive that ships a `configure` script";
    case Tool::LlvmProfdata:
    case Tool::LlvmCov:
        return "install the LLVM tools of your Clang (e.g. `apt install llvm`), or use a managed Clang "
               "(`[toolchain] compiler = \"clang@22\"`), which comes with them";
    case Tool::Gcov: return "install the gcov of your GCC (it comes with GCC, e.g. `apt install gcc`)";
    case Tool::PkgConfig:
        return "install pkg-config or pkgconf, e.g. `apt install pkg-config` or `brew install pkgconf`";
    case Tool::Gdb: return "install GDB, e.g. `apt install gdb`, or choose another with `--debugger`";
    case Tool::Lldb:
        return "install LLDB, e.g. `apt install lldb` or `xcode-select --install`, or choose another with "
               "`--debugger`";
    case Tool::Devenv:
        return "install Visual Studio and run cx from a developer prompt, or choose another with `--debugger`";
    case Tool::Conan: return "install Conan 2 (https://conan.io/downloads, `pip install conan`)";
    case Tool::Xmake: return "install xmake (https://xmake.io/#/getting_started)";
    }
    return "";
}

std::string_view display_name(Tool tool) {
    switch (tool) {
    case Tool::CMake: return "CMake";
    case Tool::Ninja: return "Ninja";
    case Tool::ClangFormat: return "clang-format";
    case Tool::ClangTidy: return "clang-tidy";
    case Tool::Doxygen: return "Doxygen";
    case Tool::Python: return "Python";
    case Tool::SCons: return "SCons";
    case Tool::Vcpkg: return "vcpkg";
    case Tool::Make: return "make";
    case Tool::Autoreconf: return "autoreconf";
    case Tool::LlvmProfdata: return "llvm-profdata";
    case Tool::LlvmCov: return "llvm-cov";
    case Tool::Gcov: return "gcov";
    case Tool::PkgConfig: return "pkg-config";
    case Tool::Gdb: return "GDB";
    case Tool::Lldb: return "LLDB";
    case Tool::Devenv: return "the Visual Studio debugger";
    case Tool::Conan: return "Conan";
    case Tool::Xmake: return "xmake";
    }
    return "";
}

/// The programs looked up in PATH for a tool, in order.
std::vector<std::string> path_names(Tool tool) {
    switch (tool) {
    case Tool::Python: return {"python3", "python"};
    // gmake first: on the BSDs, `make` is not GNU make.
    case Tool::Make: return {"gmake", "make", "mingw32-make"};
    case Tool::PkgConfig: return {"pkg-config", "pkgconf"};
    // The LLDB of a versioned LLVM install (`lldb-20`) is the usual one on Debian and Ubuntu.
    case Tool::Lldb: return {"lldb", "lldb-22", "lldb-21", "lldb-20", "lldb-19"};
    default: return {std::string{name(tool)}};
    }
}

/// The minimum version of a tool found in PATH (or configured), if cx checks one.
std::optional<std::string_view> minimum_version(Tool tool) {
    switch (tool) {
    case Tool::CMake: return kMinCMake;
    case Tool::Python: return kMinPython;
    case Tool::Conan: return kMinConan;
    default: return std::nullopt;
    }
}

/// The directory a pinned release is unpacked into, and the marker written last,
/// so that an interrupted download is never mistaken for an installed tool.
struct InstallPaths {
    path dir;
    path program;
    path marker;
};

Result<InstallPaths> install_paths(Tool tool, const Download& download) {
    return tools_dir().transform([&](const path& tools) {
        auto dir = tools / std::format("{}-{}-{}", name(tool), pinned_version(tool), download.platform);
        auto program = dir / path{std::string{download.program}};
        return InstallPaths{.dir = dir, .program = std::move(program), .marker = dir / ".cx-tool.toml"};
    });
}

/// The pinned release, if it is unpacked already.
std::optional<Located> installed(Tool tool) {
    const auto* download = host_download(tool);
    if (download == nullptr) {
        return std::nullopt;
    }
    auto paths = install_paths(tool, *download);
    if (!paths || !fs::exists(paths->marker) || !fs::exists(paths->program)) {
        return std::nullopt;
    }
    return Located{.program = paths->program, .version = std::string{pinned_version(tool)}, .source = Source::Managed};
}

bool has_separator(std::string_view value) {
    return value.find('/') != std::string_view::npos || value.find('\\') != std::string_view::npos;
}

/// The program in PATH, with CMake's version checked. `reason` says why it isn't usable.
struct InPath {
    std::optional<Located> found;
    std::string reason;
};

InPath find_in_path(Tool tool) {
    std::optional<path> program;
    // vcpkg is usually not in PATH, but in the clone that VCPKG_ROOT names.
    if (tool == Tool::Vcpkg) {
        if (const char* root = std::getenv("VCPKG_ROOT"); root != nullptr && *root != '\0') {
            for (std::string_view file : {"vcpkg", "vcpkg.exe"}) {
                if (fs::is_regular_file(path{root} / file)) {
                    program = path{root} / file;
                    break;
                }
            }
        }
    }
    for (const auto& candidate : path_names(tool)) {
        if (program) {
            break;
        }
        program = process::find_program(candidate);
        // The Windows Store's `python` stub only says how to install Python.
        if (program && tool == Tool::Python && !probe_version(*program)) {
            program.reset();
        }
    }
    if (!program) {
        return {.found = std::nullopt, .reason = std::format("`{}` was not found in PATH", name(tool))};
    }
    Located located{.program = *program, .version = "", .source = Source::System};
    if (const auto minimum = minimum_version(tool)) {
        located.version = probe_version(*program).value_or("");
        if (!located.version.empty() && !at_least(located.version, *minimum)) {
            return {.found = std::nullopt,
                    .reason = std::format("`{}` is {} {}, but cx needs {} or newer", program->string(),
                                          display_name(tool), located.version, *minimum)};
        }
    }
    return {.found = std::move(located), .reason = ""};
}

Result<void> unpack(std::string_view archive, const Download& download, std::string_view url, const path& into) {
    if (download.raw) {
        const auto program = into / path{std::string{download.program}};
        return fs::write_file(program, archive).and_then([&]() -> Result<void> {
            std::error_code ec;
            std::filesystem::permissions(program,
                                         std::filesystem::perms::owner_exec | std::filesystem::perms::group_exec |
                                             std::filesystem::perms::others_exec,
                                         std::filesystem::perm_options::add, ec);
            if (ec) {
                return fail("could not make `{}` executable: {}", program.string(), ec.message());
            }
            return {};
        });
    }
    if (url.ends_with(".zip") || url.ends_with(".whl")) {
        return zip::extract(archive, into, archive::Limits::unlimited()); // its pinned SHA-256 was checked
    }
    // .tar.gz: CMake on Linux and macOS, Doxygen on Linux, Python.
    archive::ExtractOptions options{.limits = archive::Limits::unlimited()};
    if (download.program_only) {
        options.only.emplace_back(download.program);
    }
    return archive::extract_tar_gz(archive, into, options);
}

std::string random_suffix() {
    std::random_device rd;
    return fs::hex((std::uint64_t{rd()} << 32) | rd());
}

/// locate()'s results: each tool is looked up once per run (a build asks for CMake several times).
std::map<Tool, std::optional<Located>>& located_tools() {
    static std::map<Tool, std::optional<Located>> found;
    return found;
}

/// Programs that "auto" prefers over PATH (the managed compiler's LLVM tools).
std::map<Tool, Located>& preferred_tools() {
    static std::map<Tool, Located> preferred;
    return preferred;
}

} // namespace

std::string_view name(Tool tool) {
    switch (tool) {
    case Tool::CMake: return "cmake";
    case Tool::Ninja: return "ninja";
    case Tool::ClangFormat: return "clang-format";
    case Tool::ClangTidy: return "clang-tidy";
    case Tool::Doxygen: return "doxygen";
    case Tool::Python: return "python";
    case Tool::SCons: return "scons";
    case Tool::Vcpkg: return "vcpkg";
    case Tool::Make: return "make";
    case Tool::Autoreconf: return "autoreconf";
    case Tool::LlvmProfdata: return "llvm-profdata";
    case Tool::LlvmCov: return "llvm-cov";
    case Tool::Gcov: return "gcov";
    case Tool::PkgConfig: return "pkg-config";
    case Tool::Gdb: return "gdb";
    case Tool::Lldb: return "lldb";
    case Tool::Devenv: return "devenv";
    case Tool::Conan: return "conan";
    case Tool::Xmake: return "xmake";
    }
    return "";
}

std::optional<Tool> from_name(std::string_view text) {
    for (auto tool : kTools) {
        if (name(tool) == text) {
            return tool;
        }
    }
    return std::nullopt;
}

std::string_view pinned_version(Tool tool) {
    switch (tool) {
    case Tool::CMake: return kCMakeVersion;
    case Tool::Ninja: return kNinjaVersion;
    case Tool::ClangFormat: return kClangFormatVersion;
    case Tool::ClangTidy: return kClangTidyVersion;
    case Tool::Doxygen: return kDoxygenVersion;
    case Tool::Python: return kPythonVersion;
    case Tool::SCons: return kSConsVersion;
    case Tool::Conan: return kConanVersion;
    case Tool::Xmake: return kXmakeVersion;
    case Tool::Gdb:
    case Tool::Lldb:
    case Tool::Devenv:
    case Tool::Vcpkg:
    case Tool::Make:
    case Tool::Autoreconf:
    case Tool::LlvmProfdata:
    case Tool::LlvmCov:
    case Tool::Gcov:
    case Tool::PkgConfig: return "";
    }
    return "";
}

std::optional<std::string_view> host_platform() {
#if defined(__x86_64__) || defined(_M_X64)
#define CX_ARCH "x86_64"
#elif defined(__aarch64__) || defined(_M_ARM64)
#define CX_ARCH "aarch64"
#endif
#if defined(CX_ARCH) && defined(_WIN32)
    return "windows-" CX_ARCH;
#elif defined(CX_ARCH) && defined(__APPLE__)
    return "macos-" CX_ARCH;
#elif defined(CX_ARCH) && defined(__linux__)
    return "linux-" CX_ARCH;
#else
    return std::nullopt;
#endif
#undef CX_ARCH
}

bool downloadable(Tool tool) { return host_download(tool) != nullptr; }

Setting setting(Tool tool) {
    if (auto entry = config::current().tool(name(tool))) {
        return {.value = entry->value.as_string(), .origin = entry->origin};
    }
    return {.value = "auto", .origin = "default"};
}

Result<Choice> choose(Tool tool) {
    Choice choice{.setting = setting(tool), .found = std::nullopt, .download = false, .reason = ""};
    const auto& value = choice.setting.value;
    const bool never_downloaded = downloads(tool).empty();
    const auto managed = [&]() -> Result<Choice> {
        if (never_downloaded) {
            return fail("cx never downloads {}; {}, and set `tools.{}` to it if it isn't in PATH", display_name(tool),
                        install_hint(tool), name(tool));
        }
        if (!downloadable(tool)) {
            return fail("cx has no {} download for this platform; {}, and set `tools.{}` to it if it isn't in PATH",
                        display_name(tool), install_hint(tool), name(tool));
        }
        choice.found = installed(tool);
        choice.download = !choice.found;
        return choice;
    };
    if (value == "managed") {
        return managed();
    }
    if (value == "auto") {
        if (auto it = preferred_tools().find(tool); it != preferred_tools().end() && fs::exists(it->second.program)) {
            choice.found = it->second;
            return choice;
        }
    }
    if (value == "system" || value == "auto") {
        auto in_path = find_in_path(tool);
        if (in_path.found) {
            choice.found = std::move(in_path.found);
            return choice;
        }
        choice.reason = std::move(in_path.reason);
        // Ninja is optional: without it, CMake picks its default generator.
        const bool windows = host_platform().value_or("").starts_with("windows");
        if (tool == Tool::Ninja && (value == "system" || windows || !downloadable(tool))) {
            return choice;
        }
        if (never_downloaded) {
            return fail("{}; {}, or set `tools.{}` to the program", choice.reason, install_hint(tool), name(tool));
        }
        if (value == "system") {
            return fail("{} (`tools.{}` is \"system\", set by {}); {}, or set `tools.{} = \"managed\"` to let cx "
                        "download {} {}",
                        choice.reason, name(tool), choice.setting.origin, install_hint(tool), name(tool),
                        display_name(tool), pinned_version(tool));
        }
        if (!downloadable(tool)) {
            return fail("{}, and cx has no {} download for this platform; {}", choice.reason, display_name(tool),
                        install_hint(tool));
        }
        return managed();
    }
    // A program: a path (relative ones were made absolute when the config was read),
    // or a name looked up in PATH.
    std::optional<path> program;
    if (has_separator(value) && fs::is_regular_file(value)) {
        program = path{value};
    } else {
        // On Windows also a path without its `.exe`.
        program = process::find_program(value);
    }
    if (!program) {
        return fail("`tools.{}` is set to `{}` (by {}), but there is no such program", name(tool), value,
                    choice.setting.origin);
    }
    Located located{.program = *program, .version = "", .source = Source::Configured};
    if (const auto minimum = minimum_version(tool)) {
        located.version = probe_version(*program).value_or("");
        if (!located.version.empty() && !at_least(located.version, *minimum)) {
            return fail("`{}` (`tools.{}`, set by {}) is {} {}, but cx needs {} or newer", program->string(),
                        name(tool), choice.setting.origin, display_name(tool), located.version, *minimum);
        }
    }
    choice.found = std::move(located);
    return choice;
}

Result<std::optional<Located>> locate(Tool tool) {
    auto& found = located_tools();
    if (auto it = found.find(tool); it != found.end()) {
        return it->second;
    }
    auto choice = choose(tool);
    if (!choice) {
        return forward_error(choice);
    }
    std::optional<Located> result = choice->found;
    if (choice->download) {
        if (!choice->reason.empty()) {
            term::note(std::format("{}; using {} {} managed by cx", choice->reason, display_name(tool),
                                   pinned_version(tool)));
        }
        auto fetched = install(tool);
        if (!fetched) {
            // Automatic Ninja is a convenience; without it CMake's default generator works.
            if (tool != Tool::Ninja || choice->setting.value != "auto") {
                return forward_error(fetched);
            }
            if (!http::offline()) {
                term::warn(std::format("{}; using CMake's default generator", fetched.error().message()));
            }
        } else {
            result = std::move(fetched->tool);
        }
    }
    if (const auto* download = host_download(tool); result && result->source == Source::Managed && download) {
        if (auto paths = install_paths(tool, *download)) {
            cache::touch(paths->dir); // for `cx cache gc`
        }
    }
    found.insert_or_assign(tool, result);
    return result;
}

void prefer(Tool tool, Located program) {
    preferred_tools().insert_or_assign(tool, std::move(program));
    located_tools().erase(tool);
}

std::set<std::string> pinned_tool_dirs() {
    std::set<std::string> out;
    for (auto tool : kTools) {
        if (const auto* download = host_download(tool)) {
            if (auto paths = install_paths(tool, *download)) {
                out.insert(paths->dir.filename().string());
            }
        }
    }
    return out;
}

Result<Located> require(Tool tool) {
    return locate(tool).and_then([&](std::optional<Located> located) -> Result<Located> {
        if (!located) {
            return fail("{} is not available", display_name(tool));
        }
        return std::move(*located);
    });
}

path ctest(const Located& cmake) {
    auto file = cmake.program.parent_path() / ("ctest" + cmake.program.extension().string());
    return fs::exists(file) ? file : path{"ctest"};
}

Result<Installed> install(Tool tool) {
    if (downloads(tool).empty()) {
        return fail("cx never downloads {}; {}", display_name(tool), install_hint(tool));
    }
    const auto* download = host_download(tool);
    if (download == nullptr) {
        return fail("cx has no {} download for this platform; {}", display_name(tool), install_hint(tool));
    }
    auto paths = install_paths(tool, *download);
    if (!paths) {
        return forward_error(paths);
    }
    const Located located{.program = paths->program, .version = std::string{pinned_version(tool)},
                          .source = Source::Managed};
    if (fs::exists(paths->marker) && fs::exists(paths->program)) {
        return Installed{.tool = located, .fresh = false};
    }
    const auto mirror = config::current().tools_mirror();
    const auto url = download_url(download->url, tool, mirror.value_or(""));
    // A mirror can be a local directory (or file:// URL), which works offline too.
    const bool remote = http::is_http_url(url);
    if (remote && http::offline()) {
        return fail("{} {} is not downloaded yet and cx is offline; run `cx tools install {}` while online, or "
                    "set `tools.{}` to a program you have",
                    display_name(tool), pinned_version(tool), name(tool), name(tool));
    }
    term::status("Downloading", "{} v{}", name(tool), pinned_version(tool));
    auto response = [&]() -> Result<http::Response> {
        if (remote) {
            return http::get({.url = url});
        }
        const auto file = registry::file_url_path(url).value_or(path{url});
        return fs::read_file(file).transform([](std::string body) {
            return http::Response{.status = 200, .body = std::move(body), .etag = {}, .last_modified = {}};
        });
    }();
    if (!response) {
        return forward_error(response);
    }
    if (!response->ok()) {
        return fail("could not download {} from `{}` (HTTP {})", display_name(tool), url, response->status);
    }
    if (const auto sum = sha256_hex(response->body); sum != download->sha256) {
        return fail("the download of {} from `{}` has checksum sha256:{}, but cx expects sha256:{}; it was not "
                    "installed",
                    display_name(tool), url, sum, download->sha256);
    }
    // Unpack next to the final directory, then rename: another cx may be installing
    // the same tool, and an interrupted unpack must not look installed.
    const auto staging = paths->dir.parent_path() / std::format(".{}.{}", paths->dir.filename().string(),
                                                                random_suffix());
    const auto cleanup = [&] { (void)fs::remove_all(staging); };
    auto unpacked = fs::create_directories(staging)
                        .and_then([&] { return unpack(response->body, *download, url, staging); })
                        .and_then([&]() -> Result<void> {
                            if (!fs::exists(staging / path{std::string{download->program}})) {
                                return fail("the archive has no `{}`", download->program);
                            }
                            return fs::write_file(staging / ".cx-tool.toml",
                                                  std::format("tool = \"{}\"\nversion = \"{}\"\nurl = \"{}\"\n"
                                                              "sha256 = \"{}\"\n",
                                                              name(tool), pinned_version(tool), download->url,
                                                              download->sha256));
                        })
                        .transform_error(context(std::format("could not unpack {} {} from `{}`", display_name(tool),
                                                             pinned_version(tool), url)));
    if (!unpacked) {
        cleanup();
        return forward_error(unpacked);
    }
    if (fs::exists(paths->dir) && !fs::exists(paths->marker)) {
        (void)fs::remove_all(paths->dir); // left over from an older, incomplete install
    }
    std::error_code ec;
    std::filesystem::rename(staging, paths->dir, ec);
    if (ec) {
        cleanup();
        if (!fs::exists(paths->marker)) {
            return fail("could not move {} into `{}`: {}", display_name(tool), paths->dir.string(), ec.message());
        }
        // Another cx finished first; use its copy.
    }
    term::status("Installed", "{} v{} in `{}`", name(tool), pinned_version(tool), paths->dir.string());
    return Installed{.tool = located, .fresh = true};
}

Result<path> tools_dir() {
    return fs::cache_dir().transform([](const path& cache) { return cache / "tools"; });
}

std::optional<std::string> probe_version(const path& program) {
    auto out = process::run({program.string(), "--version"}, {.capture_stdout = true, .silence_stderr = true});
    if (!out || !out->ok()) {
        return std::nullopt;
    }
    return parse_version(out->stdout_text);
}

std::optional<std::string> parse_version(std::string_view output) {
    const auto digit = [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; };
    for (std::size_t i = 0; i < output.size(); ++i) {
        // A version starts a word: not "clang-format-18" or "x86_64".
        if (!digit(output[i]) || (i > 0 && (std::isalnum(static_cast<unsigned char>(output[i - 1])) != 0 ||
                                            output[i - 1] == '-' || output[i - 1] == '_' || output[i - 1] == '.'))) {
            continue;
        }
        std::size_t end = i;
        std::size_t dots = 0;
        while (end < output.size() && (digit(output[end]) || (output[end] == '.' && end + 1 < output.size() &&
                                                               digit(output[end + 1])))) {
            dots += output[end] == '.' ? 1 : 0;
            ++end;
        }
        if (dots > 0) {
            return std::string{output.substr(i, end - i)};
        }
        i = end;
    }
    return std::nullopt;
}

bool at_least(std::string_view version, std::string_view minimum) {
    const auto parts = [](std::string_view text) {
        std::vector<std::uint64_t> out;
        std::uint64_t n = 0;
        bool any = false;
        for (char c : text) {
            if (std::isdigit(static_cast<unsigned char>(c)) != 0) {
                n = n * 10 + static_cast<std::uint64_t>(c - '0');
                any = true;
            } else if (c == '.') {
                out.push_back(n);
                n = 0;
                any = false;
            } else {
                break; // "-rc1" and the like
            }
        }
        if (any) {
            out.push_back(n);
        }
        return out;
    };
    auto a = parts(version);
    auto b = parts(minimum);
    const auto size = std::max(a.size(), b.size());
    a.resize(size, 0);
    b.resize(size, 0);
    return a >= b;
}

Result<std::vector<std::string>> scons_command() {
    return require(Tool::SCons).and_then([](const Located& scons) -> Result<std::vector<std::string>> {
        if (scons.source != Source::Managed) {
            return std::vector<std::string>{scons.program.string()};
        }
        // The unpacked wheel is a directory with the `SCons` package in it. A launcher
        // next to it puts it on sys.path and calls what the `scons` entry point calls (a
        // file, because the command ends up in a CMake list, where `-c "a; b"` would split).
        const auto dir = scons.program.parent_path().parent_path();
        const auto launcher = dir / "cx-scons.py";
        const auto text = "import os, sys\n"
                          "sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))\n"
                          "import SCons.Script\n"
                          "SCons.Script.main()\n";
        return fs::write_if_changed(launcher, text)
            .and_then([](bool) { return require(Tool::Python); })
            .transform([&](const Located& python) {
                return std::vector<std::string>{python.program.string(), launcher.string()};
            });
    });
}

std::string download_url(std::string_view url, Tool tool, std::string_view mirror) {
    if (mirror.empty()) {
        return std::string{url};
    }
    const auto file = url.substr(url.rfind('/') + 1);
    std::string base{mirror};
    while (base.ends_with('/')) {
        base.pop_back();
    }
    return std::format("{}/{}/{}/{}", base, name(tool), pinned_version(tool), file);
}

} // namespace cx::provision
