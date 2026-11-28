#include <osinfo/osinfo.hpp>

#include <sys/utsname.h>

namespace osinfo {

std::string name() {
    utsname info{};
    if (uname(&info) != 0) {
        return "an unknown Unix";
    }
    const std::string system = info.sysname;
    return system == "Darwin" ? "macOS" : system;
}

} // namespace osinfo
