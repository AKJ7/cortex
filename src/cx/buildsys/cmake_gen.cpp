/**
 * @file cmake_gen.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Generating `target/cx/CMakeLists.txt` from a resolution.
 */
#include "cx/buildsys/cmake_gen.hpp"

#include "cx/buildsys/build_model.hpp"
#include "cx/buildsys/cmake_external.hpp"
#include "cx/buildsys/foreign.hpp"
#include "cx/buildsys/lints.hpp"
#include "cx/buildsys/pkg_config.hpp"
#include "cx/buildsys/resources.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"
#include "cx/support/version.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <concepts>
#include <map>
#include <optional>
#include <set>

namespace cx {
namespace {

std::string upper(std::string_view s) {
    std::string out{s};
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return out;
}

/// Quotes a value for use inside a CMake bracket-free quoted argument.
std::string q(std::string_view s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\' || c == '$' || c == ';') {
            out += '\\';
        }
        out += c;
    }
    out += '"';
    return out;
}

template <typename P>
    requires std::same_as<P, std::filesystem::path>
std::string q(const P& p) {
    return q(std::string_view{p.generic_string()});
}

/// A public include directory: used from its place in the build, and from
/// <prefix>/include once installed (so exported targets are relocatable).
std::string build_interface(const std::filesystem::path& dir) {
    auto quoted = q(dir);
    return "\"$<BUILD_INTERFACE:" + quoted.substr(1, quoted.size() - 2) + ">\" \"$<INSTALL_INTERFACE:include>\"";
}

/// A CMake bracket argument: the text exactly, without escapes.
std::string cmake_bracket(std::string_view text) {
    std::string equals;
    // `text]` too: a text that ends in `]` would close a bracket of its level early.
    while ((std::string{text} + "]").find("]" + equals + "]") != std::string::npos) {
        equals += '=';
    }
    return std::format("[{0}[{1}]{0}]", equals, text);
}

std::string join_quoted(const std::vector<std::string>& items) {
    std::string out;
    for (const auto& item : items) {
        out += ' ';
        out += q(item);
    }
    return out;
}

std::string compile_feature(Language language, int standard) {
    return language == Language::Cxx ? std::format("cxx_std_{}", standard) : std::format("c_std_{}", standard);
}

/// Candidate CMake targets for a non-native dependency when the manifest lists none.
std::vector<std::string> guessed_targets(const ResolvedPackage& pkg) {
    std::vector<std::string> candidates;
    const auto add = [&](std::string name) {
        if (!std::ranges::contains(candidates, name)) {
            candidates.push_back(std::move(name));
        }
    };
    std::vector<std::string> bases{std::string{package_base_name(pkg.name)}};
    if (pkg.is_external()) {
        bases.insert(bases.begin(), pkg.declaration.system.package);
    }
    for (const auto& base : bases) {
        add(base + "::" + base);
        add(base);
    }
    return candidates;
}

std::string cmake_version(const std::string& version) {
    // CMake only accepts numeric dotted versions: strip "-alpha" style suffixes.
    std::string out;
    for (char c : version) {
        if ((c >= '0' && c <= '9') || c == '.') {
            out += c;
        } else {
            break;
        }
    }
    while (!out.empty() && out.back() == '.') {
        out.pop_back();
    }
    return out.empty() ? "0.0.0" : out;
}

// Raw text: contains braces, so it must not go through std::format.
constexpr std::string_view kHelpers = R"cmake(# target_link_libraries, plus the scope LINK_ONLY: users of `target` link `item`
# but don't get its headers (a private dependency of an imported static library).
function(cx_link_item target scope item)
  if(scope STREQUAL "LINK_ONLY")
    target_link_libraries("${target}" INTERFACE "$<LINK_ONLY:${item}>")
  else()
    target_link_libraries("${target}" ${scope} "${item}")
  endif()
endfunction()

# Links `target` against the first existing library target among the candidates.
function(cx_link target scope dep)
  foreach(candidate IN LISTS ARGN)
    if(TARGET "${candidate}")
      get_target_property(_cx_type "${candidate}" TYPE)
      if(_cx_type MATCHES "LIBRARY$")
        cx_link_item("${target}" ${scope} "${candidate}")
        return()
      endif()
    endif()
  endforeach()
  # Old-style find modules only set <Package>_LIBRARIES / <Package>_INCLUDE_DIRS.
  foreach(candidate IN LISTS ARGN)
    if(DEFINED ${candidate}_LIBRARIES)
      foreach(_cx_library IN LISTS ${candidate}_LIBRARIES)
        cx_link_item("${target}" ${scope} "${_cx_library}")
      endforeach()
      if(DEFINED ${candidate}_INCLUDE_DIRS AND NOT scope STREQUAL "LINK_ONLY")
        target_include_directories("${target}" ${scope} ${${candidate}_INCLUDE_DIRS})
      endif()
      return()
    endif()
  endforeach()
  string(REPLACE ";" ", " _cx_tried "${ARGN}")
  message(FATAL_ERROR "cx: no CMake library target found for dependency '${dep}' (tried: ${_cx_tried}).\n"
                      "Set `targets = [\"...\"]` for it in cx.toml.")
endfunction()

# Links a list of explicitly named targets, with a helpful error if one is missing.
function(cx_link_exact target scope dep)
  foreach(candidate IN LISTS ARGN)
    if(NOT TARGET "${candidate}")
      message(FATAL_ERROR "cx: dependency '${dep}' does not define the CMake target '${candidate}' listed in cx.toml.")
    endif()
    cx_link_item("${target}" ${scope} "${candidate}")
  endforeach()
endfunction()

)cmake";

// Test cases: `cx_test_cases()` registers a test program whose cases ctest
// lists when it runs (like CMake's `DISCOVERY_MODE PRE_TEST`), so a build never runs test
// code. The script it writes runs the program's list command, through the runner when
// cross-compiling, and turns each case into a ctest test named `<program>/<case>`.
constexpr std::string_view kTestCaseHelpersHead = R"cmake(# --- test cases, listed when ctest runs
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/cx_test_cases.cmake" @ONLY CONTENT [====[
)cmake";

// The script itself (`cx_list_test_cases`), which the Ninja backend writes too.
constexpr std::string_view kTestCaseScript = R"cmake(# Written by cx: lists a test program's cases when ctest runs.
function(_cx_bracket out text)
  set(eq "")
  while("${text}]" MATCHES "\\]${eq}\\]")
    string(APPEND eq "=")
  endwhile()
  set(${out} "[${eq}[${text}]${eq}]" PARENT_SCOPE)
endfunction()

function(cx_list_test_cases)
  cmake_parse_arguments(PARSE_ARGV 0 arg "" "FRAMEWORK;EXE;PROGRAM;PREFIX;WORKDIR;OUT;PATH_PREPEND" "EMULATOR")
  set(emulator "")
  foreach(e IN LISTS arg_EMULATOR)
    _cx_bracket(b "${e}")
    string(APPEND emulator " ${b}")
  endforeach()
  # QEMU booting the program on an emulated board: arguments are the kernel's command line, and
  # what the program writes through semihosting arrives on stderr, among QEMU's own messages.
  set(board FALSE)
  set(append "")
  if(arg_EMULATOR)
    list(GET arg_EMULATOR 0 first)
    list(GET arg_EMULATOR -1 last)
    get_filename_component(first "${first}" NAME)
    if(first MATCHES "^qemu-system-" AND last STREQUAL "-kernel")
      set(board TRUE)
      set(append " -append")
    endif()
  endif()
  _cx_bracket(exe "${arg_EXE}")
  _cx_bracket(workdir "${arg_WORKDIR}")
  set(props "WORKING_DIRECTORY ${workdir}")
  if(arg_PATH_PREPEND)
    _cx_bracket(env "PATH=path_list_prepend:${arg_PATH_PREPEND}")
    string(APPEND props " ENVIRONMENT_MODIFICATION ${env}")
    set(old_path "$ENV{PATH}")
    set(ENV{PATH} "${arg_PATH_PREPEND};$ENV{PATH}")
  endif()
  if(arg_FRAMEWORK STREQUAL "gtest")
    set(list_args --gtest_list_tests)
  elseif(arg_FRAMEWORK STREQUAL "catch2")
    set(list_args --list-tests --verbosity quiet)
  elseif(arg_FRAMEWORK STREQUAL "doctest")
    set(list_args --list-test-cases --no-version)
  else()
    set(list_args --cx-list)
  endif()
  if(board)
    string(REPLACE ";" " " list_args "${list_args}")
    set(list_args -append "${list_args}")
  endif()
  execute_process(COMMAND ${arg_EMULATOR} "${arg_EXE}" ${list_args}
                  WORKING_DIRECTORY "${arg_WORKDIR}" OUTPUT_VARIABLE output ERROR_VARIABLE errors
                  RESULT_VARIABLE status TIMEOUT 60)
  if(arg_PATH_PREPEND)
    set(ENV{PATH} "${old_path}")
  endif()
  _cx_bracket(program "${arg_PROGRAM}")
  set(content "# Written by cx when ctest ran: the cases of ${arg_PROGRAM} (${arg_FRAMEWORK}).\n")
  if(NOT status STREQUAL "0")
    message(WARNING "cx: could not list the ${arg_FRAMEWORK} test cases of `${arg_PROGRAM}` (${status}), so it "
                    "runs as one test. ${errors}")
    string(APPEND content "add_test(${program}${emulator} ${exe})\nset_tests_properties(${program} PROPERTIES ${props})\n")
    file(WRITE "${arg_OUT}" "${content}")
    return()
  endif()
  if(board)
    string(APPEND output "\n${errors}")
    string(REGEX REPLACE "(^|\n)qemu-system-[^\n]*" "\\1" output "${output}")
    # Its timers' messages don't start with its name.
    string(REGEX REPLACE "(^|\n)Timer with (period|delta) zero, disabling" "\\1" output "${output}")
  endif()
  # Lines become list items: hide the characters CMake lists treat specially.
  string(ASCII 1 semicolon)
  string(ASCII 2 open)
  string(ASCII 3 close)
  string(REPLACE ";" "${semicolon}" output "${output}")
  string(REPLACE "[" "${open}" output "${output}")
  string(REPLACE "]" "${close}" output "${output}")
  string(REPLACE "\r" "" output "${output}")
  string(REPLACE "\n" ";" lines "${output}")
  set(suite "")
  set(found FALSE)
  foreach(line IN LISTS lines)
    string(REPLACE "${semicolon}" ";" line "${line}")
    string(REPLACE "${open}" "[" line "${line}")
    string(REPLACE "${close}" "]" line "${line}")
    set(case "")
    if(arg_FRAMEWORK STREQUAL "gtest")
      # "Suite." lines, then "  Case" lines (with "  # GetParam() = ..." after some).
      if(line MATCHES "^  ([^ #]+)")
        set(test "${CMAKE_MATCH_1}")
        set(case "${suite}${test}")
        if(suite MATCHES "^DISABLED_" OR test MATCHES "^DISABLED_")
          set(case "")
        endif()
        set(run "--gtest_filter=${case}")
      elseif(line MATCHES "^([^ #]+)")
        set(suite "${CMAKE_MATCH_1}")
      endif()
    elseif(arg_FRAMEWORK STREQUAL "catch2")
      if(NOT line STREQUAL "")
        set(case "${line}")
        set(run "${line}")
        foreach(c "\\" "," "[" "]" "*" "\"" "~")
          string(REPLACE "${c}" "\\${c}" run "${run}")
        endforeach()
      endif()
    elseif(arg_FRAMEWORK STREQUAL "doctest")
      if(NOT line STREQUAL "" AND NOT line MATCHES "^\\[doctest\\]" AND NOT line MATCHES "^=+$")
        set(case "${line}")
        string(REPLACE "," "\\," run "--test-case=${line}")
      endif()
    elseif(NOT line STREQUAL "")
      set(case "${line}")
      set(run "${line}")
    endif()
    if(NOT case STREQUAL "")
      _cx_bracket(name "${arg_PREFIX}${case}")
      _cx_bracket(argument "${run}")
      string(APPEND content "add_test(${name}${emulator} ${exe}${append} ${argument})\nset_tests_properties(${name} PROPERTIES ${props})\n")
      set(found TRUE)
    endif()
  endforeach()
  # A program that lists no cases still runs, as one test, rather than vanishing.
  if(NOT found)
    string(APPEND content "add_test(${program}${emulator} ${exe})\nset_tests_properties(${program} PROPERTIES ${props})\n")
  endif()
  file(WRITE "${arg_OUT}" "${content}")
endfunction()
)cmake";

constexpr std::string_view kTestCaseHelpersTail = R"cmake(]====])

