# The toolchain file of cx's Windows release build (CMAKE_TOOLCHAIN_FILE, see release.yml):
# the static MSVC runtime, so cx.exe needs no Visual C++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded" CACHE STRING "" FORCE)
