# Bare-metal targets {#embedded}

cx builds firmware for microcontrollers without an operating system: Cortex-M,
RISC-V and ESP32 boards. The manifest says what the firmware needs (a
freestanding build, a linker script, raw images), a target preset finds the
cross compiler, and `cx run` runs the program under QEMU or flashes it.

```console
$ cx new blinky --template embedded-cortex-m
$ cd blinky
$ cx target add thumbv7m-none-eabi           # finds arm-none-eabi-gcc and qemu-system-arm
$ cx build --target thumbv7m-none-eabi --release
        Size blinky: text 412 B, data 0 B, bss 4 B (flash 412 B, RAM 4 B)
$ cx run --target thumbv7m-none-eabi         # under QEMU's lm3s6965evb board
```

`examples/30-firmware` is such a program, with its board support package as a
path dependency that ships the linker script and the start-up code.

## Firmware settings

```toml
[package]
name = "blinky"
freestanding = true                      # this package works without a hosted C/C++ library

[target.'cfg(target_os = "none")'.build]
freestanding = true                      # -ffreestanding, no exceptions or RTTI, no C runtime start files
linker-script = "memory.x"               # or a dependency's: "{pkg:stm32f4-hal}/memory.x"
binary-formats = ["elf", "bin", "hex"]   # objcopy images next to the program

[target.thumbv7m-none-eabi]
runner = ["probe-rs", "run", "--chip", "LM3S6965"]   # flash a real board instead of QEMU
```

- **`[target.<cfg-or-triple>.build]`** applies to the builds whose platform
  matches the key, like `[target.<...>.dependencies]`. Triples ending in
  `-none-eabi`, `-none-eabihf` or `-none-elf` have `target_os = "none"`.
  Only the root package's sections count. Two sections that both apply may
  not set the same key differently.
- **`freestanding = true`** compiles every package with `-ffreestanding`
  (C++ also with `-fno-exceptions -fno-rtti`) and links the root's programs
  with `-nostartfiles`, so the start-up code (the vector table and the reset
  handler) comes from the package or its board support package.
- **Dependencies must say they work freestanding:** a freestanding build
  refuses a cx dependency whose `[package]` doesn't have
  `freestanding = true`, naming it.
- **`linker-script`** is passed as `-T<file>` to the root's programs, which
  relink when it changes. A path is relative to the package root;
  `{pkg:<name>}/<path>` is a file of the dependency `<name>`, so a board
  support package can ship the memory layout.
- **`binary-formats`** lists the images: `elf` (the program itself), `bin`
  (`objcopy -O binary`) and `hex` (Intel HEX), as `<program>.bin` and
  `<program>.hex` in `target/<triple>/<profile>/`.
- **Sizes:** after building a firmware target (any of these settings, or a
  `target_os = "none"` triple), `cx build` prints the `text`, `data` and `bss`
  sizes of each program, read from its ELF file, and `--message-format json`
  adds a `firmware-size` message per program with the same three numbers.

## Presets

`cx target add <triple>` writes `[target.<triple>]` to `.cx/config.toml`
with the GNU cross compilers it finds in PATH (`cc`, `cxx`), CMake's
`Generic` system, compiler checks that don't link
(`CMAKE_TRY_COMPILE_TARGET_TYPE = "STATIC_LIBRARY"`), the CPU's flags, and a
runner:

| Preset | Compiler | CPU flags | QEMU machine |
| --- | --- | --- | --- |
| `thumbv6m-none-eabi` | `arm-none-eabi-gcc` | `-mcpu=cortex-m0 -mthumb` | `microbit` |
| `thumbv7m-none-eabi` | `arm-none-eabi-gcc` | `-mcpu=cortex-m3 -mthumb` | `lm3s6965evb` |
| `thumbv7em-none-eabi`, `thumbv7em-none-eabihf` | `arm-none-eabi-gcc` | `-mcpu=cortex-m4 -mthumb`, soft or `fpv4-sp-d16` hard float | `mps2-an386` |
| `thumbv8m.main-none-eabi`, `thumbv8m.main-none-eabihf` | `arm-none-eabi-gcc` | `-mcpu=cortex-m33 -mthumb`, soft or `fpv5-sp-d16` hard float | `mps2-an505` |
| `riscv32imac-unknown-none-elf` | `riscv64-unknown-elf-gcc` | `-march=rv32imac -mabi=ilp32` | `virt` |
| `riscv64gc-unknown-none-elf` | `riscv64-unknown-elf-gcc` | `-march=rv64gc -mabi=lp64d -mcmodel=medany` | `virt` |
| `xtensa-esp32-none-elf` | `xtensa-esp32-elf-gcc` (ESP-IDF) | `-mlongcalls` | none |

- **The runner** is `qemu-system-<arch> -machine <machine> -nographic
  -semihosting-config enable=on,target=native -kernel`, so `cx run` and
  `cx test` work without hardware, and a program ends the run (with its exit
  code) through semihosting. With QEMU, newlib's system calls go through
  semihosting (`--specs=rdimon.specs`); without, they are stubs
  (`--specs=nosys.specs`).
- **Real boards:** cx doesn't flash by itself; set `runner` to your tool,
  e.g. `["probe-rs", "run", "--chip", "<CHIP>"]` or
  `["espflash", "flash", "--monitor"]`.
- **Without the compiler**, `cx target add` says which toolchain to install.
  cx doesn't download bare-metal compilers yet.

## The `embedded-cortex-m` template

`cx new <name> --template embedded-cortex-m` creates a Cortex-M3 program for
QEMU's lm3s6965evb board: `memory.x` (its flash and RAM), `src/startup.cpp`
(the vector table, and a reset handler that copies `.data`, clears `.bss`,
runs static constructors, calls `main()` and reports its result through
semihosting) and `src/main.cpp`. Built for the host, without `--target`, the
program runs like any other. Change `memory.x` for your chip.

## Limitations

- Tests run under the runner and report through their exit code; the `cx`
  test framework has no semihosting mode yet, so test cases are not listed.
- Both build backends build bare-metal code; the Ninja backend applies the
  presets' `cmake-defines` itself, so it needs no CMake for them.
