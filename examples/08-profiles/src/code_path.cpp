#include "build_info.hpp"

std::string code_path() {
#ifdef FAST_PATH
    return ", fast path";
#else
    return "";
#endif
}
