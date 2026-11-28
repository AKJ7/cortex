#include <textpad/textpad.hpp>

namespace textpad {

std::string right(std::string_view text, std::size_t width) {
    std::string out;
    if (text.size() < width) {
        out.append(width - text.size(), ' ');
    }
    out.append(text);
    return out;
}

} // namespace textpad
