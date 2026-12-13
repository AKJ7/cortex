// Start-up code for Cortex-M: the vector table, and the reset handler that prepares RAM,
// runs static constructors and calls main(). Built for the host (`cx run` without
// `--target`), the program starts as usual and this file is empty.
#if defined(__ARM_ARCH) && !defined(__linux__)
#include <cstdint>

extern "C" {
extern std::uint32_t _sidata[];
extern std::uint32_t _sdata[];
extern std::uint32_t _edata[];
extern std::uint32_t _sbss[];
extern std::uint32_t _ebss[];
extern std::uint32_t _estack[];
extern void (*__init_array_start[])();
extern void (*__init_array_end[])();
int main();
void Reset_Handler();
}

namespace {

/// Ends the program through semihosting (QEMU, debuggers): SYS_EXIT with
/// ADP_Stopped_ApplicationExit, or ADP_Stopped_RunTimeErrorUnknown for a failure.
[[noreturn]] void exit_program(int code) {
    const std::uint32_t reason = code == 0 ? 0x20026U : 0x20023U;
    asm volatile("mov r0, #0x18\n\tmov r1, %0\n\tbkpt 0xab" : : "r"(reason) : "r0", "r1", "memory");
    while (true) {
    }
}

void default_handler() {
    while (true) {
    }
}

} // namespace

extern "C" void Reset_Handler() {
    for (std::uint32_t *src = _sidata, *dst = _sdata; dst < _edata;) {
        *dst++ = *src++;
    }
    for (std::uint32_t *word = _sbss; word < _ebss;) {
        *word++ = 0;
    }
    for (auto *constructor = __init_array_start; constructor < __init_array_end; ++constructor) {
        (*constructor)();
    }
    exit_program(main());
}

using Handler = void (*)();

// The initial stack pointer, the reset handler, then the core's exceptions.
extern "C" __attribute__((section(".vector_table"), used)) const Handler cx_vector_table[16] = {
    reinterpret_cast<Handler>(_estack),
    Reset_Handler,
    default_handler,
    default_handler,
    default_handler,
    default_handler,
    default_handler,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    default_handler,
    default_handler,
    nullptr,
    default_handler,
    default_handler,
};
#endif
