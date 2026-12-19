#include "quotes.hpp"

#include <quotes/resources.hpp>

#include <cstdlib>
#include <print>
#include <string>
#include <string_view>

int main(int argc, char **argv) {
    std::string topic = QUOTES_DEFAULT_TOPIC;
    if (argc == 3 && std::string_view{argv[1]} == "--topic") {
        topic = argv[2];
    }
    const auto file = quotes::resource_dir() / "data" / (topic + ".txt");
    const auto quote = first_line(file);
    if (!quote) {
        std::println(stderr, "no quotes about {} ({})", topic, file.string());
        return EXIT_FAILURE;
    }
    std::println("{}", *quote);
    return EXIT_SUCCESS;
}
