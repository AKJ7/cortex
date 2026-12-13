#include <tablefmt/tablefmt.hpp>

#include <cstdlib>
#include <print>
#include <string>
#include <vector>

int main(int argc, char **argv) {
    const int count = argc > 1 ? std::atoi(argv[1]) : 5;
    std::vector<std::vector<std::string>> rows{{"n", "n^2"}};
    for (int n = 1; n <= count; ++n) {
        rows.push_back({std::to_string(n), std::to_string(n * n)});
    }
    std::print("{}", tablefmt::render(rows));
}
