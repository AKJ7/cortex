vcpkg_download_distfile(ARCHIVE
    URLS "http://127.0.0.1:8000/slug-${VERSION}.tar.gz"
    FILENAME "slug-${VERSION}.tar.gz"
    SHA512 9610c5e7efd176de6e731bc8c51158828427eab2d98df724728b5fe60683587670e17184388f3a8a261e6caac098b6d3bc14260484dd6787e0376cabf80c0e91
)
vcpkg_extract_source_archive(SOURCE_PATH ARCHIVE "${ARCHIVE}")
vcpkg_cmake_configure(SOURCE_PATH "${SOURCE_PATH}" OPTIONS -DSLUG_BUILD_TOOLS=OFF)
vcpkg_cmake_install()
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