# Registers `target`'s cases through a TEST_INCLUDE_FILES script that lists them when ctest
# runs (again whenever the program or either script is newer than the list).
function(cx_test_cases target framework program workdir path_prepend)
  set(emulator "")
  if(CMAKE_CROSSCOMPILING)
    if(NOT CMAKE_CROSSCOMPILING_EMULATOR)
      message(WARNING "cx: cross-compiling without a `runner`, so the cases of `${program}` can't be listed; it "
                      "runs as one test.")
      add_test(NAME "${program}" COMMAND ${target} WORKING_DIRECTORY "${workdir}")
      return()
    endif()
    foreach(e IN LISTS CMAKE_CROSSCOMPILING_EMULATOR)
      string(APPEND emulator " [==[${e}]==]")
    endforeach()
  endif()
  set(path_arg "")
  if(NOT path_prepend STREQUAL "")
    set(path_arg " PATH_PREPEND [==[${path_prepend}]==]")
  endif()
  set(dir "${CMAKE_BINARY_DIR}/cx-test-cases")
  get_property(multi GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
  if(multi)
    set(include_file "${dir}/${target}-include-$<CONFIG>.cmake")
  else()
    set(include_file "${dir}/${target}-include.cmake")
  endif()
  set(body "set(_cx_exe [==[$<TARGET_FILE:${target}>]==])
set(_cx_out [==[${dir}/${target}-$<CONFIG>.cmake]==])
if(NOT EXISTS \"\${_cx_exe}\")
  add_test([==[${program}]==] \"\${_cx_exe}\")
else()
  if(NOT EXISTS \"\${_cx_out}\" OR \"\${_cx_exe}\" IS_NEWER_THAN \"\${_cx_out}\" OR [==[${include_file}]==] IS_NEWER_THAN \"\${_cx_out}\" OR [==[${CMAKE_BINARY_DIR}/cx_test_cases.cmake]==] IS_NEWER_THAN \"\${_cx_out}\")
    include([==[${CMAKE_BINARY_DIR}/cx_test_cases.cmake]==])
    cx_list_test_cases(FRAMEWORK ${framework} EXE \"\${_cx_exe}\" PROGRAM [==[${program}]==] PREFIX [==[${program}/]==] WORKDIR [==[${workdir}]==] OUT \"\${_cx_out}\"${path_arg} EMULATOR${emulator})
  endif()
  include(\"\${_cx_out}\")
endif()
")
  file(GENERATE OUTPUT "${include_file}" CONTENT "${body}")
  if(multi)
    file(WRITE "${dir}/${target}-include.cmake"
         "include(\"${dir}/${target}-include-\${CTEST_CONFIGURATION_TYPE}.cmake\" OPTIONAL)\n")
  endif()
  set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${dir}/${target}-include.cmake")
endfunction()

)cmake";

// Dependencies with their own build systems (see foreign.hpp). Raw text, as kHelpers.
constexpr std::string_view kForeignHelpers = R"cmake(# --- dependencies built with configure or SCons
include(ExternalProject)
cmake_host_system_information(RESULT _cx_foreign_jobs QUERY NUMBER_OF_LOGICAL_CORES)

# Builds a project with its own build system (`kind` "configure" or "scons") at build
# time, in a copy of its sources under `root`, and wraps its static libraries in the
# INTERFACE target `<name>::<name>`. With `always` (path dependencies, which can change
# unseen), changed sources are copied and the build step runs again every time.
function(cx_foreign name id kind source root always)
  cmake_parse_arguments(PARSE_ARGV 6 _cx "AUTORECONF" "" "LIBS;INCLUDE_DIRS;OPTIONS")
  set(_cx_src "${root}/src")
  set(_cx_prefix "${root}/install")
  # The compilers CMake found, so the project is built with the same toolchain.
  set(_cx_env "")
  foreach(_cx_var IN ITEMS CC:CMAKE_C_COMPILER CXX:CMAKE_CXX_COMPILER AR:CMAKE_AR RANLIB:CMAKE_RANLIB)
    string(REPLACE ":" ";" _cx_pair "${_cx_var}")
    list(GET _cx_pair 0 _cx_env_name)
    list(GET _cx_pair 1 _cx_cmake_name)
    if(${_cx_cmake_name})
      list(APPEND _cx_env "${_cx_env_name}=${${_cx_cmake_name}}")
    endif()
  endforeach()
  # The steps run through CMake scripts (for their logs), outside any job server of the
  # outer build: give make its own job count, and not the outer make's flags.
  set(_cx_make "${CMAKE_COMMAND}" -E env --unset=MAKEFLAGS --unset=MFLAGS ${_cx_env} "${CX_TOOL_MAKE}"
      "-j${_cx_foreign_jobs}")
  if(kind STREQUAL "configure")
    if(NOT CX_TOOL_MAKE)
      message(FATAL_ERROR "cx: dependency '${name}' is built with configure and make, but CX_TOOL_MAKE is not set. "
                          "Build with cx, which finds make (`tools.make`).")
    endif()
    set(_cx_configure "")
    if(_cx_AUTORECONF)
      list(APPEND _cx_configure "${CMAKE_COMMAND}" -E chdir "${_cx_src}" "${CX_TOOL_AUTORECONF}" --install --force
           COMMAND)
    endif()
    set(_cx_host "")
    if(CX_TARGET_TRIPLE)
      set(_cx_host "--host=${CX_TARGET_TRIPLE}")
    endif()
    list(APPEND _cx_configure "${CMAKE_COMMAND}" -E env ${_cx_env} sh "${_cx_src}/configure"
         "--prefix=${_cx_prefix}" "--libdir=${_cx_prefix}/lib" "--includedir=${_cx_prefix}/include"
         --disable-shared --enable-static --with-pic ${_cx_host} ${_cx_OPTIONS})
    set(_cx_build ${_cx_make} COMMAND ${_cx_make} install)
    set(_cx_lib_base "${_cx_prefix}/lib")
    set(_cx_include_base "${_cx_prefix}")
  else()
    if(NOT CX_TOOL_SCONS)
      message(FATAL_ERROR "cx: dependency '${name}' is built with SCons, but CX_TOOL_SCONS is not set. Build with "
                          "cx, which finds SCons (`tools.scons`).")
    endif()
    set(_cx_configure "${CMAKE_COMMAND}" -E true)
    set(_cx_build "${CMAKE_COMMAND}" -E env ${_cx_env} ${CX_TOOL_SCONS} "-j${_cx_foreign_jobs}" ${_cx_OPTIONS})
    set(_cx_lib_base "${_cx_src}")
    set(_cx_include_base "${_cx_src}")
  endif()
  # `[<dir>/]<name>`: lib<name>.a (<name>.lib with MSVC), or a file name as it is.
  set(_cx_files "")
  foreach(_cx_lib IN LISTS _cx_LIBS)
    get_filename_component(_cx_dir "${_cx_lib}" DIRECTORY)
    get_filename_component(_cx_file "${_cx_lib}" NAME)
    if(NOT _cx_file MATCHES "\.(a|lib)$")
      set(_cx_file "${CMAKE_STATIC_LIBRARY_PREFIX}${_cx_file}${CMAKE_STATIC_LIBRARY_SUFFIX}")
    endif()
    if(_cx_dir)
      list(APPEND _cx_files "${_cx_lib_base}/${_cx_dir}/${_cx_file}")
    else()
      list(APPEND _cx_files "${_cx_lib_base}/${_cx_file}")
    endif()
  endforeach()
  set(_cx_copy "${CMAKE_COMMAND}" -E copy_directory "${source}" "${_cx_src}")
  if(always)
    # Copy changed sources as part of the build step, so that configure doesn't run
    # again every time (a changed configure script needs `cx clean`).
    if(CMAKE_VERSION VERSION_LESS 3.26)
      set(_cx_build ${_cx_copy} COMMAND ${_cx_build})
    else()
      set(_cx_build "${CMAKE_COMMAND}" -E copy_directory_if_different "${source}" "${_cx_src}" COMMAND ${_cx_build})
    endif()
  endif()
  set(_cx_target "cx_foreign_${id}")
  ExternalProject_Add(${_cx_target}_build
    PREFIX "${root}"
    SOURCE_DIR "${_cx_src}"
    DOWNLOAD_COMMAND ${_cx_copy}
    CONFIGURE_COMMAND ${_cx_configure}
    BUILD_COMMAND ${_cx_build}
    INSTALL_COMMAND ""
    BUILD_IN_SOURCE TRUE
    BUILD_ALWAYS ${always}
    BUILD_BYPRODUCTS ${_cx_files}
    LOG_CONFIGURE TRUE
    LOG_BUILD TRUE
    LOG_OUTPUT_ON_FAILURE TRUE
    EXCLUDE_FROM_ALL TRUE)
  set(_cx_includes "")
  foreach(_cx_dir IN LISTS _cx_INCLUDE_DIRS)
    list(APPEND _cx_includes "${_cx_include_base}/${_cx_dir}")
  endforeach()
  file(MAKE_DIRECTORY ${_cx_includes})
  add_library(${_cx_target} INTERFACE)
  target_include_directories(${_cx_target} SYSTEM INTERFACE ${_cx_includes})
  set(_cx_index 0)
  foreach(_cx_file IN LISTS _cx_files)
    add_library(${_cx_target}_${_cx_index} STATIC IMPORTED GLOBAL)
    set_target_properties(${_cx_target}_${_cx_index} PROPERTIES IMPORTED_LOCATION "${_cx_file}")
    target_link_libraries(${_cx_target} INTERFACE ${_cx_target}_${_cx_index})
    math(EXPR _cx_index "${_cx_index} + 1")
  endforeach()
  add_dependencies(${_cx_target} ${_cx_target}_build)
  # `cx check` compiles sources that include its installed headers.
  if(TARGET cx_check_prepare)
    add_dependencies(cx_check_prepare ${_cx_target}_build)
  endif()
  if(name MATCHES "/")
    string(REPLACE "/" "::" _cx_alias "${name}") # a scoped package: acme/zlib is acme::zlib
  else()
    set(_cx_alias "${name}::${name}")
  endif()
  add_library(${_cx_alias} ALIAS ${_cx_target})
endfunction()

)cmake";

// vcpkg ports, installed by cx before configuring (foreign::prepare).
constexpr std::string_view kVcpkgPrelude = R"cmake(# --- vcpkg: the ports cx installed before configuring
if(NOT CX_VCPKG_PREFIX)
  message(FATAL_ERROR "cx: this project has vcpkg dependencies, but CX_VCPKG_PREFIX is not set. Build with cx, "
                      "which installs them first.")
endif()
list(PREPEND CMAKE_PREFIX_PATH "${CX_VCPKG_PREFIX}")
list(APPEND CMAKE_FIND_ROOT_PATH "${CX_VCPKG_PREFIX}")

)cmake";

// Conan's CMakeDeps package files, installed before configuring.
constexpr std::string_view kConanPrelude = R"cmake(# --- Conan: the packages cx installed before configuring
if(NOT CX_CONAN_PREFIX)
  message(FATAL_ERROR "cx: this project has Conan dependencies, but CX_CONAN_PREFIX is not set. Build with cx, "
                      "which installs them first.")
endif()
list(PREPEND CMAKE_PREFIX_PATH "${CX_CONAN_PREFIX}")
list(APPEND CMAKE_FIND_ROOT_PATH "${CX_CONAN_PREFIX}")
# CMakeDeps' config files, not CMake's own Find modules of the same names.
set(CMAKE_FIND_PACKAGE_PREFER_CONFIG ON)

)cmake";

// Xrepo has no CMake package files; cx writes imported targets from `xrepo fetch`.
constexpr std::string_view kXrepoPrelude = R"cmake(# --- xmake: the packages cx installed with xrepo before configuring
if(NOT CX_XREPO_CMAKE)
  message(FATAL_ERROR "cx: this project has xmake dependencies, but CX_XREPO_CMAKE is not set. Build with cx, "
                      "which installs them first.")
endif()
include("${CX_XREPO_CMAKE}")

)cmake";

// The profile's root-only settings, from the cache variables cx passes at configure
// time (see build.cpp). Later options win, so -O<n> here overrides the build type's.
constexpr std::string_view kProfileHelpers =
    R"cmake(# Applies the profile's opt-level, debug info, defines and flags to a root target.
function(cx_profile_settings target)
  if(NOT "${CX_OPT_LEVEL}" STREQUAL "")
    if(MSVC)
      set(_cx_msvc_opt_0 /Od)
      set(_cx_msvc_opt_1 /O1)
      set(_cx_msvc_opt_2 /O2)
      set(_cx_msvc_opt_3 /O2)
      set(_cx_msvc_opt_s /O1)
      set(_cx_msvc_opt_z /O1)
      target_compile_options("${target}" PRIVATE ${_cx_msvc_opt_${CX_OPT_LEVEL}})
    else()
      target_compile_options("${target}" PRIVATE "-O${CX_OPT_LEVEL}")
    endif()
  endif()
  if(CX_DEBUG_INFO STREQUAL "ON")
    target_compile_options("${target}" PRIVATE $<IF:$<BOOL:${MSVC}>,/Zi,-g>)
    if(MSVC)
      target_link_options("${target}" PRIVATE /DEBUG)
    endif()
  elseif(CX_DEBUG_INFO STREQUAL "OFF" AND NOT MSVC)
    # Not for CUDA sources: nvcc doesn't know -g0.
    target_compile_options("${target}" PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:-g0>)
  endif()
  if(CX_PROFILE_DEFINES)
    target_compile_definitions("${target}" PRIVATE ${CX_PROFILE_DEFINES})
  endif()
  if(CX_PROFILE_FLAGS)
    target_compile_options("${target}" PRIVATE ${CX_PROFILE_FLAGS})
  endif()
  foreach(_cx_lang IN ITEMS C CXX)
    foreach(_cx_flag IN LISTS CX_PROFILE_${_cx_lang}_FLAGS)
      string(REPLACE ">" "$<ANGLE-R>" _cx_flag "${_cx_flag}") # would end the generator expression
      target_compile_options("${target}" PRIVATE "$<$<COMPILE_LANGUAGE:${_cx_lang}>:${_cx_flag}>")
    endforeach()
  endforeach()
  if(CX_PROFILE_LINK_FLAGS)
    target_link_options("${target}" PRIVATE ${CX_PROFILE_LINK_FLAGS})
  endif()
  if(CX_COVERAGE STREQUAL "ROOT")
    target_compile_options("${target}" PRIVATE ${_cx_coverage_flags})
  endif()
  # A reproducible build warns about __DATE__ and __TIME__ in the root's code.
  if(CX_REPRODUCIBLE AND NOT MSVC)
    target_compile_options("${target}" PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:-Wdate-time>)
  endif()
  # `cx build --timings=trace`: Clang writes <object>.json next to each object.
  if(CX_TIME_TRACE)
    target_compile_options("${target}" PRIVATE $<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang>:-ftime-trace>
                                               $<$<COMPILE_LANG_AND_ID:C,Clang,AppleClang>:-ftime-trace>)
  endif()
  if(CX_UNITY)
    set_target_properties("${target}" PROPERTIES UNITY_BUILD ON)
    if(CX_UNITY_BATCH_SIZE)
      set_target_properties("${target}" PROPERTIES UNITY_BUILD_BATCH_SIZE "${CX_UNITY_BATCH_SIZE}")
    endif()
  endif()
endfunction()

# Firmware settings of a member's program: the linker script, and with `image` the
# `binary-formats` images objcopy writes next to it (`<program>.bin`, `<program>.hex`).
function(cx_firmware_settings target image)
  if(CX_LINKER_SCRIPT)
    target_link_options("${target}" PRIVATE "-T${CX_LINKER_SCRIPT}")
    set_property(TARGET "${target}" APPEND PROPERTY LINK_DEPENDS "${CX_LINKER_SCRIPT}")
  endif()
  if(NOT image OR NOT CX_BINARY_FORMATS)
    return()
  endif()
  if(NOT CMAKE_OBJCOPY)
    message(FATAL_ERROR "cx: `binary-formats` needs objcopy, which wasn't found next to the compiler.")
  endif()
  foreach(_cx_format IN LISTS CX_BINARY_FORMATS)
    if(_cx_format STREQUAL "bin")
      set(_cx_objcopy_format binary)
    else()
      set(_cx_objcopy_format ihex)
    endif()
    add_custom_command(TARGET "${target}" POST_BUILD
      COMMAND "${CMAKE_OBJCOPY}" -O ${_cx_objcopy_format} "$<TARGET_FILE:${target}>"
              "$<TARGET_FILE_DIR:${target}>/$<TARGET_FILE_BASE_NAME:${target}>.${_cx_format}"
      VERBATIM)
  endforeach()
endfunction()

)cmake";

/// Sanitizers and LTO apply to every package, including plain CMake ones, so they are
/// set as directory-wide defaults before anything is added. `check_lang` is the
/// language used to test the compiler ("CXX" or "C").
std::string profile_globals(std::string_view check_lang) {
    std::string out = R"cmake(# --- toolchain: `toolchain.min-version`
if(CX_MIN_COMPILER_VERSION)
  if(CMAKE_CXX_COMPILER_LOADED)
    set(_cx_compiler "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} (${CMAKE_CXX_COMPILER})")
    set(_cx_compiler_version "${CMAKE_CXX_COMPILER_VERSION}")
  else()
    set(_cx_compiler "${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION} (${CMAKE_C_COMPILER})")
    set(_cx_compiler_version "${CMAKE_C_COMPILER_VERSION}")
  endif()
  if(_cx_compiler_version VERSION_LESS CX_MIN_COMPILER_VERSION)
    message(FATAL_ERROR "cx: the compiler is ${_cx_compiler}, but `toolchain.min-version` asks for "
                        "${CX_MIN_COMPILER_VERSION} or newer. Choose another one with `toolchain.cxx` "
                        "(or `toolchain.cc`), or with the CXX/CC environment variables.")
  endif()
endif()

# --- firmware: freestanding code for every package (`[target.<...>.build] freestanding`); the
# programs' start-up code comes from the package or its board support package, not the C runtime.
# Position-independent code would need a global offset table, which most linker scripts for boards
# don't copy to RAM.
set(_cx_pic ON)
if(CX_FREESTANDING)
  set(_cx_pic OFF)
  if(MSVC)
    message(FATAL_ERROR "cx: `freestanding = true` needs GCC or Clang.")
  endif()
  add_compile_options(-ffreestanding "$<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>"
                      "$<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>")
  add_link_options("$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:-nostartfiles>")
endif()

# --- toolchain: static executables (`[target.<triple>] static`, the default for musl targets)
if(CX_STATIC)
  add_link_options("$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:-static>")
endif()

# --- profile: sanitizers and LTO apply to every package
message(VERBOSE "cx: profile '${CX_PROFILE}'")
if(CX_SANITIZE)
  if(MSVC)
    set(_cx_sanitize_flags "")
    foreach(_cx_sanitizer IN LISTS CX_SANITIZE)
      if(NOT _cx_sanitizer STREQUAL "address")
        message(FATAL_ERROR "cx: profile '${CX_PROFILE}' enables the '${_cx_sanitizer}' sanitizer, "
                            "which MSVC does not support (only 'address').")
      endif()
      list(APPEND _cx_sanitize_flags /fsanitize=address)
    endforeach()
  else()
    list(JOIN CX_SANITIZE "," _cx_sanitizers)
    set(_cx_sanitize_flags "-fsanitize=${_cx_sanitizers}" -fno-omit-frame-pointer)
  endif()
)cmake";
    out += std::format("  include(Check{}SourceCompiles)\n", check_lang == "C" ? "C" : "CXX");
    out += R"cmake(  set(CMAKE_REQUIRED_FLAGS "${_cx_sanitize_flags}")
  string(REPLACE ";" " " CMAKE_REQUIRED_FLAGS "${CMAKE_REQUIRED_FLAGS}")
  set(CMAKE_REQUIRED_LINK_OPTIONS ${_cx_sanitize_flags})
  # The result is cached per flag set, so changing the sanitizers checks again.
  string(MAKE_C_IDENTIFIER "CX_SANITIZE_OK_${CX_SANITIZE}" _cx_sanitize_check)
)cmake";
    out += std::format("  check_{}_source_compiles(\"int main(void) {{ return 0; }}\" ${{_cx_sanitize_check}})\n",
                       check_lang == "C" ? "c" : "cxx");
    out += R"cmake(  unset(CMAKE_REQUIRED_FLAGS)
  unset(CMAKE_REQUIRED_LINK_OPTIONS)
  if(NOT ${_cx_sanitize_check})
    message(FATAL_ERROR "cx: the compiler (${CMAKE_CXX_COMPILER_ID}${CMAKE_C_COMPILER_ID}) cannot build with "
                        "${_cx_sanitize_flags}, which profile '${CX_PROFILE}' enables. Install the sanitizer "
                        "runtime, or change `sanitizers` in [profile.${CX_PROFILE}].")
  endif()
  add_compile_options(${_cx_sanitize_flags})
  add_link_options(${_cx_sanitize_flags})
endif()
if(CX_LTO)
  include(CheckIPOSupported)
  check_ipo_supported(RESULT _cx_ipo OUTPUT _cx_ipo_output)
  if(NOT _cx_ipo)
    message(FATAL_ERROR "cx: profile '${CX_PROFILE}' sets `lto = true`, but this compiler does not support "
                        "it: ${_cx_ipo_output}")
  endif()
  set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
endif()
if(CMAKE_CXX_COMPILER_LOADED)
  set(_cx_compiler_id "${CMAKE_CXX_COMPILER_ID}")
  set(_cx_compiler_path "${CMAKE_CXX_COMPILER}")
  set(_cx_compiler_version "${CMAKE_CXX_COMPILER_VERSION}")
else()
  set(_cx_compiler_id "${CMAKE_C_COMPILER_ID}")
  set(_cx_compiler_path "${CMAKE_C_COMPILER}")
  set(_cx_compiler_version "${CMAKE_C_COMPILER_VERSION}")
endif()
# --- profile: coverage. ROOT instruments the root's (members') targets in
# cx_profile_settings(), ALL every package; every program links the runtime.
if(CX_COVERAGE)
  if(MSVC)
    message(FATAL_ERROR "cx: coverage needs Clang or GCC; MSVC isn't supported. Choose one with `[toolchain]` "
                        "or CC/CXX.")
  elseif(_cx_compiler_id MATCHES "Clang")
    set(_cx_coverage_backend llvm)
    set(_cx_coverage_flags -fprofile-instr-generate -fcoverage-mapping)
    add_link_options(-fprofile-instr-generate)
  elseif(_cx_compiler_id STREQUAL "GNU")
    set(_cx_coverage_backend gcc)
    set(_cx_coverage_flags --coverage)
    add_link_options(--coverage)
  else()
    message(FATAL_ERROR "cx: coverage needs Clang or GCC, not ${_cx_compiler_id}. Choose one with `[toolchain]` "
                        "or CC/CXX.")
  endif()
  if(CX_COVERAGE STREQUAL "ALL")
    add_compile_options(${_cx_coverage_flags})
  endif()
  # How cx reads the results: the back end and the compiler its tools must match.
  file(WRITE "${CMAKE_BINARY_DIR}/cx-coverage.txt"
    "backend=${_cx_coverage_backend}\ncompiler=${_cx_compiler_path}\nversion=${_cx_compiler_version}\n")
endif()
# --- profile: fuzzing. Every package is instrumented for libFuzzer; only the
# fuzz targets link its main().
if(CX_FUZZ)
  if(NOT _cx_compiler_id MATCHES "Clang" OR MSVC)
    message(FATAL_ERROR "cx: fuzz targets need Clang's libFuzzer, but the compiler is ${_cx_compiler_id}. "
                        "Use Clang: `[toolchain] compiler = \"clang@22\"` or `cxx = \"clang++\"` in cx.toml, "
                        "or CC=clang CXX=clang++.")
  endif()
  add_compile_options(-fsanitize=fuzzer-no-link)
endif()
# --- MSVC: no incremental linking (CMake's debug default). It goes by timestamps, so after two
# quick builds a relinked program could keep a library's old code.
if(MSVC)
  add_link_options(LINKER:/INCREMENTAL:NO)
