vcpkg_download_distfile(ARCHIVE
    URLS "http://127.0.0.1:8000/hue-${VERSION}.tar.gz"
    FILENAME "hue-${VERSION}.tar.gz"
    SHA512 24855fb16327d1c650e94750326786c4b6409b681229d110110ae70f290653d197783409f8802a80262b8fad6699d018c550fa1e9e1b6806b45d00a25f792af4
)
vcpkg_extract_source_archive(SOURCE_PATH ARCHIVE "${ARCHIVE}")
vcpkg_cmake_configure(SOURCE_PATH "${SOURCE_PATH}")
vcpkg_cmake_install()
