#include <textstats/textstats.hpp>

#include <cctype>

namespace textstats {

Stats count(std::string_view text) {
    Stats stats;
    bool in_word = false;
    for (const char c : text) {
        ++stats.chars;
        if (c == '\n') {
            ++stats.lines;
        }
        const bool space = std::isspace(static_cast<unsigned char>(c)) != 0;
        if (!space && !in_word) {
            ++stats.words;
        }
        in_word = !space;
    }
    return stats;
}

} // namespace textstats