endif()
# --- profile: reproducible output. Every package: a dependency's objects embed
# paths too. cx passes the path maps (the project to ".", its cache to "/cx") and runs the
# build with SOURCE_DATE_EPOCH set.
if(CX_REPRODUCIBLE)
  set(CMAKE_BUILD_RPATH_USE_ORIGIN ON)
  if(MSVC)
    add_compile_options(/Brepro)
    if(NOT _cx_compiler_id MATCHES "Clang") # cl ignores /pathmap without it
      add_compile_options(/experimental:deterministic)
    endif()
    foreach(_cx_map IN LISTS CX_PREFIX_MAPS)
      if(_cx_compiler_id MATCHES "Clang") # clang-cl has no /pathmap
        add_compile_options("/clang:-ffile-prefix-map=${_cx_map}")
      else()
        # cl compares text: sources are passed with `/`, but it writes `\` itself.
        string(FIND "${_cx_map}" "=" _cx_eq REVERSE)
        string(SUBSTRING "${_cx_map}" 0 ${_cx_eq} _cx_from)
        string(SUBSTRING "${_cx_map}" ${_cx_eq} -1 _cx_to)
        string(REPLACE "/" "\\" _cx_from "${_cx_from}")
        add_compile_options("/pathmap:${_cx_map}" "/pathmap:${_cx_from}${_cx_to}")
      endif()
    endforeach()
    add_link_options(/Brepro)
    string(APPEND CMAKE_STATIC_LINKER_FLAGS " /Brepro")
  else()
    foreach(_cx_map IN LISTS CX_PREFIX_MAPS)
      add_compile_options("-ffile-prefix-map=${_cx_map}")
    endforeach()
    if(_cx_compiler_id STREQUAL "GNU")
      # GCC derives some symbol names from a random seed; make it the object's (relative) path.
      foreach(_cx_lang IN ITEMS C CXX)
        string(REPLACE "<FLAGS>" "<FLAGS> -frandom-seed=<OBJECT>" CMAKE_${_cx_lang}_COMPILE_OBJECT
               "${CMAKE_${_cx_lang}_COMPILE_OBJECT}")
      endforeach()
    endif()
    if(NOT APPLE)
      # Archives without timestamps, owners or modes, and build ids from the contents.
      foreach(_cx_lang IN ITEMS C CXX)
        set(CMAKE_${_cx_lang}_ARCHIVE_CREATE "<CMAKE_AR> qcD <TARGET> <LINK_FLAGS> <OBJECTS>")
        set(CMAKE_${_cx_lang}_ARCHIVE_APPEND "<CMAKE_AR> qD <TARGET> <LINK_FLAGS> <OBJECTS>")
      endforeach()
      add_link_options(LINKER:--build-id=sha1)
    endif()
  endif()
endif()

)cmake";
    return out;
}

// The toolchain part of artifact cache keys: everything that changes compiled code
// but isn't known before CMake configures. Multi-config generators have no single
// build type, so they never use the cache; neither does `cx install --lib`, which
// installs every library it bundles (imported targets can't be installed).
constexpr std::string_view kArtifactPrelude = R"cmake(# --- the artifact cache (build.artifact-cache)
set(_cx_use_artifacts OFF)
if(CX_ARTIFACT_CACHE AND NOT CMAKE_CONFIGURATION_TYPES AND NOT CX_INSTALL_LIB)
  set(_cx_use_artifacts ON)
  string(TOUPPER "${CMAKE_BUILD_TYPE}" _cx_build_type)
  set(_cx_toolchain_file_hash "")
  if(CMAKE_TOOLCHAIN_FILE AND EXISTS "${CMAKE_TOOLCHAIN_FILE}")
    file(SHA256 "${CMAKE_TOOLCHAIN_FILE}" _cx_toolchain_file_hash)
  endif()
  # CMake only sets CMAKE_CXX_STANDARD_LIBRARY while detecting the compiler (the first
  # configure), so keep the first value; otherwise every later configure changed the key.
  if(NOT DEFINED CACHE{_CX_CXX_STANDARD_LIBRARY})
    set(_CX_CXX_STANDARD_LIBRARY "${CMAKE_CXX_STANDARD_LIBRARY}" CACHE INTERNAL "")
  endif()
  set(_cx_toolchain_parts
    "${CMAKE_CXX_COMPILER_ID}" "${CMAKE_CXX_COMPILER_VERSION}" "${CMAKE_CXX_COMPILER}"
    "${CMAKE_C_COMPILER_ID}" "${CMAKE_C_COMPILER_VERSION}" "${CMAKE_C_COMPILER}"
    "${CMAKE_BUILD_TYPE}" "${CMAKE_CXX_FLAGS}" "${CMAKE_CXX_FLAGS_${_cx_build_type}}"
    "${CMAKE_C_FLAGS}" "${CMAKE_C_FLAGS_${_cx_build_type}}" "${CX_SANITIZE}" "${CX_LTO}" "${CX_COVERAGE}" "${CX_FUZZ}"
    "${CMAKE_SYSROOT}" "${_cx_toolchain_file_hash}" "${CMAKE_SYSTEM_NAME}" "${CMAKE_SYSTEM_PROCESSOR}"
    "${_CX_CXX_STANDARD_LIBRARY}" "${CMAKE_CXX_COMPILER_TARGET}" "${CMAKE_C_COMPILER_TARGET}"
    "${CMAKE_CXX_LIBRARY_ARCHITECTURE}" "${CX_FREESTANDING}")
  list(JOIN _cx_toolchain_parts "|" _cx_toolchain_identity)
endif()
# The artifact directories of this build, for cx's remote artifact store.
set(_cx_artifact_dirs "")

)cmake";

// `import std`: cx finds the standard library's module sources before configuring
// (std_module.hpp), so CMake's experimental support is never needed. With Clang the
// module comes prebuilt from `<cache>/std-modules/`; otherwise CMake builds it here from
// the sources cx found, as an ordinary module library.
constexpr std::string_view kStdModule = R"cmake(# --- import std: the standard library module cx prepared
if(CX_STD_MODULE STREQUAL "mapper")
  # GCC takes one module mapper, and CMake's knows only this build's modules: cx answers from that
  # file and adds the prebuilt ones.
  set(_cx_map_flag "-fmodule-mapper=<MODULE_MAP_FILE>")
  string(FIND "${CMAKE_CXX_MODULE_MAP_FLAG}" "${_cx_map_flag}" _cx_at)
  if(_cx_at EQUAL -1)
    set(CX_STD_MODULE "sources")
  else()
    list(JOIN CX_STD_BMIS " " _cx_bmis)
    string(REPLACE "${_cx_map_flag}" "\"-fmodule-mapper=|${CX_STD_MAPPER} __gcc-mapper <MODULE_MAP_FILE> ${_cx_bmis}\""
           CMAKE_CXX_MODULE_MAP_FLAG "${CMAKE_CXX_MODULE_MAP_FLAG}")
    add_library(cx_std INTERFACE IMPORTED GLOBAL)
    set_property(TARGET cx_std PROPERTY INTERFACE_LINK_LIBRARIES ${CX_STD_OBJECTS})
    set_property(TARGET cx_std PROPERTY INTERFACE_COMPILE_FEATURES "cxx_std_${CX_STD_STANDARD}")
  endif()
endif()
if(CX_STD_MODULE STREQUAL "mapper")
  # Done above.
elseif(CX_STD_MODULE STREQUAL "cached")
  add_library(cx_std INTERFACE IMPORTED GLOBAL)
  foreach(_cx_bmi IN LISTS CX_STD_BMIS)
    set_property(TARGET cx_std APPEND PROPERTY INTERFACE_COMPILE_OPTIONS "-fmodule-file=${_cx_bmi}")
  endforeach()
  set_property(TARGET cx_std PROPERTY INTERFACE_LINK_LIBRARIES ${CX_STD_OBJECTS})
  set_property(TARGET cx_std PROPERTY INTERFACE_COMPILE_FEATURES "cxx_std_${CX_STD_STANDARD}")
elseif(CX_STD_MODULE STREQUAL "sources")
  add_library(cx_std STATIC EXCLUDE_FROM_ALL)
  target_sources(cx_std PUBLIC FILE_SET cx_std_modules TYPE CXX_MODULES BASE_DIRS ${CX_STD_BASE_DIRS}
                 FILES ${CX_STD_SOURCES})
  if(CX_STD_INCLUDE_DIRS)
    target_include_directories(cx_std SYSTEM PRIVATE ${CX_STD_INCLUDE_DIRS})
  endif()
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(cx_std PRIVATE -Wno-reserved-module-identifier -Wno-include-angled-in-module-purview)
  endif()
  set_target_properties(cx_std PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_compile_features(cx_std PUBLIC "cxx_std_${CX_STD_STANDARD}")
  add_dependencies(cx_check_prepare cx_std)
else()
  message(FATAL_ERROR "cx: this project uses `import std`, whose module cx prepares before configuring; build "
                      "it with cx (CX_STD_MODULE is not set).")
endif()

)cmake";

class Generator {
public:
    Generator(const Resolution& resolution, std::map<std::string, PackageLayout> layouts, bool host = false,
              bool provider = false, bool external = false)
        : res_(resolution), layouts_(std::move(layouts)),
          members_(host || provider || external                ? std::vector<std::string>{}
                   : resolution.root.is_workspace_resolution() ? resolution.root.workspace_members
                                                               : std::vector<std::string>{resolution.root.name}),
          host_(host), provider_(provider), external_(external) {
        // Build-dependencies, and in host mode everything they need.
        for (const auto& name : build_tools(res_)) {
            tools_.insert(name);
        }
        std::vector<std::string> todo{tools_.begin(), tools_.end()};
        while (!todo.empty()) {
            const auto name = todo.back();
            todo.pop_back();
            if (!host_closure_.insert(name).second) {
                continue;
            }
            if (const auto* pkg = res_.find(name)) {
                todo.insert(todo.end(), pkg->dependencies.begin(), pkg->dependencies.end());
                todo.insert(todo.end(), pkg->build_dependencies.begin(), pkg->build_dependencies.end());
            }
        }
    }

    Result<std::string> run() {
        // The decisions both backends share (build_model.hpp); members are warned once, here.
        auto planned = build_model::plan(
            res_, layouts_,
            {.members = host_ || provider_ || external_ ? std::optional{std::vector<std::string>{}} : std::nullopt,
             .warn = !host_ && !provider_ && !external_});
        if (!planned) {
            return forward_error(planned);
        }
        plan_ = std::move(*planned);
        identities_ = plan_.identities;
        // A workspace's synthetic root has no sources; its members decide the languages.
        const bool workspace = res_.root.is_workspace_resolution();
        bool use_c = false;
        bool use_cxx = false;
        if (!workspace && !host_ && !provider_) {
            const auto& root_layout = layout_of(res_.root.name);
            use_c = res_.root.language == Language::C || root_layout.uses_c;
            use_cxx = res_.root.language == Language::Cxx || root_layout.uses_cxx;
        }
        if (auto unique = check_output_names(); !unique) {
            return forward_error(unique);
        }
        for (const auto& pkg : res_.packages) {
            if (pkg.kind == ResolvedPackage::Kind::Native) {
                const auto& layout = layout_of(pkg.name);
                use_c = use_c || pkg.manifest->language == Language::C || layout.uses_c;
                use_cxx = use_cxx || pkg.manifest->language == Language::Cxx || layout.uses_cxx;
            }
            // configure and SCons projects get the C compiler CMake finds (most are C).
            use_c = use_c || pkg.is_foreign_build();
        }
        // CUDA's host compiler (and Clang compiling CUDA) is the C++ compiler.
        find_gpu_packages();
        use_cxx = use_cxx || !cuda_packages_.empty() || !hip_packages_.empty();

        line("# Generated by cx from {}. Do not edit: changes are overwritten on every build.",
             res_.root.manifest_path().generic_string());
        // Modules need CMake 3.28 (and `import std` 3.30); everything else keeps 3.25.
        const bool modules = std::ranges::any_of(layouts_, [](const auto& entry) {
            return !entry.second.module_units.empty();
        });
        const bool import_std = res_.root.import_std ||
                                std::ranges::any_of(res_.packages, [](const ResolvedPackage& p) {
                                    return p.manifest && p.manifest->import_std;
                                });
        // cx prepares the standard library module itself, so `import std` needs only what modules need.
        line("cmake_minimum_required(VERSION {})", modules || import_std ? "3.28" : "3.25");
        // Added to the user's project, whose `<project>_SOURCE_DIR` (a cache entry) must stay its own.
        line("project({} VERSION {} LANGUAGES{}{})", provider_ ? q("cx_dependencies") : q(res_.root.name),
             cmake_version(res_.root.version), use_c || (provider_ && !use_cxx) ? " C" : "", use_cxx ? " CXX" : "");
        line("");
        if (modules || import_std) {
            line("# C++20 modules need a generator that understands them.");
            line("if(NOT CMAKE_GENERATOR MATCHES \"Ninja|Visual Studio\")");
            line("  message(FATAL_ERROR \"cx: this project uses C++20 modules, which need the Ninja generator (or \"");
            line("    \"Visual Studio), but the build directory uses '${{CMAKE_GENERATOR}}'. Install Ninja (cx uses it \"");
            line("    \"when it is in PATH), then run `cx clean`.\")");
            line("endif()");
            // With Ninja, CMake asks the compiler which modules each source imports. Where it can't,
            // CMake's error (or a "...-NOTFOUND: not found" from the build) doesn't say what to do.
            line("if(CMAKE_GENERATOR MATCHES \"Ninja\")");
            line("  if(CMAKE_CXX_COMPILER_ID STREQUAL \"Clang\" AND CMAKE_CXX_SCANDEP_SOURCE AND "
                 "NOT CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS)");
            line("    message(FATAL_ERROR \"cx: this project uses C++20 modules, which Clang builds with \"");
            line("      \"`clang-scan-deps`, but there is none for ${{CMAKE_CXX_COMPILER}}. Install it (on Debian and \"");
            line("      \"Ubuntu: the clang-tools-<version> package), then run `cx clean`.\")");
            line("  elseif(NOT CMAKE_CXX_SCANDEP_SOURCE)");
            line("    message(FATAL_ERROR \"cx: this project uses C++20 modules, which CMake can't build with \"");
            line("      \"${{CMAKE_CXX_COMPILER_ID}} ${{CMAKE_CXX_COMPILER_VERSION}}: it needs GCC 14 or newer, Clang 16 or \"");
            line("      \"newer, or MSVC 19.34 or newer (not AppleClang). Set CXX to one of them.\")");
            line("  endif()");
            line("endif()");
        }
        line("set(CMAKE_EXPORT_COMPILE_COMMANDS ON)");
        line("set(CMAKE_CXX_EXTENSIONS OFF)");
        line("set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)");
        line("set(BUILD_TESTING OFF)");
        line("if(NOT DEFINED CX_OUTPUT_DIR)");
        line("  set(CX_OUTPUT_DIR \"${{CMAKE_BINARY_DIR}}\")");
        line("endif()");
        line("enable_testing()");
        line("include(GenerateExportHeader)");
        line("# Executables find shared libraries of their package next to themselves.");
        line("if(APPLE)");
        line("  set(CX_ORIGIN \"@loader_path\")");
        line("else()");
        line("  set(CX_ORIGIN \"$ORIGIN\")");
        line("endif()");
        line("add_custom_target({})", kTestsTarget);
        line("add_custom_target({})", kExamplesTarget);
        line("add_custom_target({})", kBenchesTarget);
        line("add_custom_target({})", kFuzzTarget);
        line("add_custom_target({})", kCheckTarget);
        line("");
        out_ += kHelpers;
        out_ += kProfileHelpers;
        out_ += profile_globals(use_cxx ? "CXX" : "C");
        out_ += kArtifactPrelude;
        const auto emitted_here = [&](const ResolvedPackage& pkg) {
            if (external_) {
                return pkg.kind != ResolvedPackage::Kind::Native;
            }
            return !host_ || host_closure_.contains(pkg.name);
        };
        if (std::ranges::any_of(res_.packages, [&](const ResolvedPackage& p) {
                return emitted_here(p) && p.is_foreign_build();
            })) {
            out_ += kForeignHelpers;
        }
        if (std::ranges::any_of(res_.packages, [&](const ResolvedPackage& p) {
                return emitted_here(p) && p.kind == ResolvedPackage::Kind::Vcpkg;
            })) {
            out_ += kVcpkgPrelude;
        }
        if (std::ranges::any_of(res_.packages, [&](const ResolvedPackage& p) {
                return emitted_here(p) && p.kind == ResolvedPackage::Kind::Conan;
            })) {
            out_ += kConanPrelude;
        }
        if (std::ranges::any_of(res_.packages, [&](const ResolvedPackage& p) {
                return emitted_here(p) && p.kind == ResolvedPackage::Kind::Xmake;
            })) {
            out_ += kXrepoPrelude;
        }
        if (!host_ && uses_test_cases()) {
            out_ += kTestCaseHelpersHead;
            out_ += kTestCaseScript;
            out_ += kTestCaseHelpersTail;
        }
        if (import_std) {
            out_ += kStdModule;
        }
        emit_gpu_prelude();

        for (const auto& pkg : res_.packages) {
            if (!emitted_here(pkg)) {
                continue;
            }
            if (auto emitted = emit_package(pkg); !emitted) {
                return forward_error(emitted);
            }
        }
        if (external_) {
            emit_probes(use_c, use_cxx);
            return std::move(out_);
        }
        if (host_ || provider_) {
            return std::move(out_); // only the tools or the dependencies: no root, no artifact store bookkeeping
        }
        line("if(_cx_use_artifacts)");
        line("  list(JOIN _cx_artifact_dirs \"\\n\" _cx_artifact_lines)");
        line("  file(CONFIGURE OUTPUT \"${{CMAKE_BINARY_DIR}}/cx-artifacts.txt\" CONTENT \"${{_cx_artifact_lines}}\\n\")");
        line("endif()");
        if (workspace) {
            // Tests, examples and benches last: they may link any package's dev-dependencies.
            for (const auto& pkg : res_.packages) {
                if (!is_member(pkg.name)) {
                    continue;
                }
                std::vector<std::string> dev;
                for (const auto& d : pkg.manifest->dev_dependencies) {
                    if (res_.find(d.name) != nullptr) {
                        dev.push_back(d.name);
                    }
                }
                if (auto emitted = emit_extras(pkg.name, *pkg.manifest, pkg.dependencies, dev, pkg.features);
                    !emitted) {
                    return forward_error(emitted);
                }
            }
            for (const auto& pkg : res_.packages) {
                if (is_member(pkg.name)) {
                    emit_install(pkg.name, *pkg.manifest, pkg.dependencies, pkg.features);
                }
            }
            return emit_resources().transform([&] { return std::move(out_); });
        }
        return emit_native(res_.root.name, res_.root, res_.root_dependencies, res_.root_features, true)
            .and_then([&] {
                return emit_extras(res_.root.name, res_.root, res_.root_dependencies, res_.root_dev_dependencies,
                                   res_.root_features);
            })
            .and_then([&] {
                emit_install(res_.root.name, res_.root, res_.root_dependencies, res_.root_features);
                return emit_resources();
            })
            .transform([&] { return std::move(out_); });
    }

private:
    const Resolution& res_;
    std::map<std::string, PackageLayout> layouts_; // keyed by package name, the root included
    std::vector<std::string> members_;             // packages built like the root (warnings, binaries, tests)
    /// Artifact cache identities: set for compiled cx dependencies whose whole
    /// dependency graph comes from registries or git (see compute_identities()).
    std::map<std::string, std::optional<std::string>> identities_;
    build_model::Plan plan_;
    std::string out_;
    bool host_ = false;
    /** The dependencies of a `build = "cmake"` package, for `cx cmake-provider`. */
    bool provider_ = false;
    /** The dependencies a Ninja-backend build gets from CMake, with a probe each (cmake_external.hpp). */
    bool external_ = false;
    /** find_package(PkgConfig) was emitted already. */
    bool pkg_config_found_ = false;
    std::set<std::string> tools_;        // build-dependencies, whose binaries generators run
    std::set<std::string> host_closure_; // the tools and everything they need
    std::set<std::string> bin_vars_;     // `{bin:...}` variables already defined
    /** The emitted packages with CUDA (HIP) sources that are built, for enabling the language. */
    std::vector<std::string> cuda_packages_;
    std::vector<std::string> hip_packages_;
    /** The emitted packages compiled as SYCL code (`[build.sycl]`, with its features on). */
    std::set<std::string> sycl_packages_;
    /** `[[resource]]` files with install rules already, as (package, destination). */
    std::set<std::pair<std::string, std::string>> installed_resources_;

