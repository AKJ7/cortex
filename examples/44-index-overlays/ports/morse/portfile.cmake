vcpkg_download_distfile(ARCHIVE
    URLS "http://127.0.0.1:8000/morse-${VERSION}.tar.gz"
    FILENAME "morse-${VERSION}.tar.gz"
    SHA512 6193b819db843d7a175c8b12e9cec7a66e89f2ab405d7b64b7f77a870e7f2e66a64e164ba3a7b2520c78beb89beda8f6b84537cfc9599204a05465b3d56b877f
)
vcpkg_extract_source_archive(SOURCE_PATH ARCHIVE "${ARCHIVE}")
vcpkg_cmake_configure(SOURCE_PATH "${SOURCE_PATH}")
vcpkg_cmake_install()
