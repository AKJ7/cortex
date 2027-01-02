vcpkg_download_distfile(ARCHIVE
    URLS "http://127.0.0.1:8000/palette-${VERSION}.tar.gz"
    FILENAME "palette-${VERSION}.tar.gz"
    SHA512 9004b5fe3426695825242c37944a5b57a34a475211bf6666a1b81eb7a61bf8c13a84fbacb213bd9b99172b583edb7076cbfd2704ca43a1468a6a7262af101576
)
vcpkg_extract_source_archive(SOURCE_PATH ARCHIVE "${ARCHIVE}")
vcpkg_cmake_configure(SOURCE_PATH "${SOURCE_PATH}")
vcpkg_cmake_install()
