#include <print>

int main() {
#ifdef NDEBUG
    constexpr const char *checks = "assertions off";
#else
    constexpr const char *checks = "assertions on";
#endif
#ifdef FAST_PATH
    constexpr const char *path = ", fast path";
#else
    constexpr const char *path = "";
#endif
    std::println("{}: {}{}", APP_NAME, checks, path);
}
