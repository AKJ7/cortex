// The `/` becomes a directory in includes, `::` in namespaces and `_` in macros.
#include <acme/text/text.hpp>
#include <text/text.hpp>

#ifdef CX_FEATURE_SCOPED_PACKAGES_FRAME
#include <acme/frame/frame.hpp>
#endif

#include <format>
#include <print>
#include <string>

int main(int argc, char **argv) {
    std::string input;
    for (int i = 1; i < argc; ++i) {
        input += (i > 1 ? " " : "") + std::string{argv[i]};
    }
#ifdef CX_FEATURE_ACME_TEXT_TITLE
    const auto shown = acme::text::title(input);
#else
    const auto shown = acme::text::upper(input);
#endif
    auto line = std::format("{} ({} words)", shown, ::text::count_words(input));
#ifdef CX_FEATURE_SCOPED_PACKAGES_FRAME
    line = acme::frame::framed(line);
#endif
    std::println("{}", line);
}
