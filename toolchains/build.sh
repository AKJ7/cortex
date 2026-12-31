#!/bin/bash
# Builds one toolchain from the sources of sources.txt: build.sh <RECIPE>
#
#   gcc            GCC and binutils for this machine
#   gcc:<TARGET>   a cross GCC: x86_64-linux-musl, aarch64-linux-musl, x86_64-linux-gnu,
#                  aarch64-linux-gnu, armv7-linux-gnueabihf, riscv64-linux-gnu, arm-none-eabi
#                  or riscv64-unknown-elf. A musl target also gives its sysroot for Clang
#
# Runs in the Dockerfile's container (run.sh), in a directory with sources/. The archives go to
# dist/. They are reproducible: the same sources in the same container give the same bytes.
#
# How the compilers differ from a distribution's:
#   - Relocatable: cx unpacks them into its cache. A cross compiler's C library is in
#     <TARGET>/sysroot below it, which GCC and ld find relative to their own programs.
#   - libstdc++ and libgcc are static libraries only, so programs run where the system's
#     libstdc++ is older than the compiler's. They are position-independent, for shared libraries.
set -euo pipefail

recipe="$1"
work="$PWD"
sources="$work/sources"
jobs="${JOBS:-$(nproc)}"
export SOURCE_DATE_EPOCH=1767225600 # 2026-01-01: the archives' and programs' time
export LC_ALL=C TZ=UTC
prefix=/opt/cx-toolchain # never exists: installs use DESTDIR, and cx unpacks elsewhere

target=""
case "$recipe" in
    gcc) ;;
    gcc:*) target="${recipe#gcc:}" ;;
    *) echo "error: unknown recipe $recipe" >&2; exit 2 ;;
esac

version_of() { # <name>: the version in the source archive's file name
    local file
    file="$(basename "$(ls "$sources/$1"-[0-9]*.tar.?z)")"
    file="${file#"$1"-}"
    echo "${file%.tar.?z}"
}
gcc_version="$(version_of gcc)"
machine="$(uname -m)"
platform="linux-$machine"

build="$work/build/${target:-native}"
stage="$build/stage"
root="$stage$prefix" # where `make install` puts things
rm -rf "${build:?}"
mkdir -p "$build" "$stage" "$work/dist"
cd "$build"

unpack() { # <name> [<directory>]
    mkdir -p "${2:-$1}"
    tar -xf "$sources/$1-$(version_of "$1")".tar.?z -C "${2:-$1}" --strip-components=1
}

# -ffile-prefix-map: no build path in the archives.
map="-ffile-prefix-map=$build=."
export CFLAGS="-O2 -g0 $map" CXXFLAGS="-O2 -g0 $map" LDFLAGS="-static-libstdc++ -static-libgcc"
target_flags="-O2 -g0 $map"
# A cross compiler builds its own libraries with what is installed so far.
export PATH="$root/bin:$PATH"

unpack binutils
unpack gcc
unpack gmp gcc/gmp
unpack mpfr gcc/mpfr
unpack mpc gcc/mpc

common=(--prefix="$prefix" --disable-nls --disable-werror --without-zstd)
sysroot=""
gcc_options=("--enable-languages=c,c++" --enable-checking=release --disable-bootstrap
    --enable-shared=lto-plugin --with-pkgversion="cx toolchain" --without-isl
    --disable-libcc1) # only for GDB, which isn't built
binutils_options=(--enable-deterministic-archives --enable-plugins --disable-gdb --disable-gprofng --disable-gold)

case "$target" in
    "")
        # The system's C library, wherever the distribution keeps it, and its /etc/ld.so.conf.
        gcc_options+=(--disable-multilib --enable-multiarch --enable-default-pie --enable-libsanitizer)
        binutils_options+=(--sysconfdir=/etc)
        target_flags+=" -fPIC"
        ;;
    *-linux-*)
        sysroot="$root/$target/sysroot"
        common+=(--target="$target" --with-sysroot="$prefix/$target/sysroot")
        gcc_options+=(--disable-multilib --with-build-sysroot="$sysroot" --enable-default-pie --disable-libsanitizer)
        target_flags+=" -fPIC"
        ;;
    arm-none-eabi)
        common+=(--target="$target")
        gcc_options+=(--with-multilib-list=rmprofile --with-newlib --disable-libssp --disable-threads --disable-tls)
        target_flags="-Os -g0 $map -ffunction-sections -fdata-sections"
        ;;
    riscv64-unknown-elf)
        common+=(--target="$target")
        gcc_options+=(--enable-multilib --with-newlib --disable-libssp --disable-threads --disable-tls
            --with-multilib-generator="rv32imac-ilp32--;rv32imafc-ilp32f--;rv64imac-lp64--;rv64gc-lp64d--"
            --with-cmodel=medany)
        target_flags="-Os -g0 $map -ffunction-sections -fdata-sections -mcmodel=medany"
        ;;
    *) echo "error: no recipe for $target" >&2; exit 2 ;;
