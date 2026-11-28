# An ordinary CMake project, written before cx existed. `cx init --from CMakeLists.txt`
# drafted the cx.toml next to it; this file still builds the project with CMake alone.
cmake_minimum_required(VERSION 3.20)
project(tempconv VERSION 2.1 DESCRIPTION "Converts temperatures between Celsius, Fahrenheit and Kelvin"
        LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# A vendored library with its own CMake build.
add_subdirectory(third_party/textpad)

add_library(tempconv_core src/convert.cpp src/parse.cpp)
target_include_directories(tempconv_core PUBLIC include)
target_compile_definitions(tempconv_core PUBLIC TEMPCONV_DECIMALS=1)

add_executable(tempconv src/main.cpp)
target_link_libraries(tempconv PRIVATE tempconv_core textpad::textpad)

include(CTest)
if(BUILD_TESTING)
    add_executable(test_convert tests/test_convert.cpp)
    target_link_libraries(test_convert PRIVATE tempconv_core)
    add_test(NAME test_convert COMMAND test_convert)
endif()
