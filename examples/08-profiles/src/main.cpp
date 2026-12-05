#include "build_info.hpp"

#include <print>

int main() {
    std::println("{}: {}{}", APP_NAME, checks(), code_path());
}