esac
case "$target" in
    armv7-*) gcc_options+=(--with-arch=armv7-a --with-fpu=vfpv3-d16 --with-float=hard) ;;
esac
export CFLAGS_FOR_TARGET="$target_flags" CXXFLAGS_FOR_TARGET="$target_flags"

step() { echo; echo "== $*"; }

quiet() { # <log> <command...>: the log's end only when the command fails
    local log="$1"
    shift
    "$@" >> "$log" 2>&1 || { grep -m 3 -B 8 -E 'error:|Error [0-9]' "$log"; echo "---"; tail -n 30 "$log"; exit 1; }
}

step "binutils $(version_of binutils)"
mkdir obj-binutils
(cd obj-binutils
    quiet log ../binutils/configure "${common[@]}" "${binutils_options[@]}"
    quiet log make -j"$jobs" MAKEINFO=true
    quiet log make install MAKEINFO=true DESTDIR="$stage")

make_gcc() { # <make arguments...>
    quiet gcc.log make -C obj-gcc -j"$jobs" MAKEINFO=true "$@"
}

configure_gcc() {
    mkdir obj-gcc
    (cd obj-gcc && quiet ../gcc.log ../gcc/configure "${common[@]}" "${gcc_options[@]}")
}

linux_headers() {
    local arch
    case "$target" in
        x86_64-*) arch=x86 ;;
        aarch64-*) arch=arm64 ;;
        arm*) arch=arm ;;
        riscv64-*) arch=riscv ;;
    esac
    unpack linux
    # The headers' own tools are built with plain flags.
    quiet headers.log env -u CFLAGS -u LDFLAGS make -C linux ARCH="$arch" INSTALL_HDR_PATH="$sysroot/usr" headers_install
    rm -rf "${build:?}/linux"
}

if [[ -n "$sysroot" ]]; then
    mkdir -p "$sysroot/usr/lib" "$sysroot/lib"
    linux_headers
fi

step "gcc $gcc_version: the compiler"
configure_gcc

