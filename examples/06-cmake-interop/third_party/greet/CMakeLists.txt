# An ordinary CMake library, as found in many projects. It knows nothing about cx.
cmake_minimum_required(VERSION 3.16)
project(greet LANGUAGES C)

option(GREET_LOUD "Shout the greeting" OFF)

add_library(greet src/greet.c)
add_library(greet::greet ALIAS greet)
target_include_directories(greet PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
if(GREET_LOUD)
    target_compile_definitions(greet PRIVATE GREET_LOUD=1)
endif()