    [[nodiscard]] bool is_member(std::string_view name) const { return std::ranges::contains(members_, name); }

    /** The packages whose CUDA or HIP sources this build compiles (after the features dropped some). */
    void find_gpu_packages() {
        const auto add_sycl = [&](const std::string& name, const Manifest& m,
                                  const std::vector<std::string>& features) {
            if ((host_ && !host_closure_.contains(name)) || !m.build.sycl) {
                return;
            }
            if (std::ranges::all_of(m.build.sycl->required_features,
                                    [&](const std::string& f) { return std::ranges::contains(features, f); })) {
                sycl_packages_.insert(name);
            }
        };
        if (!res_.root.is_workspace_resolution() && !host_ && !provider_) {
            add_sycl(res_.root.name, res_.root, res_.root_features);
        }
        for (const auto& pkg : res_.packages) {
            if (pkg.kind == ResolvedPackage::Kind::Native && pkg.manifest) {
                add_sycl(pkg.name, *pkg.manifest, pkg.features);
            }
        }
        for (const auto& [name, layout] : layouts_) {
            if (host_ && !host_closure_.contains(name)) {
                continue;
            }
            if (layout.uses_cuda) {
                cuda_packages_.push_back(name);
            }
            if (layout.uses_hip) {
                hip_packages_.push_back(name);
            }
        }
    }

    /** "`a`" or "`a`, `b`": package names for the generated messages. */
    static std::string name_list(const std::vector<std::string>& names) {
        std::string out;
        for (const auto& name : names) {
            out += (out.empty() ? "`" : ", `") + name + "`";
        }
        return out;
    }

    /**
     * Enables CUDA and HIP when a package has such sources: the root's architectures and
     * CUDA compiler, nvcc's host compiler (the C++ compiler, so it follows [toolchain]), a
     * clear error without a toolkit, and the runtime libraries' packages.
     */
    void emit_gpu_prelude() {
        if (!sycl_packages_.empty()) {
            // Linked too: a clang++ may compile -fsycl but lack the device linker (spirv-link).
            line("# --- SYCL ([build.sycl]): the C++ compiler must compile and link with -fsycl");
            line("include(CheckCXXSourceCompiles)");
            line("set(CMAKE_REQUIRED_FLAGS \"{}\")", sycl_flags());
            line("set(CMAKE_REQUIRED_LINK_OPTIONS {})", sycl_flags());
            line("check_cxx_source_compiles(\"int main() {{ return 0; }}\" CX_CXX_BUILDS_SYCL)");
            line("unset(CMAKE_REQUIRED_FLAGS)");
            line("unset(CMAKE_REQUIRED_LINK_OPTIONS)");
            line("if(NOT CX_CXX_BUILDS_SYCL)");
            line("  message(FATAL_ERROR \"cx: {} {} SYCL code ([build.sycl]), but the C++ compiler \"",
                 name_list({sycl_packages_.begin(), sycl_packages_.end()}), sycl_packages_.size() == 1 ? "is" : "are");
            line("    \"${{CMAKE_CXX_COMPILER}} doesn't accept -fsycl (a test program didn't compile and link with "
                 "it). \"");
            line("    \"Use a SYCL compiler: Intel's icpx (CXX=icpx, \"");
            line("    \"from oneAPI's setvars.sh) or a SYCL-enabled clang++.\")");
            line("endif()");
            line("");
        }
        if (cuda_packages_.empty() && hip_packages_.empty()) {
            return;
        }
        line("# --- GPU languages (the root's [build.cuda] and [build.hip])");
        line("include(CheckLanguage)");
        line("set(_cx_gpu_identity \"\")");
        if (!cuda_packages_.empty()) {
            const auto& cuda = res_.root.build.cuda;
            if (cuda && !cuda->architectures.empty()) {
                line("set(CMAKE_CUDA_ARCHITECTURES {})", join_list(cuda->architectures));
            }
            line("set(CMAKE_CUDA_EXTENSIONS OFF)");
            if (cuda && cuda->compiler == "clang") {
                line("if(NOT CMAKE_CXX_COMPILER_ID MATCHES \"Clang\")");
                line("  message(FATAL_ERROR \"cx: `build.cuda.compiler = \\\"clang\\\"` compiles CUDA with the C++ \"");
                line("    \"compiler, but that is ${{CMAKE_CXX_COMPILER_ID}} (${{CMAKE_CXX_COMPILER}}). Use Clang (CXX "
                     "or \"");
                line("    \"`toolchain.compiler`), or remove `compiler` to use nvcc.\")");
                line("endif()");
                line("set(CMAKE_CUDA_COMPILER \"${{CMAKE_CXX_COMPILER}}\")");
            } else {
                line("if(NOT DEFINED CMAKE_CUDA_HOST_COMPILER AND NOT DEFINED ENV{{CUDAHOSTCXX}})");
                line("  set(CMAKE_CUDA_HOST_COMPILER \"${{CMAKE_CXX_COMPILER}}\")");
                line("endif()");
                // A toolkit installed since the last configure is found without `cx clean`.
                line("if(NOT CMAKE_CUDA_COMPILER)");
                line("  unset(CMAKE_CUDA_COMPILER CACHE)");
                line("endif()");
                line("check_language(CUDA)");
                line("if(NOT CMAKE_CUDA_COMPILER)");
                line("  message(FATAL_ERROR \"cx: {} {} CUDA sources (.cu), but no CUDA compiler was found. Install \"",
                     name_list(cuda_packages_), cuda_packages_.size() == 1 ? "has" : "have");
                line("    \"the CUDA toolkit and put its nvcc in PATH, or set the CUDACXX environment variable to it "
                     "\"");
                line("    \"(e.g. /usr/local/cuda/bin/nvcc); CUDAToolkit_ROOT points find_package(CUDAToolkit) at \"");
                line("    \"another toolkit.\")");
                line("endif()");
            }
            line("enable_language(CUDA)");
            line("find_package(CUDAToolkit REQUIRED)");
            // What compiled GPU code depends on besides cx's identity, for the artifact cache's
            // keys: the compiler, the toolkit, and the architectures as CMake resolved them.
            line("string(APPEND _cx_gpu_identity \"cuda ${{CMAKE_CUDA_COMPILER_ID}} ${{CMAKE_CUDA_COMPILER_VERSION}} "
                 "${{CUDAToolkit_VERSION}} ${{CMAKE_CUDA_ARCHITECTURES}}|\")");
        }
        if (!hip_packages_.empty()) {
            const auto& hip = res_.root.build.hip;
            if (hip && !hip->architectures.empty()) {
                line("set(CMAKE_HIP_ARCHITECTURES {})", join_list(hip->architectures));
            }
            line("set(CMAKE_HIP_EXTENSIONS OFF)");
            line("if(DEFINED ENV{{ROCM_PATH}})");
            line("  list(APPEND CMAKE_PREFIX_PATH \"$ENV{{ROCM_PATH}}\")");
            line("else()");
            line("  list(APPEND CMAKE_PREFIX_PATH /opt/rocm)");
            line("endif()");
            line("if(NOT CMAKE_HIP_COMPILER)");
            line("  unset(CMAKE_HIP_COMPILER CACHE)");
            line("endif()");
            line("check_language(HIP)");
            line("if(NOT CMAKE_HIP_COMPILER)");
            line("  message(FATAL_ERROR \"cx: {} {} HIP sources (.hip), but no HIP compiler was found. Install ROCm \"",
                 name_list(hip_packages_), hip_packages_.size() == 1 ? "has" : "have");
            line(
                "    \"and set the ROCM_PATH environment variable to it (default: /opt/rocm), or set HIPCXX to its \"");
            line("    \"clang++.\")");
            line("endif()");
            line("enable_language(HIP)");
            line("find_package(hip REQUIRED CONFIG)");
            line("string(APPEND _cx_gpu_identity \"hip ${{CMAKE_HIP_COMPILER_ID}} ${{CMAKE_HIP_COMPILER_VERSION}} "
                 "${{hip_VERSION}} ${{CMAKE_HIP_ARCHITECTURES}}|\")");
        }
        line("");
    }

    /** Unquoted CMake arguments: architecture names are letters, digits and `-` (checked in manifest.cpp). */
    static std::string join_list(const std::vector<std::string>& items) {
        std::string out;
        for (const auto& item : items) {
            out += (out.empty() ? "" : " ") + item;
        }
        return out;
    }

    /** The GPU languages among `sources`. */
    static std::set<GpuLanguage> gpu_languages_of(const std::vector<std::filesystem::path>& sources) {
        std::set<GpuLanguage> out;
        for (const auto& source : sources) {
            if (const auto language = gpu_language(source)) {
                out.insert(*language);
            }
        }
        return out;
    }

    /**
     * A target's GPU settings: the standard (the package's `[build.cuda]`/`[build.hip]`,
     * else `package.standard`; CUDA at most 20, the newest nvcc knows), separable
     * compilation, and the runtime library, linked `scope` (PUBLIC for libraries).
     */
    void emit_gpu_target(const std::string& target, const Manifest& m, const std::set<GpuLanguage>& languages,
                         std::string_view scope) {
        emit_gpu_compile(target, m, languages);
        emit_gpu_runtime(target, languages, scope);
    }

    /** How a target's GPU sources are compiled: the standard and separable compilation. */
    void emit_gpu_compile(const std::string& target, const Manifest& m, const std::set<GpuLanguage>& languages) {
        const int package_standard = m.language == Language::Cxx ? m.standard : 17;
        if (languages.contains(GpuLanguage::Cuda)) {
            const auto& cuda = m.build.cuda;
            const int standard = cuda && cuda->standard ? *cuda->standard : std::min(package_standard, 20);
            line("target_compile_features({} PRIVATE cuda_std_{})", target, standard);
            if (cuda && cuda->separable_compilation) {
                // Device code is linked into the library itself, so an archive from the
                // artifact cache needs no device link step either.
                line("set_target_properties({} PROPERTIES CUDA_SEPARABLE_COMPILATION ON CUDA_RESOLVE_DEVICE_SYMBOLS "
                     "ON)",
                     target);
            }
        }
        if (languages.contains(GpuLanguage::Hip)) {
            const auto& hip = m.build.hip;
            line("target_compile_features({} PRIVATE hip_std_{})", target,
                 hip && hip->standard ? *hip->standard : package_standard);
        }
    }

    /**
     * `-fsycl` (and the root's `-fsycl-targets`) for a SYCL package's target, compiling and
     * linking: PUBLIC (INTERFACE) on libraries, since code that includes their headers is SYCL
     * code too, and the program's link must create the device images.
     */
    /// `-fsycl`, plus the root's `-fsycl-targets`, space-separated.
    [[nodiscard]] std::string sycl_flags() const {
        std::string flags = "-fsycl";
        if (const auto& sycl = res_.root.build.sycl; sycl && !sycl->targets.empty()) {
            flags += " -fsycl-targets=";
            for (std::size_t i = 0; i < sycl->targets.size(); ++i) {
                flags += (i == 0 ? "" : ",") + sycl->targets[i];
            }
        }
        return flags;
    }

    void emit_sycl(const std::string& package, const std::string& target, std::string_view scope) {
        if (!sycl_packages_.contains(package)) {
            return;
        }
        const auto flags = sycl_flags();
        line("target_compile_options({} {} {})", target, scope, flags);
        line("target_link_options({} {} {})", target, scope, flags);
    }

    /** The GPU runtime a target with GPU sources links, `scope` (PUBLIC for libraries). */
    void emit_gpu_runtime(const std::string& target, const std::set<GpuLanguage>& languages, std::string_view scope) {
        if (languages.contains(GpuLanguage::Cuda)) {
            line("target_link_libraries({} {} CUDA::cudart_static)", target, scope);
        }
        if (languages.contains(GpuLanguage::Hip)) {
            line("target_link_libraries({} {} hip::host)", target, scope);
        }
    }

    /** Whether a member has a test program with a `framework`. */
    [[nodiscard]] bool uses_test_cases() const {
        return std::ranges::any_of(members_, [&](const std::string& member) {
            const auto it = layouts_.find(member);
            return it != layouts_.end() && std::ranges::any_of(it->second.targets, [](const Target& t) {
                       return t.kind == Target::Kind::Test && t.harness && *t.harness != "none";
                   });
        });
    }

    /// What a package's compiled output depends on, apart from the toolchain: its
    /// source (checksum or commit), its cx.toml, its features, cx's version, and the
    /// identities of its dependencies. Path and system packages have none (their
    /// contents can change unseen), and neither does anything that depends on them.
    /// Members' executables share target/<profile>/, so their names must be unique.
    Result<void> check_output_names() const {
        std::map<std::string, std::string> seen; // "<kind>/<name>" -> member
        for (const auto& member : members_) {
            for (const auto& t : layout_of(member).targets) {
                if (t.kind == Target::Kind::Test) {
                    continue;
                }
                auto [it, inserted] = seen.try_emplace(std::format("{}/{}", to_string(t.kind), t.name), member);
                if (!inserted) {
                    return fail("the workspace members `{}` and `{}` both have a {} called `{}`, but they would be "
                                "written to the same file in target/; rename one of them",
                                it->second, member, to_string(t.kind), t.name);
                }
            }
        }
        return {};
    }

    /// build_model::scan_layouts() recorded a layout for the root and every native package.
    [[nodiscard]] const PackageLayout& layout_of(const std::string& name) const { return layouts_.find(name)->second; }

    template <typename... Args>
    void line(std::format_string<Args...> fmt, Args&&... args) {
        out_ += std::format(fmt, std::forward<Args>(args)...);
        out_ += '\n';
    }

    Result<void> emit_package(const ResolvedPackage& pkg) {
        switch (pkg.kind) {
        case ResolvedPackage::Kind::System:
        case ResolvedPackage::Kind::Vcpkg:
        case ResolvedPackage::Kind::Conan: emit_system(pkg); return {};
        case ResolvedPackage::Kind::Xmake: emit_xmake(pkg); return {};
        case ResolvedPackage::Kind::CMake: return emit_cmake_subdir(pkg);
        case ResolvedPackage::Kind::Configure:
        case ResolvedPackage::Kind::SCons: emit_foreign(pkg); return {};
        case ResolvedPackage::Kind::Native:
            if (pkg.manifest->cmake_build) {
                return fail("`{0}` sets `build = \"cmake\"`, so cx can't build it as a dependency of `{1}`; depend "
                            "on its CMake project directly by removing `build = \"cmake\"` from its cx.toml, or "
                            "make it a cx package",
                            pkg.name, res_.root.name);
            }
            return emit_native(pkg.name, *pkg.manifest, pkg.dependencies, pkg.features, is_member(pkg.name));
        }
        return {};
    }

    void emit_system(const ResolvedPackage& pkg) {
        const auto& sys = pkg.declaration.system;
        if (sys.pkg_config) {
            emit_pkg_config(pkg);
            return;
        }
        if (pkg.kind == ResolvedPackage::Kind::Vcpkg) {
            line("# --- {} (vcpkg port {})", pkg.name, pkg.declaration.vcpkg.port);
        } else if (pkg.kind == ResolvedPackage::Kind::Conan) {
            line("# --- {} (Conan package {})", pkg.name, pkg.declaration.conan.reference.to_string());
        } else {
            line("# --- {} (system)", pkg.name);
        }
        std::string args = q(sys.package);
        if (sys.version) {
            args += " " + *sys.version;
        }
        args += " REQUIRED";
        if (!sys.components.empty()) {
            args += " COMPONENTS" + join_quoted(sys.components);
        }
        line("find_package({})", args);
        line("");
    }

    /// An xrepo package: its imported target comes from CX_XREPO_CMAKE.
    void emit_xmake(const ResolvedPackage& pkg) {
        line("# --- {} (xmake package {})", pkg.name, pkg.declaration.xmake.to_string());
        line("if(NOT TARGET {0}::{0})", pkg.name);
        line("  message(FATAL_ERROR \"cx: xrepo didn't provide '{}': `{}` has no target for it. Build with cx \"",
             pkg.name, "${CX_XREPO_CMAKE}");
        line("    \"again, which writes it.\")");
        line("endif()");
        line("");
    }

    /// A pkg-config module, as the imported target PkgConfig::CX_PC_<ID>.
    void emit_pkg_config(const ResolvedPackage& pkg) {
        const auto& sys = pkg.declaration.system;
        line("# --- {} (system, pkg-config module {})", pkg.name, *sys.pkg_config);
        if (!pkg_config_found_) {
            pkg_config_found_ = true;
            // Cross-compiling: the target's .pc files, never the host's.
            line("if(CMAKE_CROSSCOMPILING AND CMAKE_SYSROOT AND NOT DEFINED ENV{{PKG_CONFIG_LIBDIR}})");
            line("  set(ENV{{PKG_CONFIG_SYSROOT_DIR}} \"${{CMAKE_SYSROOT}}\")");
            line("  set(ENV{{PKG_CONFIG_LIBDIR}} \"${{CMAKE_SYSROOT}}/usr/lib/pkgconfig:${{CMAKE_SYSROOT}}/usr/share/"
                 "pkgconfig:${{CMAKE_SYSROOT}}/usr/lib/${{CMAKE_LIBRARY_ARCHITECTURE}}/pkgconfig:${{CMAKE_SYSROOT}}/"
                 "usr/local/lib/pkgconfig\")");
            line("endif()");
            line("find_package(PkgConfig REQUIRED)");
        }
        // The manifest checked the requirement, so this can't fail here.
        if (const auto check = pkg_config::check(pkg.name, *sys.pkg_config, sys.version)) {
            out_ += pkg_config::find_module(*check);
        }
        line("");
    }

