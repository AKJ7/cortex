// cx compiles every file in src/, so a platform's file guards its whole content.
#ifndef _WIN32

#include <pathkit/pathkit.hpp>

#include <cstdlib>

namespace pathkit {

char separator() {
    return '/';
}

std::string temp_directory() {
    const char *directory = std::getenv("TMPDIR");
    return directory != nullptr ? directory : "/tmp";
}

} // namespace pathkit

#endif
