#include <logfmt/logfmt.hpp>

#include <format>

#if !defined(CX_FEATURE_LOGFMT_TEXT) && !defined(CX_FEATURE_LOGFMT_JSONW)
#error "logfmt needs an output format: enable the feature `text` or `jsonw`"
#endif

#ifdef CX_FEATURE_LOGFMT_JSONW
#include <jsonw/jsonw.hpp>
#endif

namespace logfmt {

std::string escape(std::string_view message) {
    std::string out;
    out.reserve(message.size());
    for (const char c : message) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            out += std::format("\\u{:04x}", static_cast<unsigned>(c));
        } else {
            out += c;
        }
    }
    return out;
}

std::string line(std::string_view level, std::string_view message) {
#ifdef CX_FEATURE_LOGFMT_JSONW
    return jsonw::object({{"level", escape(level)}, {"message", escape(message)}});
#else
    return std::format("[{}] {}", level, escape(message));
#endif
}

} // namespace logfmt