    /// A configure or SCons project: an ExternalProject through cx_foreign() (kForeignHelpers).
    void emit_foreign(const ResolvedPackage& pkg) {
        const bool configure = pkg.kind == ResolvedPackage::Kind::Configure;
        line("# --- {} ({}{})", pkg.name, configure ? "configure" : "SCons",
             pkg.commit ? " @ " + pkg.commit->substr(0, 12) : "");
        auto options = pkg.declaration.options;
        options.insert(options.end(), pkg.feature_options.begin(), pkg.feature_options.end());
        const auto libs = foreign::libraries(pkg);
        const auto includes = foreign::include_dirs(pkg);
        // Its own directory per source and settings: ExternalProject runs its copy step
        // only once, so other sources or options must not reuse an old tree.
        std::string key = std::format("{}\n{}\n", pkg.source_dir.generic_string(), configure ? "configure" : "scons");
        for (const auto* list : std::array<const std::vector<std::string>*, 3>{&options, &libs, &includes}) {
            for (const auto& item : *list) {
                key += item + "\n";
            }
            key += "\n";
        }
        // Package names need no escaping; q() would escape the `$`.
        const auto root = std::format("\"${{CMAKE_BINARY_DIR}}/cx_foreign/{}-{}\"", package_file_name(pkg.name),
                                      fs::hex(fs::fnv1a(key)).substr(0, 12));
        // Path dependencies can change without cx knowing; the others are fixed sources.
        const bool always = pkg.declaration.kind == Dependency::Kind::Path;
        line("cx_foreign({} {} {} {} {} {}{}", q(pkg.name), to_identifier(pkg.name), configure ? "configure" : "scons",
             q(pkg.source_dir), root, always ? "TRUE" : "FALSE", foreign::needs_autoreconf(pkg) ? " AUTORECONF" : "");
        line("  LIBS{}", join_quoted(libs));
        line("  INCLUDE_DIRS{}", join_quoted(includes));
        if (!options.empty()) {
            line("  OPTIONS{}", join_quoted(options));
        }
        line(")");
        line("");
    }

    /// One executable per dependency CMake provides that links it as the CMake backend would (and
    /// one that links nothing): what CMake gives each probe is what users of the dependency get.
    void emit_probes(bool c, bool cxx) {
        const auto source = std::format("${{CMAKE_BINARY_DIR}}/cx_probe.{}", cxx ? "cpp" : "c");
        line("# --- probes: what users of each dependency get, and what the toolchain gives every compile and link");
        line("# (read through CMake's file API)");
        line("file(WRITE \"{}\" \"int main(void) {{ return 0; }}\\n\")", source);
        line("add_executable({} EXCLUDE_FROM_ALL \"{}\")", cmake_external::kBaseProbe, source);
        if (c && cxx) {
            line("file(WRITE \"${{CMAKE_BINARY_DIR}}/cx_probe.c\" \"int main(void) {{ return 0; }}\\n\")");
            line("add_executable({} EXCLUDE_FROM_ALL \"${{CMAKE_BINARY_DIR}}/cx_probe.c\")", cmake_external::kCProbe);
        }
        // GPU code: the CUDA and HIP compilers and flags (a GPU source each), and the runtimes'
        // usage requirements (a C++ program linking each).
        for (const auto& [packages, language, extension, runtime] :
             {std::tuple{std::cref(cuda_packages_), "cuda", "cu", "CUDA::cudart_static"},
              std::tuple{std::cref(hip_packages_), "hip", "hip", "hip::host"}}) {
            if (packages.get().empty()) {
                continue;
            }
            line("file(WRITE \"${{CMAKE_BINARY_DIR}}/cx_probe.{0}\" \"int main() {{ return 0; }}\\n\")", extension);
            line("add_executable({}__{} EXCLUDE_FROM_ALL \"${{CMAKE_BINARY_DIR}}/cx_probe.{}\")",
                 cmake_external::kBaseProbe, language, extension);
            const auto probe = cmake_external::probe_target(runtime);
            line("add_executable({} EXCLUDE_FROM_ALL \"{}\")", probe, source);
            line("target_link_libraries({} PRIVATE {})", probe, runtime);
        }
        line("get_property(_cx_shared_libs GLOBAL PROPERTY TARGET_SUPPORTS_SHARED_LIBS)");
        line("if(_cx_shared_libs)");
        line("  add_library({} SHARED EXCLUDE_FROM_ALL \"{}\")", cmake_external::kSharedProbe, source);
        line("endif()");
        for (const auto& pkg : res_.packages) {
            if (pkg.kind == ResolvedPackage::Kind::Native) {
                continue;
            }
            const auto probe = cmake_external::probe_target(pkg.name);
            line("add_executable({} EXCLUDE_FROM_ALL \"{}\")", probe, source);
            (void)emit_links(probe, "PRIVATE", {pkg.name});
        }
    }

    Result<void> emit_cmake_subdir(const ResolvedPackage& pkg) {
        line("# --- {} (CMake project{})", pkg.name, pkg.commit ? " @ " + pkg.commit->substr(0, 12) : "");
        auto options = pkg.declaration.options;
        options.insert(options.end(), pkg.feature_options.begin(), pkg.feature_options.end());
        for (const auto& option : options) {
            const auto eq = option.find('=');
            if (eq == std::string::npos || eq == 0) {
                return fail("option `{}` of dependency `{}` must have the form KEY=VALUE", option, pkg.name);
            }
            line("set({} {} CACHE INTERNAL \"\" FORCE)", option.substr(0, eq), q(option.substr(eq + 1)));
        }
        line("add_subdirectory({} \"${{CMAKE_BINARY_DIR}}/_deps/{}\" EXCLUDE_FROM_ALL SYSTEM)", q(pkg.source_dir),
             package_file_name(pkg.name));
        line("");
        return {};
    }

    /// Emits link commands from `target` to each named dependency, with `scope`; with
    /// `private_scope`, dependencies not in `public_deps` get that one instead.
    Result<void> emit_links(const std::string& target, std::string_view scope, const std::vector<std::string>& deps,
                            std::optional<std::string_view> private_scope = std::nullopt,
                            const std::set<std::string>& public_deps = {}) {
        for (const auto& dep_name : deps) {
            const auto* dep = res_.find(dep_name);
            if (dep == nullptr) {
                return fail("internal error: unresolved dependency `{}`", dep_name);
            }
            const auto chosen = private_scope && !public_deps.contains(dep_name) ? *private_scope : scope;
            if (dep->kind == ResolvedPackage::Kind::Native || dep->is_foreign_build()) {
                // A scope in a variable may be the helper's LINK_ONLY.
                line("{}({} {} {})", chosen.starts_with('$') ? "cx_link_item" : "target_link_libraries", target, chosen,
                     library_alias(dep->name));
            } else if (dep->declaration.system.pkg_config && dep->kind == ResolvedPackage::Kind::System) {
                line("cx_link_item({} {} PkgConfig::{})", target, chosen, pkg_config::prefix(dep->name));
            } else if (!dep->declaration.targets.empty()) {
                line("cx_link_exact({} {} {}{})", target, chosen, q(dep->name), join_quoted(dep->declaration.targets));
            } else {
                line("cx_link({} {} {}{})", target, chosen, q(dep->name), join_quoted(guessed_targets(*dep)));
            }
        }
        return {};
    }

    /** `[build] c-flags` and `cxx-flags`: options of one language's sources. */
    void emit_language_flags(const std::string& target, std::string_view scope, const BuildSettings& b,
                             std::string_view indent = "") {
        for (const auto& [language, flags] : {std::pair{std::string_view{"C"}, std::cref(b.c_flags)},
                                              std::pair{std::string_view{"CXX"}, std::cref(b.cxx_flags)}}) {
            if (flags.get().empty()) {
                continue;
            }
            std::string items;
            for (const auto& flag : flags.get()) {
                auto quoted = q(flag);
                quoted = quoted.substr(1, quoted.size() - 2);
                // `>` would end the generator expression.
                for (std::size_t pos = 0; (pos = quoted.find('>', pos)) != std::string::npos;) {
                    constexpr std::string_view kAngle = "$<ANGLE-R>";
                    quoted.replace(pos, 1, kAngle);
                    pos += kAngle.size();
                }
                items += std::format(" \"$<$<COMPILE_LANGUAGE:{}>:{}>\"", language, quoted);
            }
            line("{}target_compile_options({} {}{})", indent, target, scope, items);
        }
    }

    /**
     * The `c-standard` of a C++ package's C sources: the target's own only. A compile feature would
     * only be a minimum, and compilers' default C standard is often newer than what old C code needs.
     */
    void emit_c_standard(const std::string& target, const Manifest& m, std::string_view indent = "") {
        if (m.c_standard) {
            line("{}set_target_properties({} PROPERTIES C_STANDARD {} C_STANDARD_REQUIRED ON)", indent, target,
                 *m.c_standard);
        }
    }

    /**
     * A target's standards (build_model's add_standards()): what uses a library gets its
     * `interface-standard`, when it has one.
     */
    void emit_standards(const std::string& target, const Manifest& m, std::string_view scope,
                        std::string_view indent = "") {
        if (scope == "PUBLIC" && m.interface_standard) {
            line("{}target_compile_features({} PRIVATE {} INTERFACE {})", indent, target,
                 compile_feature(m.language, m.standard), compile_feature(m.language, *m.interface_standard));
        } else {
            line("{}target_compile_features({} {} {})", indent, target, scope,
                 compile_feature(m.language, scope == "INTERFACE" ? m.public_standard() : m.standard));
        }
        if (scope != "INTERFACE") {
            emit_c_standard(target, m, indent);
        }
    }

    /// With `gpu` (the target compiles CUDA or HIP), the warning flags are only for C and C++
    /// sources: nvcc rejects them.
    void emit_settings(const std::string& target, std::string_view scope, std::string_view public_scope,
                       const Manifest& m, bool is_root, bool gpu = false) {
        const auto& b = m.build;
        if (!b.defines.empty()) {
            line("target_compile_definitions({} {}{})", target, scope, join_quoted(b.defines));
        }
        if (!b.flags.empty()) {
            line("target_compile_options({} {}{})", target, scope, join_quoted(b.flags));
        }
        emit_language_flags(target, scope, b);
        if (!b.include_dirs.empty()) {
            std::string dirs;
            for (const auto& d : b.include_dirs) {
                dirs += " " + build_interface(m.root / d);
            }
            line("target_include_directories({} {}{})", target, public_scope, dirs);
        }
        if (!b.link_libraries.empty()) {
            line("target_link_libraries({} {}{})", target, public_scope, join_quoted(b.link_libraries));
        }
        if (!b.link_flags.empty()) {
            line("target_link_options({} {}{})", target, public_scope, join_quoted(b.link_flags));
        }
        if (is_root && scope != "INTERFACE") {
            emit_lints(target, effective_lints(m), gpu);
        }
    }

    /// The members' warnings (`[lints]`, buildsys/lints.hpp). The default set keeps its
    /// compiler-independent form; anything else is per compiler and language, so C++-only lints
    /// never reach C sources. `CX_DENY_WARNINGS` (`--deny-warnings`) is a cache variable, so
    /// toggling it only reconfigures.
    void emit_lints(const std::string& target, const LintsSpec& spec, bool gpu) {
        if (lints::is_default_set(spec)) {
            line("if(MSVC)");
            line("  target_compile_options({} PRIVATE {})", target, gpu ? "$<$<COMPILE_LANGUAGE:C,CXX>:/W4>" : "/W4");
            line("else()");
            line("  target_compile_options({} PRIVATE {})", target,
                 gpu ? "\"$<$<COMPILE_LANGUAGE:C,CXX>:-Wall;-Wextra;-Wpedantic>\"" : "-Wall -Wextra -Wpedantic");
            line("endif()");
        } else {
            // A generator expression's value can't contain `>`, `,` or `;` as written.
            const auto genex = [](std::string_view condition, const std::vector<std::string>& flags) {
                if (flags.empty()) {
                    return std::string{};
                }
                std::string items;
                for (const auto& flag : flags) {
                    std::string escaped;
                    for (const char c : flag) {
                        escaped += c == '>'   ? "$<ANGLE-R>"
                                   : c == ',' ? "$<COMMA>"
                                   : c == ';' ? "$<SEMICOLON>"
                                              : std::string(1, c);
                    }
                    items += (items.empty() ? "" : ";") + escaped;
                }
                std::string quoted = " \"$<" + std::string{condition} + ":";
                for (const char c : items) {
                    if (c == '"' || c == '\\') {
                        quoted += '\\';
                    }
                    quoted += c;
                }
                return quoted + ">\"";
            };
            using lints::Compiler;
            const auto msvc = genex("$<COMPILE_LANGUAGE:C>", lints::flags(spec, Compiler::Msvc, false)) +
                              genex("$<COMPILE_LANGUAGE:CXX>", lints::flags(spec, Compiler::Msvc, true));
            const auto others =
                genex("$<COMPILE_LANG_AND_ID:C,GNU>", lints::flags(spec, Compiler::Gcc, false)) +
                genex("$<COMPILE_LANG_AND_ID:CXX,GNU>", lints::flags(spec, Compiler::Gcc, true)) +
                genex("$<COMPILE_LANG_AND_ID:C,Clang,AppleClang>", lints::flags(spec, Compiler::Clang, false)) +
                genex("$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang>", lints::flags(spec, Compiler::Clang, true));
            if (!msvc.empty() || !others.empty()) {
                line("if(MSVC)");
                if (!msvc.empty()) {
                    line("  target_compile_options({} PRIVATE{})", target, msvc);
                }
                line("else()");
                if (!others.empty()) {
                    line("  target_compile_options({} PRIVATE{})", target, others);
                }
                line("endif()");
            }
        }
        if (spec.deny_warnings) {
            line("set_target_properties({} PROPERTIES COMPILE_WARNING_AS_ERROR ON)", target);
        } else {
            line("if(CX_DENY_WARNINGS)");
            line("  set_target_properties({} PROPERTIES COMPILE_WARNING_AS_ERROR ON)", target);
            line("endif()");
        }
    }

    /// C++20 module interface units, published through the CXX_MODULES file set so
    /// dependents can `import` them.
    void emit_modules(const std::string& lib, const Manifest& m, const PackageLayout& layout) {
        if (layout.module_units.empty()) {
            return;
        }
        std::string base_dirs;
        for (const auto& dir : module_base_dirs(layout, m.root)) {
            base_dirs += (base_dirs.empty() ? "" : " ") + q(dir);
        }
        line("target_sources({} PUBLIC FILE_SET cx_modules TYPE CXX_MODULES BASE_DIRS {} FILES{})", lib,
             base_dirs, join_quoted([&] {
                 std::vector<std::string> files;
                 for (const auto& f : layout.module_units) {
                     files.push_back(f.generic_string());
                 }
                 return files;
             }()));
        // Module units never take part in unity builds or precompiled headers.
        line("set_source_files_properties({} PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON SKIP_PRECOMPILE_HEADERS ON)",
             join_quoted([&] {
                 std::vector<std::string> files;
                 for (const auto& f : layout.module_units) {
                     files.push_back(f.generic_string());
                 }
                 return files;
             }())
                 .substr(1));
        // Importers need the module's interface compiled first, even for `cx check`.
        line("add_dependencies({} {})", kCheckTarget, lib);
    }

    /// The dependencies of a package's library that are part of its interface, as the plan
    /// decided them (build_model::public_dependencies()).
    Result<std::set<std::string>> public_dependencies(const std::string& name, const Manifest& /*m*/,
                                                      const PackageLayout& /*layout*/,
                                                      const std::vector<std::string>& /*deps*/) const {
        std::set<std::string> out;
        if (const auto lib = plan_.library(name)) {
            for (const auto& link : lib->get().settings.links) {
                if (link.scope == build_model::Scope::Public && link.value.kind != build_model::Link::Kind::Library) {
                    out.insert(link.value.package);
                }
            }
        }
        return out;
    }

    /// One library target of a package: STATIC (the default, and always for
    /// dependencies) or SHARED (`[lib] kind` of a member).
    Result<void> emit_library_target(const std::string& lib, bool shared, const std::string& name, const Manifest& m,
                                     const PackageLayout& layout, const std::vector<std::string>& deps,
                                     bool is_member) {
        const auto id = to_identifier(name);
        line("add_library({} {}{}", lib, shared ? "SHARED" : "STATIC", is_member ? "" : " EXCLUDE_FROM_ALL");
        for (const auto& src : layout.library_sources) {
            line("  {}", q(src));
        }
        line(")");
        line("set_target_properties({} PROPERTIES OUTPUT_NAME {} POSITION_INDEPENDENT_CODE ${{_cx_pic}})", lib, q(id));
        emit_modules(lib, m, layout);
        if (is_member) {
            // The import library of a DLL and a static library would both be <id>.lib.
            if (!shared && m.library_kind == LibraryKind::Both) {
                line("if(WIN32)");
                line("  set_target_properties({} PROPERTIES OUTPUT_NAME {})", lib, q(id + "_static"));
                line("endif()");
            }
            line("set_target_properties({} PROPERTIES ARCHIVE_OUTPUT_DIRECTORY \"$<1:${{CX_OUTPUT_DIR}}>\"", lib);
            line("  LIBRARY_OUTPUT_DIRECTORY \"$<1:${{CX_OUTPUT_DIR}}>\" RUNTIME_OUTPUT_DIRECTORY "
                 "\"$<1:${{CX_OUTPUT_DIR}}>\")");
        }
        if (shared) {
            // Only what the export header marks is visible outside the library.
            line("set_target_properties({} PROPERTIES C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden "
                 "VISIBILITY_INLINES_HIDDEN ON)",
                 lib);
        } else {
            line("target_compile_definitions({} PUBLIC {}_STATIC_DEFINE)", lib, upper(id));
        }
        emit_standards(lib, m, "PUBLIC");
        if (layout.has_include_dir) {
            line("target_include_directories({}{} PUBLIC {})", lib, is_member ? "" : " SYSTEM",
                 build_interface(m.root / "include"));
        }
        line("target_include_directories({}{} PUBLIC \"$<BUILD_INTERFACE:${{CMAKE_BINARY_DIR}}/cx_export/{}>\")", lib,
             is_member ? "" : " SYSTEM", id);
        if (layout.has_src_dir) {
            line("target_include_directories({} PRIVATE {})", lib, q(m.root / "src"));
        }
        if (m.import_std) {
            line("target_link_libraries({} PUBLIC cx_std)", lib);
        }
        const auto gpu = gpu_languages_of(layout.library_sources);
        emit_gpu_target(lib, m, gpu, "PUBLIC");
        emit_sycl(name, lib, "PUBLIC");
        return public_dependencies(name, m, layout, deps)
            .and_then([&](const std::set<std::string>& public_deps) {
                return emit_links(lib, "PUBLIC", deps, "PRIVATE", public_deps);
            })
            .transform([&] {
                emit_settings(lib, "PRIVATE", "PUBLIC", m, is_member, !gpu.empty());
                if (is_member) {
                    line("cx_profile_settings({})", lib);
                    emit_precompiled_headers(lib, m);
                }
            });
    }

