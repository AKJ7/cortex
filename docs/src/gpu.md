# GPU code: CUDA, HIP and SYCL {#gpu}

Machine learning, simulation and graphics projects often mix GPU code with
ordinary C++. cx compiles CUDA (`.cu`) and HIP (`.hip`) files the way it
compiles `.c` files next to `.cpp` ones: put them in `src/`, and cx enables
the language, finds the toolkit and links its runtime. No `build.cmake`.

```
gpu-app/
  cx.toml
  include/gpu-app/kernels.hpp
  src/kernels.cu        # library source, compiled as CUDA
  src/host.cpp          # library source, compiled as C++
  src/main.cpp          # the program, linked with the CUDA runtime
```

## Sources

- **Where they go:** anywhere C and C++ sources go. In `src/` they are
  library sources; `src/main.cu` is the binary; `examples/`, `benches/`,
  `tests/` and `src/bin/` may have `.cu` programs too.
- **Runtime:** a library with CUDA sources links `CUDA::cudart_static`
  (`hip::host` for HIP) publicly, so programs that use it link the runtime
  too.
- **Headers:** `.cuh` files are headers; include them from `.cu` files.
- **Mixing:** a package may have CUDA and HIP sources, though one GPU
  language per package is the common case.

## Settings

```toml
[build.cuda]
architectures = ["80", "90"]       # CMAKE_CUDA_ARCHITECTURES
standard = 20                      # the C++ standard of the .cu files
separable-compilation = false      # relocatable device code
compiler = "nvcc"                  # or "clang"
required-features = ["cuda"]      # build the .cu files only with these features

[build.hip]
architectures = ["gfx90a", "gfx1100"]
standard = 20
required-features = ["rocm"]
```

| Key | Meaning |
| --- | --- |
| `architectures` | the GPUs to compile for: CUDA compute capabilities (`"80"`, `"90a"`, `"86-real"`, `"75-virtual"`) or `"native"` (the GPUs of this machine), `"all"`, `"all-major"`; HIP's `gfx` names. Default: the compiler's default. Only the root's (workspace root's) counts: every package's GPU code is compiled for the same devices |
| `standard` | C++ standard of the GPU sources: 11, 14, 17, 20, 23 or 26. Default: `package.standard`, for CUDA at most 20 (the newest nvcc knows) |
| `separable-compilation` | CUDA: compile relocatable device code, so a kernel may call `__device__` functions of other files (`CUDA_SEPARABLE_COMPILATION`, with device linking in the library) |
| `compiler` | CUDA: `"nvcc"` (default) or `"clang"`, the C++ compiler compiling CUDA itself, which avoids nvcc's limits on host compiler versions. Only the root's counts |
| `required-features` | features that must be on for the GPU sources to be built. See below |

- **Architectures for releases:** the compiler's default runs on the
  machines its toolkit supports, which is a safe start. Programs you ship
  should list the GPUs they target; `"native"` only fits builds that run
  where they are built.
- **Extensions:** like C++ extensions, CUDA's and HIP's are off.

## The toolkit

- **CUDA:** `nvcc` from `PATH`, else the `CUDACXX` environment variable
  (e.g. `/usr/local/cuda/bin/nvcc`); then `find_package(CUDAToolkit)` finds
  the libraries (`CUDAToolkit_ROOT` points it at another toolkit). nvcc
  compiles host code with the C++ compiler of the build, so
  [`[toolchain]`](toolchains.md) and managed compilers apply to it too
  (`CUDAHOSTCXX` overrides it).
- **HIP:** ROCm from `ROCM_PATH` (default `/opt/rocm`), or `HIPCXX` naming
  its `clang++`; then `find_package(hip)`.
- **Missing toolkit:** the configure step fails with a message naming the
  packages with GPU sources and these variables, exit code 6. Once a
  toolkit is installed, the next build finds it, and changing `compiler`
  starts the build tree over; no `cx clean` needed.
