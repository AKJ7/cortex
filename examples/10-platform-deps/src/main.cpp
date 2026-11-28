// Both dependencies provide the same header; only one of them is built here.
#include <osinfo/osinfo.hpp>

#include <print>

int main() {
    std::println("Running on {}", osinfo::name());
}