    /// `[build] precompiled-headers`, for the package's language only: a C++
    /// package's C sources don't get `<vector>`.
    void emit_precompiled_headers(const std::string& target, const Manifest& m) {
        if (m.build.precompiled_headers.empty()) {
            return;
        }
        const auto language = m.language == Language::C ? "C" : "CXX";
        std::string entries;
        for (const auto& header : m.build.precompiled_headers) {
            const bool angle = header.starts_with('<') && header.ends_with('>');
            const auto text =
                angle ? header.substr(0, header.size() - 1) : (m.root / header).lexically_normal().generic_string();
            auto quoted = q(text); // "..." with $, ; and quotes escaped
            quoted = quoted.substr(1, quoted.size() - 2);
            // `>` would end the generator expression: CMake's $<ANGLE-R> stands for it.
            entries += std::format(" \"$<$<COMPILE_LANGUAGE:{}>:{}{}>\"", language, quoted, angle ? "$<ANGLE-R>" : "");
        }
        line("target_precompile_headers({} PRIVATE{})", target, entries);
    }

    Result<void> emit_library(const std::string& name, const Manifest& m, const PackageLayout& layout,
                              const std::vector<std::string>& deps, const std::vector<std::string>& features,
                              bool is_member) {
        const auto lib = library_target(name);
        const auto kind = is_member ? m.library_kind : LibraryKind::Static;
        if (!layout.compiles_library()) {
            if (kind != LibraryKind::Static) {
                return fail("package `{}` sets `lib.kind = \"{}\"`, but its library has no sources in `src/` (a "
                            "header-only library is never compiled)",
                            name, to_string(kind));
            }
            line("add_library({} INTERFACE)", lib);
            line("add_library({} ALIAS {})", library_alias(name), lib);
            emit_standards(lib, m, "INTERFACE");
            if (layout.has_include_dir) {
                line("target_include_directories({}{} INTERFACE {})", lib, is_member ? "" : " SYSTEM",
                     build_interface(m.root / "include"));
            }
            if (m.import_std) {
                line("target_link_libraries({} INTERFACE cx_std)", lib);
            }
            emit_sycl(name, lib, "INTERFACE");
            return emit_links(lib, "INTERFACE", deps).transform([&] {
                emit_settings(lib, "INTERFACE", "INTERFACE", m, is_member);
                emit_features(name, lib, "INTERFACE", features);
            });
        }

        if (!is_member) {
            if (auto identity = identities_.find(name); identity != identities_.end() && identity->second) {
                return emit_cached_library(name, m, layout, deps, features, *identity->second);
            }
        }
        // Every compiled library gets <name>/export.h(pp), so its headers can use
        // <ID>_EXPORT whether it is built static or shared.
        const auto id = to_identifier(name);
        const auto export_header = std::format("${{CMAKE_BINARY_DIR}}/cx_export/{}/{}/export.{}", id, name,
                                               m.language == Language::C ? "h" : "hpp");
        const bool shared_only = kind == LibraryKind::Shared;
        auto emitted = emit_library_target(lib, shared_only, name, m, layout, deps, is_member).and_then([&] {
            return kind == LibraryKind::Both
                       ? emit_library_target(lib + "_shared", true, name, m, layout, deps, is_member)
                       : Result<void>{};
        });
        return std::move(emitted).transform([&] {
            line("add_library({} ALIAS {})", library_alias(name), lib);
            line("generate_export_header({} BASE_NAME {} EXPORT_FILE_NAME \"{}\")",
                 kind == LibraryKind::Both ? lib + "_shared" : lib, id, export_header);
            // Public, so code that includes the library's headers sees the same features.
            emit_features(name, lib, "PUBLIC", features);
            if (kind == LibraryKind::Both) {
                emit_features(name, lib + "_shared", "PUBLIC", features);
            }
        });
    }

    /// A dependency's static library that can come from the artifact cache:
    /// imported from `<cache>/artifacts/<name>-<key>/` when it is there, built (and then
    /// stored) otherwise. The key is computed by CMake, from `identity` and the toolchain.
    Result<void> emit_cached_library(const std::string& name, const Manifest& m, const PackageLayout& layout,
                                     const std::vector<std::string>& deps, const std::vector<std::string>& features,
                                     const std::string& identity) {
        const auto lib = library_target(name);
        const auto id = to_identifier(name);
        const auto header = std::format("{}/export.{}", name, m.language == Language::C ? "h" : "hpp");
        const auto dir = std::format("${{_cx_artifact_{}}}", id);
        // A package that imports std also depends on the standard library module's identity.
        const auto gpu = gpu_languages_of(layout.library_sources);
        line("string(SHA256 _cx_key_{} \"{};${{_cx_toolchain_identity}}{}{}\")", id, identity,
             m.import_std ? ";${CX_STD_IDENTITY}" : "", gpu.empty() ? "" : ";${_cx_gpu_identity}");
        line("set(_cx_artifact_{} \"${{CX_ARTIFACT_CACHE}}/{}-${{_cx_key_{}}}\")", id, package_file_name(name), id);
        line("list(APPEND _cx_artifact_dirs \"{}\")", dir);
        line("if(_cx_use_artifacts AND EXISTS \"{}/cx-artifact.ok\")", dir);
        line("  message(STATUS \"cx: {} comes from the artifact cache\")", name);
        line("  file(TOUCH \"{}/cx-artifact.used\")", dir); // for `cx cache gc`
        line("  add_library({} STATIC IMPORTED GLOBAL)", lib);
        line("  set_target_properties({} PROPERTIES IMPORTED_LOCATION \"{}/library${{CMAKE_STATIC_LIBRARY_SUFFIX}}\")",
             lib, dir);
        line("  file(COPY \"{}/export/\" DESTINATION \"${{CMAKE_BINARY_DIR}}/cx_export/{}\")", dir, id);
        line("  set(_cx_scope INTERFACE)");
        line("  set(_cx_private_scope LINK_ONLY)");
        line("else()");
        line("  add_library({} STATIC EXCLUDE_FROM_ALL", lib);
        for (const auto& src : layout.library_sources) {
            line("    {}", q(src));
        }
        line("  )");
        line("  set_target_properties({} PROPERTIES OUTPUT_NAME {} POSITION_INDEPENDENT_CODE ${{_cx_pic}})", lib,
             q(id));
        emit_gpu_compile(lib, m, gpu);
        if (layout.has_src_dir) {
            line("  target_include_directories({} PRIVATE {})", lib, q(m.root / "src"));
        }
        if (!m.build.defines.empty()) {
            line("  target_compile_definitions({} PRIVATE{})", lib, join_quoted(m.build.defines));
        }
        if (!m.build.flags.empty()) {
            line("  target_compile_options({} PRIVATE{})", lib, join_quoted(m.build.flags));
        }
        emit_language_flags(lib, "PRIVATE", m.build, "  ");
        if (m.interface_standard) {
            emit_standards(lib, m, "PRIVATE", "  ");
        } else {
            emit_c_standard(lib, m, "  ");
        }
        line("  generate_export_header({} BASE_NAME {} EXPORT_FILE_NAME \"${{CMAKE_BINARY_DIR}}/cx_export/{}/{}\")",
             lib, id, id, header);
        // Stored after a successful build, atomically: a half-written artifact is never used.
        line("  if(_cx_use_artifacts)");
        line("    add_custom_command(TARGET {} POST_BUILD", lib);
        line("      COMMAND \"${{CMAKE_COMMAND}}\" -E rm -rf \"{}.tmp\"", dir);
        line("      COMMAND \"${{CMAKE_COMMAND}}\" -E make_directory \"{}.tmp/export/{}\"", dir, name);
        line("      COMMAND \"${{CMAKE_COMMAND}}\" -E copy \"$<TARGET_FILE:{}>\" "
             "\"{}.tmp/library${{CMAKE_STATIC_LIBRARY_SUFFIX}}\"",
             lib, dir);
        line("      COMMAND \"${{CMAKE_COMMAND}}\" -E copy \"${{CMAKE_BINARY_DIR}}/cx_export/{}/{}\" "
             "\"{}.tmp/export/{}/\"",
             id, header, dir, name);
        line("      COMMAND \"${{CMAKE_COMMAND}}\" -E touch \"{}.tmp/cx-artifact.ok\"", dir);
        line("      COMMAND \"${{CMAKE_COMMAND}}\" -E rm -rf \"{}\"", dir);
        line("      COMMAND \"${{CMAKE_COMMAND}}\" -E rename \"{}.tmp\" \"{}\"", dir, dir);
        line("      VERBATIM)");
        line("  endif()");
        line("  set(_cx_scope PUBLIC)");
        line("  set(_cx_private_scope PRIVATE)");
        line("endif()");
        // What users of the library see is the same either way.
        line("add_library({} ALIAS {})", library_alias(name), lib);
        line("target_compile_definitions({} ${{_cx_scope}} {}_STATIC_DEFINE)", lib, upper(id));
        line("target_compile_features({} {} {})", lib, m.interface_standard ? "INTERFACE" : "${_cx_scope}",
             compile_feature(m.language, m.public_standard()));
        if (m.import_std) {
            line("target_link_libraries({} ${{_cx_scope}} cx_std)", lib);
        }
        emit_gpu_runtime(lib, gpu, "${_cx_scope}");
        if (layout.has_include_dir) {
            line("target_include_directories({} SYSTEM ${{_cx_scope}} {})", lib, build_interface(m.root / "include"));
        }
        line("target_include_directories({} SYSTEM ${{_cx_scope}} "
             "\"$<BUILD_INTERFACE:${{CMAKE_BINARY_DIR}}/cx_export/{}>\")",
             lib, id);
        return public_dependencies(name, m, layout, deps)
            .and_then([&](const std::set<std::string>& public_deps) {
                return emit_links(lib, "${_cx_scope}", deps, "${_cx_private_scope}", public_deps);
            })
            .transform([&] {
            const auto& b = m.build;
            if (!b.include_dirs.empty()) {
                std::string dirs;
                for (const auto& d : b.include_dirs) {
                    dirs += " " + build_interface(m.root / d);
                }
                line("target_include_directories({} ${{_cx_scope}}{})", lib, dirs);
            }
            if (!b.link_libraries.empty()) {
                line("target_link_libraries({} ${{_cx_scope}}{})", lib, join_quoted(b.link_libraries));
            }
            if (!b.link_flags.empty()) {
                line("target_link_options({} ${{_cx_scope}}{})", lib, join_quoted(b.link_flags));
            }
            emit_features(name, lib, "${_cx_scope}", features);
        });
    }

    /// Install rules for `cx install`. Binaries are always installable
    /// (component `bin`). The library, its headers, the native dependencies it
    /// bundles and a CMake package config (component `lib`) only exist when cx
    /// configures with CX_INSTALL_LIB=<this package>, as `cx install --lib` does.
    void emit_install(const std::string& name, const Manifest& m, const std::vector<std::string>& deps,
                      const std::vector<std::string>& features) {
        const auto& layout = layout_of(name);
        const bool compiled = layout.compiles_library();
        const bool shared = compiled && m.library_kind != LibraryKind::Static;
        line("# --- {}: install rules (cx install)", name);
        line("include(GNUInstallDirs)");
        std::vector<const Target*> installed_bins;
        for (const auto* t : layout.of(Target::Kind::Bin)) {
            if (!features_enabled(*t, features)) {
                continue;
            }
            installed_bins.push_back(t);
            const auto target = executable_target(name, *t);
            line("install(TARGETS {} RUNTIME DESTINATION \"${{CMAKE_INSTALL_BINDIR}}\" COMPONENT bin)", target);
            if (shared) {
                line("set_target_properties({} PROPERTIES INSTALL_RPATH "
                     "\"${{CX_ORIGIN}}/../${{CMAKE_INSTALL_LIBDIR}}\")",
                     target);
            }
        }
        if (!installed_bins.empty()) {
            emit_resource_install(name, m, deps, installed_bins);
        }
        if (shared) {
            // Installed binaries need their package's shared library.
            // COMPONENT binds to the artifact kind before it, so each kind names it.
            line("install(TARGETS {}{} LIBRARY DESTINATION \"${{CMAKE_INSTALL_LIBDIR}}\" COMPONENT bin RUNTIME "
                 "DESTINATION \"${{CMAKE_INSTALL_BINDIR}}\" COMPONENT bin)",
                 library_target(name),
                 m.library_kind == LibraryKind::Both ? " " + library_target(name) + "_shared" : "");
        }
        if (!layout.has_library()) {
            line("");
            return;
        }
        // Everything the library links that cx built: native dependencies are bundled,
        // system ones become find_dependency(), plain CMake projects can't be exported.
        std::vector<const ResolvedPackage*> bundled;
        std::vector<const ResolvedPackage*> systems;
        std::vector<std::string> plain;
        std::vector<std::string> queue = deps;
        std::set<std::string> seen;
        while (!queue.empty()) {
            const auto dep = queue.back();
            queue.pop_back();
            const auto* pkg = res_.find(dep);
            if (pkg == nullptr || !seen.insert(dep).second) {
                continue;
            }
            switch (pkg->kind) {
            case ResolvedPackage::Kind::Native:
                bundled.push_back(pkg);
                queue.insert(queue.end(), pkg->dependencies.begin(), pkg->dependencies.end());
                break;
            case ResolvedPackage::Kind::System:
            case ResolvedPackage::Kind::Vcpkg:
            case ResolvedPackage::Kind::Conan: systems.push_back(pkg); break;
            // xrepo writes no CMake package files that a find_dependency() could find.
            case ResolvedPackage::Kind::Xmake:
            case ResolvedPackage::Kind::CMake:
            case ResolvedPackage::Kind::Configure:
            case ResolvedPackage::Kind::SCons: plain.push_back(pkg->name); break;
            }
        }
        std::ranges::sort(bundled, {}, &ResolvedPackage::name);
        line("if(CX_INSTALL_LIB STREQUAL {})", q(name));
        if (!plain.empty()) {
            std::string names;
            for (const auto& p : plain) {
                names += (names.empty() ? "" : ", ") + p;
            }
            line("  message(FATAL_ERROR \"cx: the library of '{}' can't be installed with its CMake package config, "
                 "because it links projects with their own build systems ({}) that cx can't bundle.\")",
                 name, names);
        }
        std::string targets = library_target(name);
        if (m.library_kind == LibraryKind::Both) {
            targets += " " + library_target(name) + "_shared";
        }
        // The installed package: `find_package(fmt)` has fmt::fmt, `find_package(acme_zlib)` has acme::zlib.
        const std::string scope{package_scope(name)};
        const std::string base{package_base_name(name)};
        const auto config_name = scope.empty() ? name : to_identifier(name);
        line("  set_target_properties({} PROPERTIES EXPORT_NAME {})", library_target(name), q(base));
        for (const auto* dep : bundled) {
            targets += " " + library_target(dep->name);
            // Next to acme::zlib, a bundled `zlib` can't be acme::zlib too.
            const auto exported = package_scope(dep->name).empty() ? dep->name : to_identifier(dep->name);
            line("  set_target_properties({} PROPERTIES EXPORT_NAME {})", library_target(dep->name),
                 q(exported == base ? "bundled_" + exported : exported));
        }
        const bool any_modules = !layout.module_units.empty() ||
                                 std::ranges::any_of(bundled, [&](const ResolvedPackage* dep) {
                                     return !layout_of(dep->name).module_units.empty();
                                 });
        line("  install(TARGETS {} EXPORT {} ARCHIVE DESTINATION \"${{CMAKE_INSTALL_LIBDIR}}\" COMPONENT lib "
             "LIBRARY DESTINATION \"${{CMAKE_INSTALL_LIBDIR}}\" COMPONENT lib RUNTIME DESTINATION "
             "\"${{CMAKE_INSTALL_BINDIR}}\" COMPONENT lib{})",
             targets, q(config_name + "-targets"),
             any_modules ? " FILE_SET cx_modules DESTINATION \"${CMAKE_INSTALL_INCLUDEDIR}/modules\" COMPONENT lib"
                         : "");
        const auto install_headers = [&](const std::string& pkg_name, const Manifest& pm) {
            const auto& pl = layout_of(pkg_name);
            if (pl.has_include_dir) {
                line("  install(DIRECTORY {} DESTINATION \"${{CMAKE_INSTALL_INCLUDEDIR}}\" COMPONENT lib)",
                     q(pm.root.generic_string() + "/include/"));
            }
            if (pl.compiles_library()) {
                line("  install(FILES \"${{CMAKE_BINARY_DIR}}/cx_export/{}/{}/export.{}\" DESTINATION "
                     "\"${{CMAKE_INSTALL_INCLUDEDIR}}/{}\" COMPONENT lib)",
                     to_identifier(pkg_name), pkg_name, pm.language == Language::C ? "h" : "hpp", pkg_name);
            }
        };
        install_headers(name, m);
        for (const auto* dep : bundled) {
            install_headers(dep->name, *dep->manifest);
        }
        const auto config_dir = std::format("${{CMAKE_INSTALL_LIBDIR}}/cmake/{}", config_name);
        line("  install(EXPORT {} NAMESPACE {}:: DESTINATION \"{}\" COMPONENT lib)", q(config_name + "-targets"),
             scope.empty() ? name : scope, config_dir);
        std::string config = "include(CMakeFindDependencyMacro)\n";
        std::ranges::sort(systems, {}, &ResolvedPackage::name);
        for (const auto* sys : systems) {
            if (sys->declaration.system.pkg_config) {
                // Users find it the same way, as the imported target the library links.
                if (const auto check = pkg_config::check(sys->name, *sys->declaration.system.pkg_config,
                                                         sys->declaration.system.version)) {
                    config += "find_dependency(PkgConfig)\n" + pkg_config::find_module(*check);
                }
                continue;
            }
            config += std::format("find_dependency({}{}{})\n", sys->declaration.system.package,
                                  sys->declaration.system.version ? " " + *sys->declaration.system.version : "",
                                  sys->declaration.system.components.empty()
                                      ? std::string{}
                                      : " COMPONENTS" + join_quoted(sys->declaration.system.components));
        }
        config += std::format("include(\"${{CMAKE_CURRENT_LIST_DIR}}/{}-targets.cmake\")\n", config_name);
        const auto build_config = std::format("${{CMAKE_BINARY_DIR}}/cx_install/{}", config_name);
        line("  file(WRITE \"{}/{}Config.cmake\" {})", build_config, config_name, cmake_bracket(config));
        line("  include(CMakePackageConfigHelpers)");
        line("  write_basic_package_version_file(\"{}/{}ConfigVersion.cmake\" VERSION {} COMPATIBILITY "
             "SameMajorVersion)",
             build_config, config_name, cmake_version(m.version));
        line("  install(FILES \"{0}/{1}Config.cmake\" \"{0}/{1}ConfigVersion.cmake\" DESTINATION \"{2}\" COMPONENT "
             "lib)",
             build_config, config_name, config_dir);
        emit_pc_file(name, m, layout, deps, bundled, systems, build_config);
        line("endif()");
        line("");
    }

