#include "build_info.hpp"

std::string checks() {
#ifdef NDEBUG
    return "assertions off";
#else
    return "assertions on";
#endif
}
