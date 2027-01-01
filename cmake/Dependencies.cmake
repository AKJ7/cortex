# Third-party dependencies of cx, fetched and built by CMake (see CLAUDE.md).
# Each one is pinned to a release archive and its SHA-256: mbedTLS release
# archives contain generated sources that its git tags lack, and an archive with
# a hash is at least as strict a pin as a git tag.

include(FetchContent)

# --- mbedTLS: TLS for libcurl (not on Windows, which has Schannel) ------------
if(NOT WIN32)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
set(DISABLE_PACKAGE_CONFIG_AND_INSTALL ON CACHE BOOL "" FORCE)

FetchContent_Declare(mbedtls
    URL https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.8/mbedtls-3.6.8.tar.bz2
    URL_HASH SHA256=bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b
    DOWNLOAD_EXTRACT_TIMESTAMP ON
    EXCLUDE_FROM_ALL
    SYSTEM)
FetchContent_MakeAvailable(mbedtls)
endif()

# --- libcurl: HTTP(S) client for registries -----------------------------------
# Only what cx uses: HTTP/1.1 over TLS. No compression, IDN, HTTP/2, tools or docs.
set(BUILD_SHARED_LIBS OFF)
set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
set(BUILD_CURL_EXE OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_LIBCURL_DOCS OFF CACHE BOOL "" FORCE)
set(BUILD_MISC_DOCS OFF CACHE BOOL "" FORCE)
set(ENABLE_CURL_MANUAL OFF CACHE BOOL "" FORCE)
set(CURL_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
foreach(protocol DICT FILE FTP GOPHER IMAP LDAP LDAPS MQTT POP3 IPFS RTSP SMTP WEBSOCKETS TELNET TFTP)
    set(CURL_DISABLE_${protocol} ON CACHE BOOL "" FORCE)
endforeach()
set(CURL_USE_OPENSSL OFF CACHE BOOL "" FORCE)
if(WIN32)
    # Windows' own TLS, with the system certificate store.
    set(CURL_USE_SCHANNEL ON CACHE BOOL "" FORCE)
    set(CURL_USE_MBEDTLS OFF CACHE BOOL "" FORCE)
else()
    set(CURL_USE_MBEDTLS ON CACHE BOOL "" FORCE)
endif()
set(CURL_ZLIB OFF CACHE STRING "" FORCE)
set(CURL_BROTLI OFF CACHE STRING "" FORCE)
set(CURL_ZSTD OFF CACHE STRING "" FORCE)
set(USE_NGHTTP2 OFF CACHE BOOL "" FORCE)
set(USE_LIBIDN2 OFF CACHE BOOL "" FORCE)
set(CURL_USE_LIBPSL OFF CACHE BOOL "" FORCE)
set(CURL_USE_LIBSSH2 OFF CACHE BOOL "" FORCE)
set(CURL_USE_PKGCONFIG OFF CACHE BOOL "" FORCE)
set(CURL_USE_CMAKECONFIG OFF CACHE BOOL "" FORCE)
set(ENABLE_UNIX_SOCKETS OFF CACHE BOOL "" FORCE)
if(NOT WIN32)
    # Point curl's FindMbedTLS at the targets built above instead of searching the system.
    set(MBEDTLS_INCLUDE_DIR "${mbedtls_SOURCE_DIR}/include" CACHE PATH "" FORCE)
    set(MBEDTLS_LIBRARY mbedtls CACHE STRING "" FORCE)
    set(MBEDX509_LIBRARY mbedx509 CACHE STRING "" FORCE)
    set(MBEDCRYPTO_LIBRARY mbedcrypto CACHE STRING "" FORCE)
endif()

FetchContent_Declare(curl
    URL https://github.com/curl/curl/releases/download/curl-8_23_0/curl-8.23.0.tar.xz
    URL_HASH SHA256=8dadd7d2536a314f982ad05a651b713f426bf7d02cc2c76cffb9796f2218e6c5
    DOWNLOAD_EXTRACT_TIMESTAMP ON
    EXCLUDE_FROM_ALL
    SYSTEM)
FetchContent_MakeAvailable(curl)

# --- Monocypher: Ed25519 signatures for signed registry indexes ---------------
# Only its optional Ed25519 module (RFC 8032, with SHA-512) and the core it needs.
# Monocypher has no CMake build of its own, so cx compiles the two files.
FetchContent_Declare(monocypher
    URL https://github.com/LoupVaillant/Monocypher/releases/download/4.0.2/monocypher-4.0.2.tar.gz
    URL_HASH SHA256=38d07179738c0c90677dba3ceb7a7b8496bcfea758ba1a53e803fed30ae0879c
    DOWNLOAD_EXTRACT_TIMESTAMP ON
    EXCLUDE_FROM_ALL
    SYSTEM)
FetchContent_MakeAvailable(monocypher)
add_library(cx_monocypher STATIC EXCLUDE_FROM_ALL
    "${monocypher_SOURCE_DIR}/src/monocypher.c"
    "${monocypher_SOURCE_DIR}/src/optional/monocypher-ed25519.c")
target_include_directories(cx_monocypher SYSTEM PUBLIC
    "${monocypher_SOURCE_DIR}/src"
    "${monocypher_SOURCE_DIR}/src/optional")
set_target_properties(cx_monocypher PROPERTIES C_STANDARD 99 POSITION_INDEPENDENT_CODE ON)

# --- miette: source snippets in error messages ---------------------------------
# With `result`, which its headers use. `result` comes first: miette's own CMakeLists.txt would
# otherwise look for an installed copy, or fetch it from a git tag.
set(RESULT_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(result
    URL https://github.com/AKJ7/result/archive/refs/tags/v1.6.0.tar.gz
    URL_HASH SHA256=0c508507df2202a8c1eb4b32b92cb2992d49e54abda880795491a8e9fc9e3c03
    DOWNLOAD_EXTRACT_TIMESTAMP ON
    EXCLUDE_FROM_ALL
    SYSTEM)
FetchContent_MakeAvailable(result)
set(MIETTE_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(miette
    URL https://github.com/AKJ7/miette/archive/refs/tags/v2.0.0.tar.gz
    URL_HASH SHA256=2a0ed5e90eb182d898fac22d4c5f9faca9c93aa94bd7e6016ee6e02bbb0c313f
    DOWNLOAD_EXTRACT_TIMESTAMP ON
    EXCLUDE_FROM_ALL
    SYSTEM)
FetchContent_MakeAvailable(miette)

# --- cx_crypto: mbedTLS's RSA for cx's own code (trusted publishing) ----------
# An interface target, so cx.toml can name it on every platform: on Windows, where
# mbedTLS isn't built, it is empty and CX_HAVE_MBEDTLS is unset.
add_library(cx_crypto INTERFACE)
if(MSVC)
    # cx's sources are UTF-8, and cli.cpp needs more sections than an object file may have by
    # default. CMakeLists.txt sets both too; this is how `cx build` of cortex gets them.
    target_compile_options(cx_crypto INTERFACE /utf-8 /bigobj)
endif()
if(NOT WIN32)
    target_link_libraries(cx_crypto INTERFACE mbedcrypto)
    target_compile_definitions(cx_crypto INTERFACE CX_HAVE_MBEDTLS=1)
endif()
