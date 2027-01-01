#pragma once

// Semihosting: a program on the board asks the debugger, or QEMU, to do something for it. Here:
// print text, tell the program's command line, and end the run with an exit code. Built for the
// host, the same functions use the C library.
#include <cstddef>
#include <cstdint>

#if __STDC_HOSTED__
#include <cstdio>
#include <cstdlib>
#endif

namespace semihosting {

#if __STDC_HOSTED__

inline void write(const char *text) {
    std::fputs(text, stdout);
}

[[noreturn]] inline void exit(int code) {
    std::exit(code);
}

#else

/// Asks for `operation`; without a debugger attached, the breakpoint is a fault.
inline std::intptr_t call(std::uint32_t operation, const void *argument) {
    std::intptr_t result = 0;
    asm volatile("mov r0, %1\n\tmov r1, %2\n\tbkpt 0xab\n\tmov %0, r0"
                 : "=r"(result)
                 : "r"(operation), "r"(argument)
                 : "r0", "r1", "memory");
    return result;
}

/// SYS_WRITE0: QEMU prints it on its standard error.
inline void write(const char *text) {
    (void)call(0x04, text);
}

/// SYS_GET_CMDLINE: the program's path, then its arguments. False if it doesn't fit in `size`.
inline bool command_line(char *out, std::size_t size) {
    struct {
        char *text;
        std::size_t size;
    } block{out, size};
    return call(0x15, &block) == 0;
}

/// SYS_EXIT with ADP_Stopped_ApplicationExit, or ADP_Stopped_RunTimeErrorUnknown for a failure:
/// QEMU exits with 0 or 1.
[[noreturn]] inline void exit(int code) {
    const std::uintptr_t reason = code == 0 ? 0x20026U : 0x20023U;
    while (true) {
        (void)call(0x18, reinterpret_cast<const void *>(reason));
    }
}

#endif

} // namespace semihosting
