# cx, CMake, Ninja and a managed Clang, for CI systems other than GitHub Actions:
#
#   docker run --rm -v "$PWD:/src" -w /src ghcr.io/akj7/cx cx build
#
# The build context is a directory with this file and the release's two Linux archives
# (cx-<version>-linux-x86_64.tar.gz and cx-<version>-linux-aarch64.tar.gz); the release
# workflow builds it for both architectures. cx itself is the static release binary.
FROM debian:trixie-slim

ARG TARGETARCH
ARG CX_VERSION
ARG CLANG=clang@22

# CMake, Ninja and git from Debian, so cx never downloads them; the C library and libstdc++
# headers the managed Clang compiles against.
RUN apt-get update \
 && apt-get install -y --no-install-recommends ca-certificates git cmake ninja-build make pkg-config \
        libc6-dev libstdc++-14-dev binutils xz-utils \
 && rm -rf /var/lib/apt/lists/*

COPY cx-${CX_VERSION}-linux-*.tar.gz /tmp/cx/
RUN case "${TARGETARCH}" in \
        amd64) platform=linux-x86_64 ;; \
        arm64) platform=linux-aarch64 ;; \
        *) echo "no cx release for ${TARGETARCH}" >&2; exit 1 ;; \
    esac \
 && tar -xzf "/tmp/cx/cx-${CX_VERSION}-${platform}.tar.gz" -C /tmp/cx \
 && install -m755 "/tmp/cx/cx-${CX_VERSION}-${platform}/cx" "/tmp/cx/cx-${CX_VERSION}-${platform}/cx-registry" /usr/local/bin/ \
 && mkdir -p /usr/local/share/cx /usr/local/share/man/man1 \
 && cp "/tmp/cx/cx-${CX_VERSION}-${platform}"/share/man/man1/*.1 /usr/local/share/man/man1/ \
 && printf '%s\n' 'the Docker image ghcr.io/akj7/cx (pull a newer tag)' > /usr/local/share/cx/install-channel \
 && rm -rf /tmp/cx \
 && cx --version

# The managed Clang lives in cx's cache, which is outside the home directory so any user
# can use it. CC and CXX point at it; unset them to use another compiler.
ENV CX_HOME=/opt/cx
RUN cx toolchain install "${CLANG}" \
 && for tool in clang clang++; do ln -s "$(ls -d /opt/cx/toolchains/clang-*/bin/${tool} | sort | tail -n 1)" "/usr/local/bin/${tool}"; done \
 && chmod -R a+rwX /opt/cx \
 && clang++ --version
ENV CC=clang CXX=clang++

WORKDIR /src
CMD ["cx", "--help"]
