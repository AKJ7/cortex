#include <pathkit/pathkit.hpp>

#include <iostream>

int main() {
#ifdef _WIN32
    const std::string expected = "a\\b";
#else
    const std::string expected = "a/b";
#endif
    if (pathkit::join({"a", "b"}) != expected || !pathkit::join({}).empty()) {
        std::cerr << "join() is wrong\n";
        return 1;
    }
    if (pathkit::temp_directory().empty()) {
        std::cerr << "no temporary directory\n";
        return 1;
    }
}
