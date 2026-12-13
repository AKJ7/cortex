#include <wordfreq/wordfreq.hpp>

#include <algorithm>
#include <cctype>
#include <map>

namespace wordfreq {

std::vector<std::pair<std::string, std::size_t>> most_frequent(std::string_view text, std::size_t top) {
    std::map<std::string, std::size_t> counts;
    std::string word;
    const auto flush = [&] {
        if (!word.empty()) {
            ++counts[word];
            word.clear();
        }
    };
    for (const char c : text) {
        if (std::isalnum(static_cast<unsigned char>(c)) == 0) {
            flush();
            continue;
        }
#ifdef CX_FEATURE_WORDFREQ_IGNORE_CASE
        word += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
#else
        word += c;
#endif
    }
    flush();
    std::vector<std::pair<std::string, std::size_t>> out{counts.begin(), counts.end()};
    std::ranges::stable_sort(out, [](const auto &a, const auto &b) { return a.second > b.second; });
    out.resize(std::min(top, out.size()));
    return out;
}

} // namespace wordfreq
