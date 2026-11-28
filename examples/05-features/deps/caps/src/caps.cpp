#include <caps/caps.hpp>

#include <cctype>

namespace caps {

std::string upper(std::string_view text) {
    std::string out{text};
    for (char &c : out) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}

} // namespace caps
