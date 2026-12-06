#include "squeeze/squeeze.hpp"

namespace squeeze {

std::optional<std::string> compress(std::string_view text, Level level) {
    auto size = compressBound(static_cast<uLong>(text.size()));
    std::string out(size, '\0');
    if (compress2(reinterpret_cast<Bytef *>(out.data()), &size, reinterpret_cast<const Bytef *>(text.data()),
                  static_cast<uLong>(text.size()), level) != Z_OK) {
        return std::nullopt;
    }
    out.resize(size);
    return out;
}

std::optional<std::string> decompress(std::string_view data, std::size_t original_size) {
    auto size = static_cast<uLongf>(original_size);
    std::string out(original_size, '\0');
    if (uncompress(reinterpret_cast<Bytef *>(out.data()), &size, reinterpret_cast<const Bytef *>(data.data()),
                   static_cast<uLong>(data.size())) != Z_OK ||
        size != original_size) {
        return std::nullopt;
    }
    return out;
}

} // namespace squeeze
