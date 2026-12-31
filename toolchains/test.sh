#!/bin/bash
# Tries out the compiler of one recipe: test.sh <RECIPE>. Runs where build.sh ran.
#
# It is unpacked below another path than it was built for, with a space in it, compiles C and C++
# programs, and the programs run: natively, or under QEMU.
set -euo pipefail

recipe="$1"
target=""
[[ "$recipe" != gcc:* ]] || target="${recipe#gcc:}"
machine="$(uname -m)"
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp:?}"' EXIT
here="$tmp/moved here"
mkdir "$here"
source_archive="$(basename sources/gcc-*.tar.xz .tar.xz)"
# Whole, not with --strip-components: that would hide links whose targets have another name.
name="$source_archive-${target:+$target-}linux-$machine"
tar -xJf "dist/$name.tar.xz" -C "$here"
mv "$here/$name"/* "$here/"
bin="$here/bin/${target:+$target-}"

cat > "$tmp/c.c" <<'C'
#include <stdio.h>
int main(void) { return puts("hello from C") < 0; }
C
cat > "$tmp/cpp.cpp" <<'CPP'
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>
int main() {
    std::vector<std::string> words{"hello", "from", "C++"};
    try {
        throw std::runtime_error{words.at(0) + " " + words.at(1) + " " + words.at(2)};
    } catch (const std::exception& e) {
        std::puts(e.what());
    }
}
CPP
cat > "$tmp/threads.cpp" <<'CPP'
#include <atomic>
#include <print>
#include <thread>
int main() {
    std::atomic<int> n{0};
    std::thread a{[&] { ++n; }}, b{[&] { ++n; }};
    a.join();
    b.join();
    std::println("{} threads", n.load());
}
CPP

run() { # <expected> <command...>
    local expected="$1" got
    shift
    # QEMU's Cortex-M boards say this when they start; their programs' output is on stderr, too.
    got="$(timeout 60 "$@" 2>&1 < /dev/null | tr -d '\r' | grep -vx 'Timer with period zero, disabling')" || true
    if [[ "$got" != "$expected" ]]; then
        echo "FAILED: $* printed: $got" >&2
        exit 1
    fi
    echo "ok: ${target:-native}: $expected"
}

bare_metal() {
    local flags qemu link specs
    if [[ "$target" == arm-* ]]; then
        flags=(-mcpu=cortex-m3 -mthumb)
        qemu=(qemu-system-arm -machine lm3s6965evb)
        cat > "$tmp/start.c" <<'C'
extern int _start(void);
extern char stack_top[];
__attribute__((section(".vectors"), used)) void* const vectors[] = {stack_top, (void*)_start};
C
        cat > "$tmp/link.ld" <<'LD'
MEMORY { FLASH (rx) : ORIGIN = 0, LENGTH = 256K  RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 64K }
SECTIONS {
  .text : { KEEP(*(.vectors)) *(.text*) KEEP(*(.init)) KEEP(*(.fini)) *(.rodata*) } > FLASH
  .ARM.extab : { *(.ARM.extab*) } > FLASH
  .ARM.exidx : { __exidx_start = .; *(.ARM.exidx*) __exidx_end = .; } > FLASH
  .init_array : { __init_array_start = .; KEEP(*(.init_array*)) __init_array_end = .; } > FLASH
  .data : { *(.data*) } > RAM
  .bss : { __bss_start__ = .; *(.bss*) *(COMMON) __bss_end__ = .; } > RAM
  __end__ = .; end = .; stack_top = ORIGIN(RAM) + LENGTH(RAM);
}
LD
        "${bin}gcc" "${flags[@]}" -c "$tmp/start.c" -o "$tmp/start.o"
        link=("$tmp/start.o" -T "$tmp/link.ld")
        specs="--specs=rdimon.specs"
    else
        flags=(-march=rv64gc -mabi=lp64d -mcmodel=medany)
        qemu=(qemu-system-riscv64 -machine virt -bios none)
        # QEMU's board starts at 0x80000000 without a stack: crt0 needs one first.
        cat > "$tmp/start.S" <<'S'
.section .text.first,"ax"
.globl first
first:
    la sp, stack_top
    j _start
S
        cat > "$tmp/link.ld" <<'LD'
ENTRY(first)
SECTIONS {
  . = 0x80000000;
  .text : { *(.text.first) *(.text*) *(.rodata*) *(.srodata*) }
  .init_array : { __init_array_start = .; KEEP(*(.init_array*)) __init_array_end = .; }
  .data : { *(.data*) __global_pointer$ = . + 0x800; *(.sdata*) }
  .bss : { __bss_start = .; *(.sbss*) *(.bss*) *(COMMON) }
  _end = .; end = .; stack_top = . + 0x100000;
}
LD
        "${bin}gcc" "${flags[@]}" -c "$tmp/start.S" -o "$tmp/start.o"
        link=("$tmp/start.o" -T "$tmp/link.ld")
        specs="--specs=semihost.specs"
    fi
    local board=("${qemu[@]}" -nographic -semihosting-config "enable=on,target=native" -kernel)
    "${bin}gcc" "${flags[@]}" "$specs" "$tmp/c.c" "${link[@]}" -o "$tmp/c"
    run "hello from C" "${board[@]}" "$tmp/c"
    "${bin}gcc" "${flags[@]}" --specs=nano.specs "$specs" "$tmp/c.c" "${link[@]}" -o "$tmp/nano"
    run "hello from C" "${board[@]}" "$tmp/nano"
    printf '#include <algorithm>\n#include <array>\n#include <cstdio>\nint main() { std::array a{3, 1, 2}; std::ranges::sort(a); std::printf("%%d%%d%%d\\n", a[0], a[1], a[2]); }\n' \
        > "$tmp/sort.cpp"
    "${bin}g++" "${flags[@]}" -std=c++23 -fno-exceptions -fno-rtti --specs=nano.specs "$specs" "$tmp/sort.cpp" \
        "${link[@]}" -o "$tmp/sort"
    run "123" "${board[@]}" "$tmp/sort"
}

hosted() {
    local emulator=() modes=("") mode options
    case "$target" in
        "" | "$machine"-*) ;;
        armv7-*) emulator=(qemu-arm-static) ;;
        *) emulator=("qemu-${target%%-*}-static") ;;
    esac
    [[ -z "$target" ]] || modes=(-static)
    # A dynamic glibc program needs its own loader, which only QEMU's -L gives a foreign target.
    if [[ "$target" == *-gnu* && ${#emulator[@]} -gt 0 ]]; then
        modes+=("")
        emulator+=(-L "$here/$target/sysroot")
    fi
    for mode in "${modes[@]}"; do
        options=()
        [[ -z "$mode" ]] || options=("$mode")
        "${bin}gcc" "${options[@]}" "$tmp/c.c" -o "$tmp/c"
        "${bin}g++" "${options[@]}" "$tmp/cpp.cpp" -o "$tmp/cpp"
        "${bin}g++" "${options[@]}" -std=c++23 -O2 -flto -pthread "$tmp/threads.cpp" -o "$tmp/threads"
        run "hello from C" "${emulator[@]}" "$tmp/c"
        run "hello from C++" "${emulator[@]}" "$tmp/cpp"
        run "2 threads" "${emulator[@]}" "$tmp/threads"
    done
    # A shared library takes the static libstdc++ in.
    "${bin}g++" -shared -fPIC -Dmain=entry "$tmp/cpp.cpp" -o "$tmp/libshared.so"
    if [[ -z "$target" ]]; then
        "${bin}g++" -fsanitize=address,undefined "$tmp/cpp.cpp" -o "$tmp/asan"
        run "hello from C++" env ASAN_OPTIONS=detect_leaks=0 "$tmp/asan"
        echo 'int main(int argc, char**) { int* p = new int[4]; p[3 + argc] = 1; int r = p[3 + argc]; delete[] p; return r; }' \
            > "$tmp/overflow.cpp"
        "${bin}g++" -fsanitize=address "$tmp/overflow.cpp" -o "$tmp/overflow"
        if "$tmp/overflow" 2> "$tmp/overflow.txt" || ! grep -q heap-buffer-overflow "$tmp/overflow.txt"; then
            echo "error: AddressSanitizer missed an overflow" >&2
            cat "$tmp/overflow.txt" >&2
            exit 1
        fi
    fi
}

case "$target" in
    *-none-eabi | *-elf) bare_metal ;;
    *) hosted ;;
esac
