# cx's third-party dependencies as a project of their own, so that `cx build` of
# cortex (see cx.toml) adds them as a plain CMake path dependency. It defines the
# same pinned targets as the CMake build: CURL::libcurl, cx_monocypher and
# miette::miette.
cmake_minimum_required(VERSION 3.28)
project(cx_dependencies LANGUAGES C CXX)

include("${CMAKE_CURRENT_LIST_DIR}/../Dependencies.cmake")