    /// `<libdir>/pkgconfig/<name>.pc` for `cx install --lib`, with paths relative
    /// to the file, so the installed tree can be moved.
    void emit_pc_file(const std::string& name, const Manifest& m, const PackageLayout& layout,
                      const std::vector<std::string>& deps, const std::vector<const ResolvedPackage*>& bundled,
                      const std::vector<const ResolvedPackage*>& systems, const std::string& build_config) {
        pkg_config::PcFile pc{.name = name,
                              .description = m.description.value_or(name),
                              .version = m.version,
                              .requires_public = {},
                              .requires_private = {},
                              .libs = {},
                              .libs_private = {},
                              .defines = {}};
        const bool compiled = layout.compiles_library();
        const bool is_static = m.library_kind == LibraryKind::Static;
        if (compiled) {
            pc.libs.push_back(to_identifier(name));
            if (is_static) {
                pc.defines.push_back(upper(to_identifier(name)) + "_STATIC_DEFINE");
            }
        }
        // Bundled dependencies are static libraries; a static library needs them to link.
        for (const auto* dep : bundled) {
            if (layout_of(dep->name).compiles_library()) {
                pc.defines.push_back(upper(to_identifier(dep->name)) + "_STATIC_DEFINE");
                if (is_static || !compiled) {
                    pc.libs_private.push_back(to_identifier(dep->name));
                }
            }
        }
        // The library's own pkg-config dependencies: public ones (in its headers) in Requires.
        const auto public_deps = public_dependencies(name, m, layout, deps).value_or(std::set<std::string>{});
        for (const auto* sys : systems) {
            if (!sys->declaration.system.pkg_config) {
                continue;
            }
            const auto check =
                pkg_config::check(sys->name, *sys->declaration.system.pkg_config, sys->declaration.system.version);
            if (!check) {
                continue;
            }
            const bool direct = std::ranges::contains(deps, sys->name);
            auto& list =
                direct && (public_deps.contains(sys->name) || !compiled) ? pc.requires_public : pc.requires_private;
            list.push_back(pkg_config::requires_entry(*check));
        }
        std::ranges::sort(pc.defines);
        line("  file(RELATIVE_PATH CX_PC_PREFIX \"/cx/${{CMAKE_INSTALL_LIBDIR}}/pkgconfig\" \"/cx\")");
        line("  string(CONFIGURE {} _cx_pc @ONLY)", cmake_bracket(pkg_config::pc_template(pc)));
        const auto pc_name = package_scope(name).empty() ? name : to_identifier(name);
        line("  file(WRITE \"{}/{}.pc\" \"${{_cx_pc}}\")", build_config, pc_name);
        line("  install(FILES \"{}/{}.pc\" DESTINATION \"${{CMAKE_INSTALL_LIBDIR}}/pkgconfig\" COMPONENT lib)",
             build_config, pc_name);
    }

    /// One executable of a member: a binary, example, bench or test.
    Result<void> emit_executable(const std::string& name, const Manifest& m, const PackageLayout& layout,
                                 const Target& t, const std::vector<std::string>& deps,
                                 const std::vector<std::string>& dev_deps, const std::vector<std::string>& features) {
        const auto target = executable_target(name, t);
        if (const auto planned = plan_.find(target); planned && planned->get().skipped) {
            line("# {} `{}` is skipped: {}", to_string(t.kind), t.name, *planned->get().skipped);
            return {};
        }
        const bool in_all = t.kind == Target::Kind::Bin;
        // libFuzzer's main() only exists in fuzz builds, so other builds have no fuzz targets.
        const bool fuzz = t.kind == Target::Kind::Fuzz;
        if (fuzz) {
            line("if(CX_FUZZ)");
        }
        line("add_executable({}{}", target, in_all ? "" : " EXCLUDE_FROM_ALL");
        for (const auto& src : t.sources) {
            line("  {}", q(src));
        }
        line(")");
        const std::string_view subdir = t.kind == Target::Kind::Example ? "/examples"
                                        : t.kind == Target::Kind::Bench ? "/benches"
                                        : t.kind == Target::Kind::Fuzz  ? "/fuzz"
                                                                        : "";
        if (t.kind != Target::Kind::Test) {
            line("set_target_properties({} PROPERTIES OUTPUT_NAME {} RUNTIME_OUTPUT_DIRECTORY "
                 "\"$<1:${{CX_OUTPUT_DIR}}{}>\")",
                 target, q(t.name), subdir);
            if (m.library_kind != LibraryKind::Static && layout.compiles_library()) {
                // Find the package's shared library next to the executable, wherever target/ is moved.
                line("set_target_properties({} PROPERTIES BUILD_RPATH \"${{CX_ORIGIN}}{}\")", target,
                     subdir.empty() ? "" : "/..");
            }
        } else if (!program_resources(name, t, deps, dev_deps).empty()) {
            // Resources go next to the test program: one directory for every build type.
            line("set_target_properties({} PROPERTIES RUNTIME_OUTPUT_DIRECTORY \"$<1:${{CMAKE_BINARY_DIR}}>\")",
                 target);
        }
        // Windows has no RPATH and looks for DLLs next to the program: the DLLs it links (shared
        // members, imported libraries) are copied there after linking.
        line("if(WIN32)");
        line("  add_custom_command(TARGET {0} POST_BUILD COMMAND \"${{CMAKE_COMMAND}}\" -E "
             "\"$<IF:$<BOOL:$<TARGET_RUNTIME_DLLS:{0}>>,copy_if_different,true>\" \"$<TARGET_RUNTIME_DLLS:{0}>\" "
             "\"$<TARGET_FILE_DIR:{0}>\" COMMAND_EXPAND_LISTS)",
             target);
        line("endif()");
        if (!layout.resources.empty()) {
            line("target_include_directories({} SYSTEM PRIVATE \"{}\")", target, resource_include_dir(name));
        }
        emit_standards(target, m, "PRIVATE");
        if (m.import_std) {
            line("target_link_libraries({} PRIVATE cx_std)", target);
        }
        if (layout.has_src_dir) {
            line("target_include_directories({} PRIVATE {})", target, q(m.root / "src"));
        }
        const bool has_lib = layout.has_library();
        if (!m.generators.empty() && !has_lib) {
            line("target_include_directories({} PRIVATE {})", target, q(gen_dir(name)));
            line("add_dependencies({} cx_gen_{})", target, to_identifier(name));
        }
        Result<void> linked;
        if (has_lib) {
            // With `both`, executables use the shared library, as a program installed with it would.
            const bool use_shared = m.library_kind == LibraryKind::Both && layout.compiles_library();
            line("target_link_libraries({} PRIVATE {}{})", target, library_target(name), use_shared ? "_shared" : "");
        }
        // The package's own programs use its private dependencies too, which the library
        // doesn't pass on.
        linked = emit_links(target, "PRIVATE", deps);
        // Examples, benches and tests may use dev-dependencies.
        if (t.kind != Target::Kind::Bin) {
            linked = std::move(linked).and_then([&] { return emit_links(target, "PRIVATE", dev_deps); });
        }
        const auto gpu = gpu_languages_of(t.sources);
        emit_gpu_target(target, m, gpu, "PRIVATE");
        emit_sycl(name, target, "PRIVATE");
        return std::move(linked).transform([&] {
            emit_settings(target, "PRIVATE", "PRIVATE", m, true, !gpu.empty());
            line("cx_profile_settings({})", target);
            line("cx_firmware_settings({} {})", target, t.kind == Target::Kind::Bin ? "TRUE" : "FALSE");
            if (!m.build.precompiled_headers.empty()) {
                // The static library's PCH serves its programs too, so they get the library's
                // -fPIC (not -fPIE, which Clang rejects). A shared library's flags differ.
                if (layout.compiles_library() && m.library_kind == LibraryKind::Static) {
                    line("if(_cx_pic)");
                    line("  target_compile_options({} PRIVATE ${{CMAKE_{}_COMPILE_OPTIONS_PIC}})", target,
                         m.language == Language::C ? "C" : "CXX");
                    line("endif()");
                    line("target_precompile_headers({} REUSE_FROM {})", target, library_target(name));
                } else {
                    emit_precompiled_headers(target, m);
                }
            }
            if (!has_lib) {
                emit_features(name, target, "PRIVATE", features);
            }
            switch (t.kind) {
            case Target::Kind::Example: line("add_dependencies({} {})", kExamplesTarget, target); break;
            case Target::Kind::Bench: line("add_dependencies({} {})", kBenchesTarget, target); break;
            case Target::Kind::Fuzz:
                line("target_link_options({} PRIVATE -fsanitize=fuzzer)", target);
                line("add_dependencies({} {})", kFuzzTarget, target);
                line("endif()");
                break;
            case Target::Kind::Test:
                line("add_dependencies({} {})", kTestsTarget, target);
                if (t.harness && *t.harness != "none") {
                    // One ctest test per case, listed when ctest runs.
                    const bool dll_path = m.library_kind != LibraryKind::Static && layout.compiles_library();
                    line("cx_test_cases({} {} {} {} {})", target, *t.harness, q(test_name(name, t)), q(m.root),
                         dll_path ? "\"$<$<BOOL:${WIN32}>:${CX_OUTPUT_DIR}>\"" : "\"\"");
                    break;
                }
                line("add_test(NAME {} COMMAND {} WORKING_DIRECTORY {})", q(test_name(name, t)), target, q(m.root));
                if (m.library_kind != LibraryKind::Static && layout.compiles_library()) {
                    // Tests stay in the build tree, and Windows has no RPATH: the DLL in the
                    // output directory is found through PATH.
                    line("if(WIN32)");
                    line("  set_tests_properties({} PROPERTIES ENVIRONMENT_MODIFICATION "
                         "\"PATH=path_list_prepend:${{CX_OUTPUT_DIR}}\")",
                         q(test_name(name, t)));
                    line("endif()");
                }
                break;
            case Target::Kind::Bin: break;
            }
        });
    }

    /// CX_FEATURE_<PACKAGE>_<FEATURE> definitions for the enabled features of a package.
    /// The package name is part of the macro because preprocessor names are global:
    /// two packages may both have a feature called `std`.
    void emit_features(const std::string& package, const std::string& target, std::string_view scope,
                       const std::vector<std::string>& features) {
        if (features.empty()) {
            return;
        }
        std::vector<std::string> defines;
        for (const auto& feature : features) {
            defines.push_back(feature_macro(package, feature) + "=1");
        }
        line("target_compile_definitions({} {}{})", target, scope, join_quoted(defines));
    }

    Result<void> emit_native(const std::string& name, const Manifest& m, const std::vector<std::string>& deps,
                             const std::vector<std::string>& features, bool is_member) {
        const auto& layout = layout_of(name);
        if (!is_member && !layout.has_library() && !tools_.contains(name)) {
            return fail("dependency `{}` is not a library: it has no `include/` directory and no library sources in "
                        "`src/`",
                        name);
        }
        if (!layout.module_units.empty() && (m.language != Language::Cxx || m.standard < 20)) {
            return fail("package `{}` has C++20 module units (`{}`), but its `package.standard` is {}; set it to 20 "
                        "or newer",
                        name, layout.module_units.front().filename().string(), m.standard);
        }
        if (sycl_packages_.contains(name) && m.language != Language::Cxx) {
            return fail("package `{}` sets [build.sycl], but it is a C package; SYCL is C++ (`language = \"c++\"`)",
                        name);
        }
        if (m.import_std && (m.language != Language::Cxx || m.standard < 23)) {
            return fail("package `{}` sets `import-std = true`, which needs `package.standard = 23` or newer", name);
        }
        line("# --- {} v{}{}", name, m.version, is_member ? (members_.size() > 1 ? " (member)" : " (root)") : "");
        if (!layout.resources.empty()) {
            line("file(CONFIGURE OUTPUT \"{}/{}/{}\" CONTENT {} @ONLY)", resource_include_dir(name), name,
                 resources::header_name(m.language), cmake_bracket(resources::header(name, m.language, is_member)));
        }
        auto emitted = emit_generators(name, m).and_then([&] {
            return layout.has_library() ? emit_library(name, m, layout, deps, features, is_member) : Result<void>{};
        });
        if (!is_member && tools_.contains(name)) {
            emitted = std::move(emitted).and_then([&] { return emit_tool_binaries(name, m, layout, deps, features); });
        }
        if (is_member) {
            for (const auto* t : layout.of(Target::Kind::Bin)) {
                emitted = std::move(emitted).and_then([&] {
                    return emit_executable(name, m, layout, *t, deps, {}, features);
                });
            }
        }
        return std::move(emitted).transform([&] {
            if (!layout.resources.empty() && layout.has_library()) {
                // Public: the library's headers may use resource_dir() too.
                const auto lib = library_target(name);
                const auto scope = layout.compiles_library() ? "PUBLIC" : "INTERFACE";
                line("target_include_directories({} SYSTEM {} \"$<BUILD_INTERFACE:{}>\")", lib, scope,
                     resource_include_dir(name));
                if (is_member && m.library_kind == LibraryKind::Both && layout.compiles_library()) {
                    line("target_include_directories({}_shared SYSTEM PUBLIC \"$<BUILD_INTERFACE:{}>\")", lib,
                         resource_include_dir(name));
                }
            }
            if (!m.generators.empty() && layout.has_library()) {
                // Generated headers belong to the library's interface.
                const auto lib = library_target(name);
                line("target_include_directories({}{} {} {})", lib, is_member ? "" : " SYSTEM",
                     layout.compiles_library() ? "PUBLIC" : "INTERFACE", build_interface(gen_dir(name)));
                line("add_dependencies({} cx_gen_{})", lib, to_identifier(name));
            }
            emit_build_script(name, m, layout, features);
            line("");
        });
    }

    /** @brief A file `cx build` copies next to a program: from `[[resource]]` of its package or a dependency. */
    struct ProgramResource {
        /** Relative to the program's directory; a dependency's files below `<dependency>/`. */
        std::string destination;
        std::filesystem::path source;
        /** The package whose `[[resource]]` it is. */
        std::string package;
    };

    [[nodiscard]] const Manifest& manifest_of(const std::string& name) const {
        if (name == res_.root.name || res_.find(name) == nullptr || !res_.find(name)->manifest) {
            return res_.root;
        }
        return *res_.find(name)->manifest;
    }

    /** The cx packages `start` needs, directly or not (`skip` left out), sorted. */
    [[nodiscard]] std::set<std::string> dependency_closure(std::vector<std::string> start,
                                                           const std::string& skip) const {
        std::set<std::string> out;
        while (!start.empty()) {
            const auto dep = start.back();
            start.pop_back();
            const auto* pkg = res_.find(dep);
            if (dep == skip || pkg == nullptr || pkg->kind != ResolvedPackage::Kind::Native ||
                !out.insert(dep).second) {
                continue;
            }
            start.insert(start.end(), pkg->dependencies.begin(), pkg->dependencies.end());
        }
        return out;
    }

    /**
     * What goes next to a member's program `t`: its package's `[[resource]]` entries that
     * apply to it, and every resource of the cx packages it links: a workspace member's next to
     * the program too (its header looks there), a dependency's below `<dependency>/`.
     */
    [[nodiscard]] std::vector<ProgramResource> program_resources(const std::string& name, const Target& t,
                                                                 const std::vector<std::string>& deps,
                                                                 const std::vector<std::string>& dev_deps) const {
        std::vector<ProgramResource> out;
        const auto& m = manifest_of(name);
        for (const auto& r : layout_of(name).resources) {
            if (resource_applies(m.resources[r.entry], t)) {
                out.push_back({.destination = r.destination, .source = r.source, .package = name});
            }
        }
        auto start = deps;
        if (t.kind != Target::Kind::Bin) {
            start.insert(start.end(), dev_deps.begin(), dev_deps.end());
        }
        for (const auto& dep : dependency_closure(std::move(start), name)) {
            const auto layout = layouts_.find(dep);
            if (layout == layouts_.end()) {
                continue;
            }
            for (const auto& r : layout->second.resources) {
                out.push_back({.destination = is_member(dep) ? r.destination : dep + "/" + r.destination,
                               .source = r.source,
                               .package = dep});
            }
        }
        return out;
    }

    /** The directory a program is built into, as CMake names it. */
    static std::string program_dir(Target::Kind kind) {
        switch (kind) {
        case Target::Kind::Bin: return "${CX_OUTPUT_DIR}";
        case Target::Kind::Example: return "${CX_OUTPUT_DIR}/examples";
        case Target::Kind::Bench: return "${CX_OUTPUT_DIR}/benches";
        case Target::Kind::Fuzz: return "${CX_OUTPUT_DIR}/fuzz";
        case Target::Kind::Test: return "${CMAKE_BINARY_DIR}";
        }
        return "${CX_OUTPUT_DIR}";
    }

