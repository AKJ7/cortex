#include <print>

int main() {
#ifdef CX_FEATURE_READABLE_ERRORS_SHOUT
    std::println("HELLO!");
#else
    std::println("Hello!");
#endif
}