case "$target" in
    *-linux-musl)
        unpack musl
        make_gcc all-gcc
        make_gcc install-gcc DESTDIR="$stage"
        step "musl $(version_of musl)"
        configure_musl() {
            quiet log env -u LDFLAGS CC="$target-gcc" CROSS_COMPILE="$target-" CFLAGS="-O2 -g0 $map" \
                ./configure --prefix=/usr --target="$target" --syslibdir=/lib "$@"
        }
        # libgcc needs musl's headers, and musl needs libgcc.
        (cd musl
            configure_musl LIBCC=" "
            quiet log make install-headers DESTDIR="$sysroot")
        make_gcc all-target-libgcc
        make_gcc install-target-libgcc DESTDIR="$stage"
        (cd musl
            configure_musl
            quiet log make -j"$jobs"
            quiet log make install DESTDIR="$sysroot")
        # The loader is a link to /usr/lib/libc.so, which would leave the sysroot.
        for loader in "$sysroot"/lib/ld-musl-*.so.1; do ln -sf ../usr/lib/libc.so "$loader"; done
        ;;
    *-linux-gnu*)
        unpack glibc
        mkdir obj-glibc
        glibc_env=(env -u LDFLAGS -u CXXFLAGS CC="$target-gcc" CXX= CFLAGS="-O2 -g0 $map")
        make_gcc all-gcc
        make_gcc install-gcc DESTDIR="$stage"
        step "glibc $(version_of glibc)"
        (cd obj-glibc
            quiet log "${glibc_env[@]}" ../glibc/configure --prefix=/usr --host="$target" --build="$machine-linux-gnu" \
                --with-headers="$sysroot/usr/include" --enable-kernel=4.19 --disable-werror --disable-nscd \
                libc_cv_slibdir=/lib libc_cv_rtlddir=/lib
            quiet log "${glibc_env[@]}" make install-bootstrap-headers=yes install-headers DESTDIR="$sysroot")
        touch "$sysroot/usr/include/gnu/stubs.h"
        make_gcc all-target-libgcc
        make_gcc install-target-libgcc DESTDIR="$stage"
        # glibc also names libgcc_eh, which libgcc.a contains when there is no shared libgcc.
        libgcc="$(dirname "$("$target-gcc" -print-libgcc-file-name)")"
        ln -sf libgcc.a "$libgcc/libgcc_eh.a"
        (cd obj-glibc
            quiet log "${glibc_env[@]}" make -j"$jobs"
            quiet log "${glibc_env[@]}" make install DESTDIR="$sysroot")
        rm "$libgcc/libgcc_eh.a"
        # Only what programs are built and run with.
        rm -rf "${sysroot:?}"/{etc,sbin,var} "${sysroot:?}"/usr/{bin,sbin,share,libexec} \
            "${sysroot:?}"/usr/lib/{gconv,locale,audit}
        ;;
    arm-none-eabi | riscv64-unknown-elf)
        unpack newlib
        make_gcc all-gcc
        make_gcc install-gcc DESTDIR="$stage"
        make_gcc all-target-libgcc
        make_gcc install-target-libgcc DESTDIR="$stage"
        newlib() { # <build directory> <stage> <configure options...>
            local dir="$1" into="$2"
            shift 2
            mkdir "$dir"
            (cd "$dir"
                quiet log ../newlib/configure --prefix="$prefix" --target="$target" \
                    --disable-newlib-supplied-syscalls --enable-newlib-reent-check-verify \
                    --enable-newlib-retargetable-locking --disable-nls "$@"
                quiet log make -j"$jobs" MAKEINFO=true
                quiet log make install MAKEINFO=true DESTDIR="$into")
        }
        step "newlib $(version_of newlib)"
        newlib obj-newlib "$stage" --enable-newlib-io-long-long --enable-newlib-io-c99-formats \
            --enable-newlib-register-fini
        # newlib-nano, for `--specs=nano.specs`: the same libraries, smaller, as lib*_nano.a.
        newlib obj-newlib-nano "$build/nano" --enable-newlib-nano-malloc --enable-newlib-nano-formatted-io \
            --enable-lite-exit --disable-newlib-fvwrite-in-streamio --disable-newlib-fseek-optimization \
            --disable-newlib-wide-orient --disable-newlib-unbuf-stream-opt --enable-newlib-global-atexit
        nano_libraries() { # <library...>: copies them from the nano tree as <library>_nano.a
            local lib file from="$build/nano$prefix/$target/lib"
            for lib in "$@"; do
                (cd "$from" && find . -name "$lib.a") | while read -r file; do
                    cp "$from/$file" "$root/$target/lib/${file%.a}_nano.a"
                done
            done
        }
        nano_libraries libc libg librdimon
        mkdir -p "$root/$target/include/newlib-nano"
        cp "$build/nano$prefix/$target/include/newlib.h" "$root/$target/include/newlib-nano/"
        ;;
esac

step "gcc $gcc_version: the libraries"
library_flags=()
if [[ -d newlib ]]; then
    # GCC looks for newlib's headers below the prefix, where nothing is installed yet.
    flags="$target_flags -isystem $root/$target/include"
    library_flags=(CFLAGS_FOR_TARGET="$flags" CXXFLAGS_FOR_TARGET="$flags")
fi
make_gcc all "${library_flags[@]}"
make_gcc install DESTDIR="$stage"

if [[ -z "$target" ]]; then
    # GCC expects shared sanitizers, which bring their own dependencies. `-lasan` finds this script
    # first, and it names them; `-static-libasan` still takes the archive.
    for library in "$root"/lib64/lib{asan,hwasan,lsan,tsan,ubsan}.a; do
        [[ ! -f "$library" ]] ||
            echo "INPUT($(basename "$library") -lstdc++ -lrt -ldl -lpthread -lm)" > "${library%.a}.so"
    done
fi

case "$target" in
    arm-none-eabi | riscv64-unknown-elf)
        # nano.specs also names libstdc++_nano: built without exceptions, for size.
        step "libstdc++ for newlib-nano"
        rm -rf "${build:?}/obj-gcc"
        flags="$target_flags -isystem $build/nano$prefix/$target/include"
        export CFLAGS_FOR_TARGET="$flags" CXXFLAGS_FOR_TARGET="$flags -fno-exceptions"
        configure_gcc
        make_gcc all-gcc
        make_gcc all-target-libgcc
        make_gcc all-target-libstdc++-v3
        make_gcc install-target-libstdc++-v3 DESTDIR="$build/nano"
        nano_libraries libstdc++ libsupc++
        ;;
