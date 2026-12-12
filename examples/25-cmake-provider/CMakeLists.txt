# An ordinary CMake project. Its dependencies are declared in cx.toml; with the `cx` preset,
# find_package(textutil) is answered by cx, while find_package(Threads) is CMake's as usual.
cmake_minimum_required(VERSION 3.25)
project(wordfreq VERSION 2.0.0 LANGUAGES CXX)

find_package(textutil REQUIRED)
find_package(Threads REQUIRED)

add_executable(wordfreq src/main.cpp)
target_compile_features(wordfreq PRIVATE cxx_std_23)
target_link_libraries(wordfreq PRIVATE textutil::textutil Threads::Threads)
