#include <pathkit/pathkit.hpp>

namespace pathkit {

std::string join(const std::vector<std::string> &parts) {
    std::string result;
    for (const auto &part : parts) {
        if (!result.empty()) {
            result += separator();
        }
        result += part;
    }
    return result;
}

} // namespace pathkit
