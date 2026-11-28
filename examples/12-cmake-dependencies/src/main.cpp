#include <cmake_deps/cmake_deps.hpp>

#include <fmt/format.h>

int main(int argc, char **argv) {
    fmt::print("{}\n", cmake_deps::greeting(argc > 1 ? argv[1] : "Ada"));
}
