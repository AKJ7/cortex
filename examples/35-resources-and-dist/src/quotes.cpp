#include "quotes.hpp"

#include <fstream>

std::optional<std::string> first_line(const std::filesystem::path &file) {
    std::ifstream in{file};
    std::string line;
    if (!in || !std::getline(in, line)) {
        return std::nullopt;
    }
    return line;
}