    /**
     * `[[resource]]`: one copy step per directory with programs, which every program there
     * depends on. It runs when a resource changes (the files are its DEPENDS), copies only what
     * differs, and never relinks a program. The file list is a script, so no command line grows
     * with it.
     */
    Result<void> emit_resources() {
        struct Dir {
            std::map<std::string, ProgramResource> files; // by destination
            std::vector<std::string> programs;
        };
        std::map<std::string, Dir> dirs;
        const auto add_member = [&](const std::string& name, const std::vector<std::string>& deps,
                                    const std::vector<std::string>& dev_deps,
                                    const std::vector<std::string>& features) -> Result<void> {
            for (const auto& t : layout_of(name).targets) {
                if (!features_enabled(t, features)) {
                    continue;
                }
                const auto files = program_resources(name, t, deps, dev_deps);
                if (files.empty()) {
                    continue;
                }
                auto& dir = dirs[program_dir(t.kind)];
                for (const auto& file : files) {
                    const auto [it, added] = dir.files.emplace(file.destination, file);
                    if (!added && it->second.source != file.source) {
                        return fail("`[[resource]]` of `{}` and of `{}` both put a file at `{}` next to the programs "
                                    "(`{}` and `{}`); change one entry's `to`",
                                    it->second.package, file.package, file.destination,
                                    it->second.source.generic_string(), file.source.generic_string());
                    }
                }
                dir.programs.push_back(executable_target(name, t));
            }
            return {};
        };
        if (res_.root.is_workspace_resolution()) {
            for (const auto& pkg : res_.packages) {
                if (!is_member(pkg.name)) {
                    continue;
                }
                std::vector<std::string> dev;
                for (const auto& d : pkg.manifest->dev_dependencies) {
                    if (res_.find(d.name) != nullptr) {
                        dev.push_back(d.name);
                    }
                }
                if (auto added = add_member(pkg.name, pkg.dependencies, dev, pkg.features); !added) {
                    return forward_error(added);
                }
            }
        } else if (auto added = add_member(res_.root.name, res_.root_dependencies, res_.root_dev_dependencies,
                                           res_.root_features);
                   !added) {
            return forward_error(added);
        }
        if (dirs.empty()) {
            return {};
        }
        line("# --- [[resource]]: copied next to the programs whenever one changes");
        std::size_t n = 0;
        for (const auto& [dir, entry] : dirs) {
            ++n;
            const auto script = std::format("${{CMAKE_BINARY_DIR}}/cx_resources/copy-{}.cmake", n);
            const auto stamp = std::format("${{CMAKE_BINARY_DIR}}/cx_resources/copy-{}.stamp", n);
            const auto unquoted = [](std::string_view text) {
                auto quoted = q(text);
                return quoted.substr(1, quoted.size() - 2);
            };
            std::string body = "# Generated by cx: copies resources into `dir` (-Ddir=...).\n";
            std::set<std::string> made;
            for (const auto& [destination, file] : entry.files) {
                const auto parent = std::filesystem::path{destination}.parent_path().generic_string();
                if (!parent.empty() && made.insert(parent).second) {
                    body += std::format("file(MAKE_DIRECTORY \"${{dir}}/{}\")\n", unquoted(parent));
                }
                body += std::format("file(COPY_FILE {} \"${{dir}}/{}\" ONLY_IF_DIFFERENT)\n", q(file.source),
                                    unquoted(destination));
            }
            line("file(CONFIGURE OUTPUT \"{}\" CONTENT {} @ONLY)", script, cmake_bracket(body));
            line("add_custom_command(OUTPUT \"{}\"", stamp);
            line("  COMMAND \"${{CMAKE_COMMAND}}\" \"-Ddir={}\" -P \"{}\"", dir, script);
            line("  COMMAND \"${{CMAKE_COMMAND}}\" -E touch \"{}\"", stamp);
            line("  DEPENDS \"{}\"", script);
            for (const auto& [destination, file] : entry.files) {
                line("    {}", q(file.source));
            }
            line("  COMMENT \"Copying resources to {}\"", dir);
            line("  VERBATIM)");
            line("add_custom_target(cx_resources_{} DEPENDS \"{}\")", n, stamp);
            for (const auto& program : entry.programs) {
                line("if(TARGET {0})\n  add_dependencies({0} cx_resources_{1})\nendif()", program, n);
            }
        }
        line("");
        return {};
    }

    /** `cx install`: the resources the installed binaries read, into `<prefix>/share/<package>/`. */
    void emit_resource_install(const std::string& name, const Manifest& m, const std::vector<std::string>& deps,
                               const std::vector<const Target*>& bins) {
        std::vector<std::pair<std::string, const ResourceFile*>> files; // (package, file)
        for (const auto& r : layout_of(name).resources) {
            if (std::ranges::any_of(bins,
                                    [&](const Target* t) { return resource_applies(m.resources[r.entry], *t); })) {
                files.emplace_back(name, &r);
            }
        }
        for (const auto& dep : dependency_closure(deps, name)) {
            if (const auto layout = layouts_.find(dep); layout != layouts_.end()) {
                for (const auto& r : layout->second.resources) {
                    files.emplace_back(dep, &r);
                }
            }
        }
        for (const auto& [package, file] : files) {
            if (!installed_resources_.insert({package, file->destination}).second) {
                continue;
            }
            const auto parent = std::filesystem::path{file->destination}.parent_path().generic_string();
            const auto destination = q(std::format("{}{}", package, parent.empty() ? "" : "/" + parent));
            line("install(FILES {} DESTINATION \"${{CMAKE_INSTALL_DATADIR}}/{} COMPONENT bin)", q(file->source),
                 destination.substr(1));
        }
    }

    /** Where a package's `<name>/resources.h(pp)` is generated. */
    static std::string resource_include_dir(const std::string& name) {
        return std::format("${{CMAKE_BINARY_DIR}}/cx_resources/{}", to_identifier(name));
    }

    [[nodiscard]] std::filesystem::path gen_dir(const std::string& name) const {
        return generated_dir(res_.root.target_dir(), name);
    }

    /// `[[generate]]`: one custom command each. Its tool must be in PATH
    /// (or a file of the package), checked when CMake configures.
    /// A build-dependency's binaries, outside the default build: generators
    /// that run them depend on them, so they are built when needed.
    Result<void> emit_tool_binaries(const std::string& name, const Manifest& m, const PackageLayout& layout,
                                    const std::vector<std::string>& deps, const std::vector<std::string>& features) {
        const auto bins = layout.of(Target::Kind::Bin);
        if (bins.empty()) {
            return fail("`{}` is a build-dependency, but it has no binaries (`src/main.*`, `src/bin/` or `[[bin]]`)",
                        name);
        }
        for (const auto* t : bins) {
            const auto target = executable_target(name, *t);
            line("add_executable({} EXCLUDE_FROM_ALL", target);
            for (const auto& src : t->sources) {
                line("  {}", q(src));
            }
            line(")");
            line("set_target_properties({} PROPERTIES OUTPUT_NAME {} RUNTIME_OUTPUT_DIRECTORY "
                 "\"$<1:${{CMAKE_BINARY_DIR}}/{}/{}>\")",
                 target, q(t->name), kToolsDir, name);
            emit_standards(target, m, "PRIVATE");
            if (m.import_std) {
                line("target_link_libraries({} PRIVATE cx_std)", target);
            }
            if (layout.has_src_dir) {
                line("target_include_directories({} PRIVATE {})", target, q(m.root / "src"));
            }
            if (layout.has_library()) {
                line("target_link_libraries({} PRIVATE {})", target, library_target(name));
            }
            if (auto linked = emit_links(target, "PRIVATE", deps); !linked) {
                return linked;
            }
            emit_features(name, target, "PRIVATE", features);
        }
        return {};
    }

    /// Defines `_cx_bin_<pkg>_<bin>` (the program) and `_cx_bin_dep_<pkg>_<bin>` (the target
    /// to depend on) for `{bin:<pkg>/<bin>}`: a host build's binary when one was passed
    /// (cross builds), else the target built here.
    Result<std::string> bin_variable(const std::string& consumer, const std::string& package,
                                     const std::string& binary) {
        const auto var = std::format("_cx_bin_{}_{}", to_identifier(package), to_identifier(binary));
        if (bin_vars_.contains(var)) {
            return var;
        }
        const auto* pkg = res_.find(package);
        if (pkg == nullptr || pkg->kind != ResolvedPackage::Kind::Native) {
            return fail("`{}` runs `{{bin:{}/{}}}`, but `{}` is not a cx package with binaries", consumer, package,
                        binary, package);
        }
        const auto bins = layout_of(package).of(Target::Kind::Bin);
        const auto found = std::ranges::find_if(bins, [&](const Target* t) { return t->name == binary; });
        if (found == bins.end()) {
            std::string names;
            for (const auto* t : bins) {
                names += (names.empty() ? "" : ", ") + t->name;
            }
            return fail("`{}` runs `{{bin:{}/{}}}`, but `{}` has no binary `{}` (it has: {})", consumer, package,
                        binary, package, binary, names.empty() ? std::string{"none"} : names);
        }
        const auto host = host_bin_variable(package, binary);
        line("if(DEFINED {})", host);
        line("  set({} \"${{{}}}\")", var, host);
        line("  set(_cx_bin_dep_{}_{} \"\")", to_identifier(package), to_identifier(binary));
        line("else()");
        line("  set({} \"$<TARGET_FILE:{}>\")", var, executable_target(package, **found));
        line("  set(_cx_bin_dep_{}_{} {})", to_identifier(package), to_identifier(binary),
             executable_target(package, **found));
        line("endif()");
        bin_vars_.insert(var);
        return var;
    }

    Result<void> emit_generators(const std::string& name, const Manifest& m) {
        if (m.generators.empty()) {
            return {};
        }
        const auto id = to_identifier(name);
        const auto out = gen_dir(name);
        const auto expand = [&](std::string text) {
            for (const auto& [key, value] : {std::pair{std::string{"{out}"}, out.generic_string()},
                                             std::pair{std::string{"{root}"}, m.root.generic_string()}}) {
                for (std::size_t pos = 0; (pos = text.find(key, pos)) != std::string::npos; pos += value.size()) {
                    text.replace(pos, key.size(), value);
                }
            }
            return text;
        };
        line("file(MAKE_DIRECTORY {})", q(out));
        std::vector<std::string> all_outputs;
        // `{bin:pkg/bin}` becomes a variable reference; the generator then depends on the binary.
        std::string bin_depends;
        const auto expand_bins = [&](std::string text) -> Result<std::string> {
            for (const auto& [package, binary] : bin_placeholders(text)) {
                auto var = bin_variable(name, package, binary);
                if (!var) {
                    return forward_error(var);
                }
                const auto placeholder = std::format("{{bin:{}/{}}}", package, binary);
                for (std::size_t pos = 0; (pos = text.find(placeholder, pos)) != std::string::npos;) {
                    const auto ref = std::format("${{{}}}", *var);
                    text.replace(pos, placeholder.size(), ref);
                    pos += ref.size();
                }
                bin_depends += std::format(" ${{_cx_bin_dep_{}_{}}}", to_identifier(package), to_identifier(binary));
            }
            return text;
        };
        for (std::size_t i = 0; i < m.generators.size(); ++i) {
            const auto& g = m.generators[i];
            bin_depends.clear();
            const auto tool = expand(g.command.front());
            const auto tool_var = std::format("_cx_gen_tool_{}_{}", id, i);
            if (!bin_placeholders(tool).empty()) {
                auto program = expand_bins(tool);
                if (!program) {
                    return forward_error(program);
                }
                line("set({} \"{}\")", tool_var, *program);
                line("if(FALSE)"); // the binary is built here or passed in: nothing to look for
            } else if (tool.find('/') != std::string::npos || tool.find('\\') != std::string::npos) {
                const std::filesystem::path given{tool};
                const auto file = given.is_absolute() ? given : m.root / given;
                line("set({} {})", tool_var, q(file));
                line("if(NOT EXISTS \"${{{}}}\")", tool_var);
            } else {
                line("find_program({} NAMES {} NO_CACHE)", tool_var, q(tool));
                line("if(NOT {})", tool_var);
            }
            line("  message(FATAL_ERROR \"cx: the generator `{}` of package '{}' needs `{}`, which was not found. "
                 "Install it (it must be in PATH), or change [[generate]] in {}.\")",
                 tool, name, tool, m.manifest_path().generic_string());
            line("endif()");
            std::string outputs;
            for (const auto& o : g.outputs) {
                const auto file = (out / o).lexically_normal();
                outputs += " " + q(file);
                all_outputs.push_back(file.generic_string());
            }
            std::string args;
            for (std::size_t k = 1; k < g.command.size(); ++k) {
                auto arg = expand_bins(expand(g.command[k]));
                if (!arg) {
                    return forward_error(arg);
                }
                // Variable references stay unescaped, so CMake expands them.
                args += bin_placeholders(g.command[k]).empty() ? " " + q(*arg) : " \"" + *arg + "\"";
            }
            std::string depends;
            for (const auto& input : build_model::generator_inputs(m, g.inputs)) {
                depends += " " + q(input);
            }
            const auto comment = std::format("Generating {} for {}", g.outputs.front(), name);
            line("add_custom_command(OUTPUT{} COMMAND \"${{{}}}\"{} DEPENDS{}{} WORKING_DIRECTORY {} COMMENT {} VERBATIM)",
                 outputs, tool_var, args, depends, bin_depends, q(m.root), q(comment));
        }
        line("add_custom_target(cx_gen_{} DEPENDS{})", id, join_quoted(all_outputs));
        line("add_dependencies({} cx_gen_{})", kCheckTarget, id);
        return {};
    }

    /// `build.cmake`: included after the package's targets, with a small,
    /// documented set of variables. Anything else it uses is unsupported.
    void emit_build_script(const std::string& name, const Manifest& m, const PackageLayout& layout,
                           const std::vector<std::string>& features) {
        const auto script = m.root / "build.cmake";
        if (!fs::is_regular_file(script)) {
            return;
        }
        line("# build.cmake of {}", name);
        line("set(CX_PACKAGE_NAME {})", q(name));
        line("set(CX_PACKAGE_DIR {})", q(m.root));
        line("set(CX_LIB_TARGET {})", layout.has_library() ? library_target(name) : std::string{"\"\""});
        line("set(CX_GEN_DIR {})", q(gen_dir(name)));
        line("file(MAKE_DIRECTORY \"${{CX_GEN_DIR}}\")");
        line("set(CX_FEATURES{})", join_quoted(features));
        std::vector<std::string> feature_vars;
        for (const auto& f : features) {
            auto var = "CX_FEATURE_" + upper(f);
            std::ranges::replace(var, '-', '_');
            std::ranges::replace(var, '+', '_');
            feature_vars.push_back(var);
            line("set({} ON)", var);
        }
        line("include({})", q(script));
        for (std::string_view v : {"CX_PACKAGE_NAME", "CX_PACKAGE_DIR", "CX_LIB_TARGET", "CX_GEN_DIR", "CX_FEATURES"}) {
            line("unset({})", v);
        }
        for (const auto& v : feature_vars) {
            line("unset({})", v);
        }
    }

    /// Examples, benches and tests of a member, which may also use its dev-dependencies.
    Result<void> emit_extras(const std::string& name, const Manifest& m, const std::vector<std::string>& deps,
                             const std::vector<std::string>& dev_deps, const std::vector<std::string>& features) {
        const auto& layout = layout_of(name);
        Result<void> emitted;
        bool any = false;
        for (const auto& t : layout.targets) {
            if (t.kind == Target::Kind::Bin) {
                continue;
            }
            if (!any) {
                line("# --- {}: examples, benches, tests and fuzz targets", name);
                any = true;
            }
            emitted = std::move(emitted).and_then([&] {
                return emit_executable(name, m, layout, t, deps, dev_deps, features);
            });
        }
        return std::move(emitted).transform([&] {
            if (any) {
                line("");
            }
        });
    }

    /// The ctest name of a test: its file stem, prefixed with the member in a workspace.
    [[nodiscard]] std::string test_name(const std::string& package, const Target& t) const {
        return members_.size() > 1 ? package_file_name(package) + "/" + t.name : t.name;
    }

    [[nodiscard]] std::string executable_target(const std::string& package, const Target& t) const {
        return cx::executable_target(package, t, members_.size() > 1);
    }
};

} // namespace

std::string generator_target(std::string_view package) {
    return "cx_gen_" + to_identifier(package);
}

std::string feature_macro(std::string_view package, std::string_view feature) {
    std::string id = "CX_FEATURE_";
    const auto append = [&](std::string_view text) {
        for (char c : text) {
            id += (c == '-' || c == '+' || c == '/') ? '_'
                                                     : static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }
    };
    append(package);
    id += '_';
    append(feature);
    return id;
}

std::string library_target(std::string_view package_name) {
    return "cx_" + to_identifier(package_name);
}

std::string binary_target(std::string_view package_name) {
    return "cx_" + to_identifier(package_name) + "_bin";
}

std::string executable_target(std::string_view package, const Target& t, bool qualify_tests) {
    const auto id = to_identifier(package);
    const auto tid = to_identifier(t.name);
    switch (t.kind) {
    case Target::Kind::Bin: return t.is_main ? binary_target(package) : std::format("cx_{}_bin_{}", id, tid);
    case Target::Kind::Example: return std::format("cx_{}_example_{}", id, tid);
    case Target::Kind::Bench: return std::format("cx_{}_bench_{}", id, tid);
    case Target::Kind::Fuzz: return std::format("cx_{}_fuzz_{}", id, tid);
    case Target::Kind::Test:
        return qualify_tests ? std::format("cx_test_{}_{}", id, tid) : std::format("cx_test_{}", tid);
    }
    return {};
}

Result<std::string> generate_cmake(const Resolution& resolution) {
    return build_model::scan_layouts(resolution).and_then([&](std::map<std::string, PackageLayout> layouts) {
        return Generator{resolution, std::move(layouts)}.run();
    });
}

Result<std::string> generate_external_cmake(const Resolution& resolution) {
    return build_model::scan_layouts(resolution).and_then([&](std::map<std::string, PackageLayout> layouts) {
        return Generator{resolution, std::move(layouts), false, false, true}.run();
    });
}

Result<std::string> generate_host_cmake(const Resolution& resolution) {
    return build_model::scan_layouts(resolution).and_then([&](std::map<std::string, PackageLayout> layouts) {
        return Generator{resolution, std::move(layouts), true}.run();
    });
}

Result<std::string> generate_provider_cmake(const Resolution& resolution) {
    return build_model::scan_layouts(resolution, false).and_then([&](std::map<std::string, PackageLayout> layouts) {
        return Generator{resolution, std::move(layouts), false, true}.run();
    });
}

std::string host_bin_variable(std::string_view package, std::string_view binary) {
    return std::format("CX_HOST_BIN_{}_{}", upper(to_identifier(package)), upper(to_identifier(binary)));
}

std::string_view test_cases_script() { return kTestCaseScript; }

std::vector<std::string> build_tools(const Resolution& resolution) {
    std::set<std::string> out{resolution.root_build_dependencies.begin(), resolution.root_build_dependencies.end()};
    for (const auto& pkg : resolution.packages) {
        out.insert(pkg.build_dependencies.begin(), pkg.build_dependencies.end());
    }
    return {out.begin(), out.end()};
}

} // namespace cx
