#include <textutil/textutil.hpp>

#include <cctype>

namespace textutil {

std::vector<std::string> words(std::string_view text) {
    std::vector<std::string> out;
    std::string word;
    for (const char c : text) {
        if (std::isalpha(static_cast<unsigned char>(c))) {
#ifdef CX_FEATURE_TEXTUTIL_LOWERCASE
            word += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
#else
            word += c;
#endif
        } else if (!word.empty()) {
            out.push_back(std::move(word));
            word.clear();
        }
    }
    if (!word.empty()) {
        out.push_back(std::move(word));
    }
    return out;
}

} // namespace textutil