esac

step "stripping"
# What a compiler doesn't need.
rm -rf "${root:?}"/share/{info,man,locale,doc} "${root:?}"/lib/gcc/*/*/{install-tools,plugin} \
    "${root:?}"/libexec/gcc/*/*/install-tools
find "$root" -name '*.la' -delete
# GCC "fixes" copies of the build machine's headers, which would hide the user's own.
for fixed in "$root"/lib/gcc/*/*/include-fixed; do
    [[ ! -d "$fixed" ]] || find "$fixed" -mindepth 1 -not -name README -delete
done
find "$root" -type f \( -name '*.a' -o -name '*.o' -o -name '*.so*' \) -not -name 'liblto_plugin.so' |
    while read -r file; do
        # Some `.so` files are linker scripts.
        if [[ "$(file -b "$file")" =~ ^(ELF|current ar archive) ]]; then
            # Below lib/, only GCC's own directory is for the target; the rest are the programs' plugins.
            strip="${target:+$target-}strip"
            [[ "$file" != "$root"/lib/* || "$file" == "$root"/lib/gcc/* ]] || strip=/usr/bin/strip
            "$strip" --strip-debug --enable-deterministic-archives "$file"
        fi
    done
find "$root/bin" "$root/libexec" ${target:+"$root/$target/bin"} -type f -perm -u+x | while read -r file; do
    if [[ "$(file -b "$file")" == ELF* ]]; then /usr/bin/strip -s "$file"; fi
done
licenses="$root/share/licenses"
mkdir -p "$licenses"
cp gcc/COPYING3 "$licenses/GPL-3.0"
cp gcc/COPYING.RUNTIME "$licenses/GCC-exception"
[[ ! -d musl ]] || cp musl/COPYRIGHT "$licenses/musl"
[[ ! -d glibc ]] || cp glibc/COPYING.LIB "$licenses/glibc"
[[ ! -d newlib ]] || cat newlib/COPYING.NEWLIB newlib/COPYING.LIBGLOSS > "$licenses/newlib"

pack() { # <directory> <name>: dist/<name>.tar.xz
    local dir="$1" name="$2"
    # Blocks of a fixed size: the same bytes with any number of threads, and cx unpacks them in parallel.
    tar -C "$dir" --sort=name --mtime="@$SOURCE_DATE_EPOCH" --owner=0 --group=0 --numeric-owner --format=gnu \
        --mode=u+rwX,go+rX,go-w --transform="flags=rh;s|^\.|$name|" -cf - . |
        xz -6 --block-size=16MiB -T"$((jobs > 1 ? jobs : 2))" > "$work/dist/$name.tar.xz.part"
    mv "$work/dist/$name.tar.xz.part" "$work/dist/$name.tar.xz"
    ls -l "$work/dist/$name.tar.xz"
}

step "packing"
pack "$root" "gcc-$gcc_version-${target:+$target-}$platform"

# It holds nothing of the machine it was built on, so one machine's is enough.
if [[ "$target" == *-linux-musl && "$machine" == x86_64 ]]; then
    # For Clang: musl, the kernel's headers, and GCC's libstdc++ and libgcc where Clang looks for a
    # GCC installation, below its own spelling of the triple.
    clang_triple="${target/-linux-/-unknown-linux-}"
    sys="$build/sysroot"
    from="$root/lib/gcc/$target/$gcc_version"
    to="$sys/usr/lib/gcc/$clang_triple/$gcc_version"
    mkdir -p "$to" "$sys/usr/include/c++" "$sys/share"
    cp -a "$sysroot/." "$sys/"
    cp "$from"/crtbegin{,S,T}.o "$from"/crtend{,S}.o "$from/libgcc.a" "$to/"
    ar rcD "$to/libgcc_eh.a" # Clang names it; its contents are in libgcc.a
    ln -s "$clang_triple" "$sys/usr/lib/gcc/$target"
    cp -a "$root/$target/include/c++/$gcc_version" "$sys/usr/include/c++/$gcc_version"
    ln -s "$target" "$sys/usr/include/c++/$gcc_version/$clang_triple" # bits/c++config.h
    find "$root/$target" -maxdepth 2 -name 'lib*.a' -exec cp {} "$sys/usr/lib/" \;
    cp -a "$licenses" "$sys/share/licenses"
    pack "$sys" "sysroot-$(version_of musl)-$target-any"
fi
cd "$work"
rm -rf "${build:?}"