- **`cx add`** warns when the new dependency has GPU sources and no toolkit
  is found, and `cx info` shows `gpu: cuda` for such packages (index
  entries carry `languages = ["cuda"]`).

## Optional GPU backends

A package can keep its GPU code behind a feature, so users without a
toolkit still build the CPU code:

```toml
[features]
cuda = []

[build.cuda]
required-features = ["cuda"]
```

- **Without the feature,** the `.cu` library sources are left out and the
  build needs no CUDA toolkit; programs with `.cu` sources are skipped like
  any target whose `required-features` are off.
- **With it** (`cx build --features cuda`, or a dependent's
  `features = ["cuda"]`), they are built, and the code sees
  `CX_FEATURE_<PACKAGE>_CUDA`, so the C++ side can choose:

```cpp
#ifdef CX_FEATURE_GPU_APP_CUDA
    return gpu_sum(values);   // in a .cu file
#else
    return cpu_sum(values);
#endif
```

## Dependencies

GPU packages are ordinary dependencies. Their GPU sources are compiled with
the root's `architectures` and `compiler`, and with their own `standard`,
`separable-compilation` and `required-features`.

## SYCL

SYCL code is ordinary C++ (`.cpp` files) compiled with a SYCL compiler, such
as Intel's `icpx` from oneAPI or a SYCL-enabled `clang++`. `[build.sycl]`
says a package is SYCL code:

```toml
[features]
sycl = []

[build.sycl]
targets = ["spir64", "nvptx64-nvidia-cuda"]   # -fsycl-targets; the root's count; default: the compiler's
required-features = ["sycl"]                  # -fsycl only with these features
```

- **What it does:** the package's library and programs compile and link
  with `-fsycl` (and `-fsycl-targets=...`). The library passes them on, so
  code that includes its headers is compiled as SYCL code too, and programs
  link the device images.
- **The compiler** comes from [`[toolchain]`](toolchains.md) or `CXX`, e.g.
  `CXX=icpx` after oneAPI's `setvars.sh`. One that doesn't accept `-fsycl`
  fails the configure step with a message that says so.
- **Optional:** with `required-features`, packages build with any compiler
  when the feature is off; the code checks `CX_FEATURE_<PACKAGE>_SYCL`.

## Limitations

- **The Ninja backend** builds GPU code too: CMake finds the CUDA or HIP
  compiler, its flags and the runtime in cx's dependencies project, and cx
  writes the compile steps (nvcc, Clang or HIP's clang). `[build.sycl]`'s
  flags are ordinary compile and link options. CUDA's `separable-compilation`
  (a device link step) builds with CMake.
- **`cx check`** checks CUDA and HIP files too. Clang (compiling CUDA or
  HIP) checks the syntax only, like C++; nvcc has no such mode, so it
  compiles each file into a throwaway object, which takes longer.
- **The artifact cache** stores GPU dependencies under a key that includes
  the GPU compiler, the toolkit's version and the architectures. With
  `architectures = ["native"]` (another GPU on every machine) and for SYCL
  packages, nothing is cached.
- **Compiler flags:** warnings, `-g0` and `-Wdate-time` are only passed to C
  and C++ sources. `[build] flags`, profile `flags` and sanitizers reach the
  GPU compiler too; nvcc needs `-Xcompiler` for host-only flags.

## Shaders

GLSL, HLSL and Slang shaders are compiled by tools, not by the C++ build:
use [`[[generate]]`](build-scripts.md#generators). For example, SPIR-V
headers with `glslc`:

```toml
[[generate]]
command = ["glslc", "--target-env=vulkan1.3", "-mfmt=c", "shaders/blur.comp", "-o", "{out}/blur.spv.h"]
inputs = ["shaders/blur.comp"]
outputs = ["blur.spv.h"]
```

```cpp
static const uint32_t kBlur[] =
#include <blur.spv.h>
;
```
