#include <print>
#include <string>

#if CX_FEATURE_GREETER_SHOUT
#include <caps/caps.hpp>
#endif

int main() {
    std::string text = "Hello, world";
#if CX_FEATURE_GREETER_SHOUT
    text = caps::upper(text);
#endif
#if CX_FEATURE_GREETER_EXCLAIM
    text += "!";
#endif
    std::println("{}", text);
}
