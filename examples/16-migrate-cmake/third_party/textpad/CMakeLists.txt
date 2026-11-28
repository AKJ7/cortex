# A small vendored library with its own CMake build. It knows nothing about cx.
cmake_minimum_required(VERSION 3.16)
project(textpad LANGUAGES CXX)

add_library(textpad src/textpad.cpp)
add_library(textpad::textpad ALIAS textpad)
target_include_directories(textpad PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(textpad PUBLIC cxx_std_17)
