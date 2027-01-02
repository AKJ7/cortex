cmake_minimum_required(VERSION 3.28)

# cx.toml is the single source of the version: cortex is also a cx package, built
# with `cx build` (see cx.toml). Read `package.version`, and check that the
# CX_VERSION define cx passes agrees with it.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/cx.toml" _cx_manifest)
if(NOT _cx_manifest MATCHES "\nversion = \"([0-9]+\\.[0-9]+\\.[0-9]+)\"")
    message(FATAL_ERROR "could not read `package.version` from cx.toml")
endif()
set(CX_PACKAGE_VERSION "${CMAKE_MATCH_1}")
string(REPLACE "." "\\." _cx_version_regex "${CX_PACKAGE_VERSION}")
if(NOT _cx_manifest MATCHES "'CX_VERSION=\"${_cx_version_regex}\"'")
    message(FATAL_ERROR "cx.toml: `[build] defines` must contain CX_VERSION=\"${CX_PACKAGE_VERSION}\" "
                        "(the same version as `package.version`)")
endif()

project(cortex
    VERSION ${CX_PACKAGE_VERSION}
    DESCRIPTION "cx: a package manager and build tool for C and C++"
    LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# cx is built on std::expected. Clang 18 with libstdc++ (Ubuntu 24.04's default clang)
# doesn't get it: libstdc++ only declares it when __cpp_concepts >= 202002L, which
# Clang reports from 19 on. Say so here instead of with hundreds of errors later.
include(CheckCXXSourceCompiles)
set(CMAKE_REQUIRED_FLAGS "${CMAKE_CXX${CMAKE_CXX_STANDARD}_STANDARD_COMPILE_OPTION}")
check_cxx_source_compiles("#include <expected>
int main() { std::expected<int, int> e{1}; return *e - 1; }" CX_HAVE_STD_EXPECTED)
unset(CMAKE_REQUIRED_FLAGS)
if(NOT CX_HAVE_STD_EXPECTED)
    message(FATAL_ERROR "cx needs std::expected (C++23), which this compiler and standard library don't provide "
                        "(${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}). Use GCC 14 or newer, Clang 19 or "
                        "newer (Clang 18 only with libc++: -DCMAKE_CXX_FLAGS=-stdlib=libc++), or MSVC from Visual "
                        "Studio 2022, e.g. `CXX=clang++-20 cmake -S . -B build`.")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

option(CX_BUILD_TESTS "Build the cx test suite" ${PROJECT_IS_TOP_LEVEL})
option(CX_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

include(cmake/Dependencies.cmake)

# Everything except main() lives in a library so the tests can link it.
add_library(cx_core STATIC
    src/cx/buildsys/artifact_store.cpp
    src/cx/buildsys/build.cpp
    src/cx/buildsys/build_lock.cpp
    src/cx/buildsys/build_model.cpp
    src/cx/buildsys/build_script.cpp
    src/cx/buildsys/build_output.cpp
    src/cx/buildsys/cache.cpp
    src/cx/buildsys/check.cpp
    src/cx/buildsys/compile_commands.cpp
    src/cx/buildsys/conan_xmake.cpp
    src/cx/buildsys/compilers.cpp
    src/cx/buildsys/msvc.cpp
    src/cx/buildsys/cmake_external.cpp
    src/cx/buildsys/cmake_gen.cpp
    src/cx/buildsys/cmake_provider.cpp
    src/cx/buildsys/firmware.cpp
    src/cx/buildsys/foreign.cpp
    src/cx/buildsys/install.cpp
    src/cx/buildsys/lints.cpp
    src/cx/buildsys/ninja_gen.cpp
    src/cx/buildsys/pkg_config.cpp
    src/cx/buildsys/provision.cpp
    src/cx/buildsys/reproducible.cpp
    src/cx/buildsys/resources.cpp
    src/cx/buildsys/std_module.cpp
    src/cx/buildsys/target_preset.cpp
    src/cx/buildsys/timings.cpp
    src/cx/buildsys/toolchain.cpp
    src/cx/buildsys/visibility.cpp
    src/cx/cli/args.cpp
    src/cx/cli/cli.cpp
    src/cx/cli/completions.cpp
    src/cx/cli/manpages.cpp
    src/cx/cli/markup.cpp
    src/cx/cli/command_docs.cpp
    src/cx/cli/external.cpp
    src/cx/cli/mcp.cpp
    src/cx/cli/messages.cpp
    src/cx/commands/audit.cpp
    src/cx/commands/bench.cpp
    src/cx/commands/coverage.cpp
    src/cx/commands/discover.cpp
    src/cx/commands/dist.cpp
    src/cx/commands/hygiene.cpp
    src/cx/commands/index_batch.cpp
    src/cx/commands/index_check.cpp
    src/cx/commands/index_container.cpp
    src/cx/commands/index_files.cpp
    src/cx/commands/index_init.cpp
    src/cx/commands/index_lint.cpp
    src/cx/commands/index_overlay.cpp
    src/cx/commands/index_tools.cpp
    src/cx/commands/inspect.cpp
    src/cx/commands/policy.cpp
    src/cx/commands/doc.cpp
    src/cx/commands/sbom.cpp
    src/cx/commands/semver_check.cpp
    src/cx/commands/self_update.cpp
    src/cx/commands/skills.cpp
    src/cx/commands/test_runner.cpp
    src/cx/commands/tools.cpp
    src/cx/commands/tree.cpp
    src/cx/commands/upgrade.cpp
    src/cx/commands/vendor.cpp
    src/cx/commands/watch.cpp
    src/cx/commands/why_settings.cpp
    src/cx/config/config.cpp
    src/cx/config/credential.cpp
    src/cx/config/keychain.cpp
    src/cx/fetch/git.cpp
    src/cx/fetch/http.cpp
    src/cx/fetch/patch.cpp
    src/cx/formats/ar.cpp
    src/cx/formats/archive.cpp
    src/cx/formats/deflate.cpp
    src/cx/formats/diff.cpp
    src/cx/formats/json.cpp
    src/cx/formats/jwt.cpp
    src/cx/formats/limits.cpp
    src/cx/formats/sha256.cpp
    src/cx/formats/signing.cpp
    src/cx/formats/spdx.cpp
    src/cx/formats/toml.cpp
    src/cx/formats/toml_schema.cpp
    src/cx/formats/xz.cpp
    src/cx/formats/yaml.cpp
    src/cx/formats/zip.cpp
    src/cx/project/cfg.cpp
    src/cx/project/importer.cpp
    src/cx/project/layout.cpp
    src/cx/project/manifest.cpp
    src/cx/project/manifest_edit.cpp
    src/cx/project/profile.cpp
    src/cx/project/scaffold.cpp
    src/cx/project/template.cpp
    src/cx/project/script.cpp
    src/cx/project/workspace.cpp
    src/cx/registry/binary.cpp
    src/cx/registry/accounts.cpp
    src/cx/registry/checks.cpp
    src/cx/registry/file_list.cpp
    src/cx/registry/index.cpp
    src/cx/registry/index_import.cpp
    src/cx/registry/source_scan.cpp
    src/cx/registry/outside.cpp
    src/cx/registry/owners.cpp
    src/cx/registry/provider.cpp
    src/cx/registry/publish.cpp
    src/cx/registry/quota.cpp
    src/cx/registry/search.cpp
    src/cx/registry/s3_storage.cpp
    src/cx/registry/server.cpp
    src/cx/registry/server_account.cpp
    src/cx/registry/site.cpp
    src/cx/registry/storage.cpp
    src/cx/registry/trusted_publishing.cpp
    src/cx/registry/web.cpp
    src/cx/resolve/links.cpp
    src/cx/resolve/lockfile.cpp
    src/cx/resolve/resolver.cpp
    src/cx/resolve/semver.cpp
    src/cx/resolve/version_set.cpp
    src/cx/solver/pubgrub.cpp
    src/cx/solver/report.cpp
    src/cx/support/diagnostic.cpp
    src/cx/support/fs.cpp
    src/cx/support/lock_posix.cpp
    src/cx/support/lock_win.cpp
    src/cx/support/net_posix.cpp
    src/cx/support/net_win.cpp
    src/cx/support/number.cpp
    src/cx/support/process.cpp
    src/cx/support/process_posix.cpp
    src/cx/support/process_win.cpp
    src/cx/support/suggest.cpp
    src/cx/support/term.cpp
    src/cx/support/time.cpp
)
target_include_directories(cx_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")

# The agent skills of skills/, compiled in for `cx skills install` (cx.toml's
# [[generate]] runs the same script).
file(GLOB_RECURSE _cx_skill_files CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/skills/*")
set(_cx_skills_data "${CMAKE_CURRENT_BINARY_DIR}/generated/cx_skills_data.cpp")
add_custom_command(
    OUTPUT "${_cx_skills_data}"
    COMMAND "${CMAKE_COMMAND}" "-DSKILLS_DIR=${CMAKE_CURRENT_SOURCE_DIR}/skills" "-DOUTPUT=${_cx_skills_data}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedSkills.cmake"
    DEPENDS ${_cx_skill_files} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedSkills.cmake"
    COMMENT "Embedding the agent skills"
    VERBATIM)
target_sources(cx_core PRIVATE "${_cx_skills_data}")
target_compile_definitions(cx_core PUBLIC "CX_VERSION=\"${PROJECT_VERSION}\"")
target_compile_features(cx_core PUBLIC cxx_std_23)
target_link_libraries(cx_core PRIVATE CURL::libcurl cx_monocypher cx_crypto miette::miette)

if(MSVC)
    # /utf-8: the sources are UTF-8 (e.g. the box-drawing characters of `cx tree`).
    # /bigobj: a debug build of cli.cpp has more sections than an object file may have by default.
    target_compile_options(cx_core PUBLIC /utf-8 /bigobj PRIVATE /W4)
    # getenv() and friends are fine for cx; their _s variants are not portable.
    target_compile_definitions(cx_core PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(cx_core PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion)
endif()
if(CX_WARNINGS_AS_ERRORS)
    set_target_properties(cx_core PROPERTIES COMPILE_WARNING_AS_ERROR ON)
endif()

add_executable(cx src/main.cpp)
target_link_libraries(cx PRIVATE cx_core)
if(WIN32)
    # Makes the process code page UTF-8, so std::string paths, getenv and the console
    # use UTF-8 like everywhere else; cx converts to UTF-16 only at the OS boundary.
    target_sources(cx PRIVATE src/cx.manifest)
endif()

# The registry server, next to cx so the tests find it.
add_executable(cx-registry src/bin/cx-registry.cpp)
target_link_libraries(cx-registry PRIVATE cx_core)
if(WIN32)
    target_sources(cx-registry PRIVATE src/cx.manifest)
endif()

include(GNUInstallDirs)
install(TARGETS cx cx-registry RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

if(CX_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# The cx book (docs/src/ and the resolver design) with Doxygen, from the Doxyfile at the
# root: `cmake --build build --target docs` writes build/docs/html/. Only defined when
# Doxygen 1.10+ is found (its GitHub-style heading ids make the pages' links work);
# point DOXYGEN_EXECUTABLE at another one, e.g. the release cx downloads (`cx tools
# install doxygen`). `cx doc` builds the same book into target/doc/cx/.
find_package(Doxygen 1.10 QUIET)
if(DOXYGEN_FOUND)
    set(_cx_docs_config "${CMAKE_BINARY_DIR}/Doxyfile.docs")
    file(CONFIGURE OUTPUT "${_cx_docs_config}" CONTENT
"@INCLUDE = \"${CMAKE_SOURCE_DIR}/Doxyfile\"
PROJECT_NUMBER = ${PROJECT_VERSION}
OUTPUT_DIRECTORY = \"${CMAKE_BINARY_DIR}/docs\"
")
    file(GLOB_RECURSE _cx_docs_pages CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/docs/src/*.md"
        "${CMAKE_SOURCE_DIR}/docs/theme/*")
    add_custom_command(
        OUTPUT "${CMAKE_BINARY_DIR}/docs/html/index.html"
        COMMAND "${CMAKE_COMMAND}" -E rm -rf "${CMAKE_BINARY_DIR}/docs"
        COMMAND Doxygen::doxygen "${_cx_docs_config}"
        DEPENDS "${CMAKE_SOURCE_DIR}/Doxyfile" ${_cx_docs_pages}
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        COMMENT "Building the cx book with Doxygen (build/docs/html/)"
        VERBATIM)
    add_custom_target(docs DEPENDS "${CMAKE_BINARY_DIR}/docs/html/index.html")
endif()
