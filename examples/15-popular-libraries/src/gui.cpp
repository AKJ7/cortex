#include <popular_libs/popular_libs.hpp>

#ifdef CX_FEATURE_POPULAR_LIBS_GUI
#include <QtGlobal>
#endif

namespace popular_libs {

std::optional<std::string> qt_version() {
#ifdef CX_FEATURE_POPULAR_LIBS_GUI
    return std::string(qVersion());
#else
    return std::nullopt;
#endif
}

} // namespace popular_libs
