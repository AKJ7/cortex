# The toolchains cx downloads

GCC publishes no binaries, so this directory builds the ones cx manages (`compiler = "gcc@15"`, `cx build
--target aarch64-linux-gnu`, `cx target add thumbv7m-none-eabi`), and the musl sysroots for Clang.

| File | What it does |
| --- | --- |
| `sources.txt` | The source archives: SHA-256 and URL |
| `fetch.sh` | Downloads and checks them |
| `Dockerfile` | The containers: Debian 11 at a fixed date, so that the compilers run with glibc 2.31 and newer, and the same with a newer QEMU for the tests |
| `build.sh` | Builds one recipe (`gcc`, `gcc:<TARGET>`) and packs it |
| `test.sh` | Unpacks an archive elsewhere, compiles C and C++ with it, and runs the programs (under QEMU) |
| `run.sh` | Both of them, each in its container |
| `release.py` | Describes and signs the archives, and writes them into cx's source |

```sh
toolchains/run.sh gcc:x86_64-linux-musl        # about 10 minutes with 5 cores; needs Docker
```

The archives land in `target/toolchains/dist/`. To try them with a debug build of cx:

```sh
cx index keygen --out key > key.pub
toolchains/release.py table target/toolchains/dist --url "$PWD/target/toolchains/dist" --sign key
{ echo "keys = [\"$(cat key.pub)\"]"; cat target/toolchains/dist/toolchains.toml; } > table.toml
CX_TEST_COMPILERS="$PWD/table.toml" cx toolchain list
```

## Releasing

`.github/workflows/toolchains.yml` builds everything on x86-64 and AArch64, and publishes a tag
`toolchains-<YYYY-MM-DD>`. It says how, and which secret it needs. Before the first release:

1. `cx index keygen --out toolchain.key`. Store the file's text as the repository secret
   `CX_TOOLCHAIN_SIGNING_KEY`, and keep the file offline.
2. Put the public key into `kToolchainKeys` (`src/cx/buildsys/toolchain_pins.hpp`), and release a cx with it.

Then, after each release, `toolchains/release.py pin <toolchains.toml>` and a new cx.

## Updating a source

Change its line in `sources.txt`. Check the archive's signature with upstream's key before you write down
its SHA-256: that is the only time anybody does.
