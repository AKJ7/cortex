vcpkg_download_distfile(ARCHIVE
    URLS "http://127.0.0.1:8000/rot13-${VERSION}.tar.gz"
    FILENAME "rot13-${VERSION}.tar.gz"
    SHA512 50ed853dd4c0e583e287288a71080987c9b91fb2f89f255a0b9290ea25e2f164fe78236e4807e78043312ca1486b6d53f202924a5f400c8d7d18c6a13cd29b5f
)
vcpkg_extract_source_archive(SOURCE_PATH ARCHIVE "${ARCHIVE}")
vcpkg_cmake_configure(SOURCE_PATH "${SOURCE_PATH}")
vcpkg_cmake_install()
