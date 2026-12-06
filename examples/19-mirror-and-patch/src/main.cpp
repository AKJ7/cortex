#include <textstats/textstats.hpp>

#include <cstdlib>
#include <print>
#include <vector>

int main(int argc, char **argv) {
    std::vector<double> values;
    for (int i = 1; i < argc; ++i) {
        values.push_back(std::strtod(argv[i], nullptr));
    }
    std::println("mean {}, median {}", textstats::mean(values), textstats::median(values));
}
