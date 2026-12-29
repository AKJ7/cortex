#!/usr/bin/env python3
"""Describes, signs and pins a release of cx's toolchains.

    release.py table <DIST> --url <URL> [--sign <KEY> --cx <CX>]
        Writes <DIST>/toolchains.toml: a [[release]] for every archive build.sh made, with its
        SHA-256 and, with --sign, its signature by the secret key (from `cx index keygen`).
        <URL> is where the archives will be downloaded from. Also writes SHA256SUMS.
    release.py pin <toolchains.toml> [<toolchain_pins.hpp>]
        Replaces the table in cx's source with the file's releases. Every one must be signed.

`toolchains.toml` has the form of the table a debug build of cx reads from CX_TEST_COMPILERS, so
a release can be tried out before it is pinned.
"""

import argparse
import hashlib
import pathlib
import re
import subprocess
import sys
import tempfile
import tomllib

# The Dockerfile's glibc: the oldest the compilers run with.
MIN_GLIBC = "2.31"
PINS = pathlib.Path(__file__).resolve().parent.parent / "src/cx/buildsys/toolchain_pins.hpp"
BEGIN = "// toolchains/release.py: begin\n"
END = "// toolchains/release.py: end\n"

ARCHIVE = re.compile(
    r"(?:gcc-(?P<gcc>[0-9.]+)-(?:(?P<target>[a-z0-9_]+(?:-[a-z0-9_]+)+)-)?(?P<platform>linux-(?:x86_64|aarch64))"
    r"|sysroot-(?P<sysroot>[0-9.]+)-(?P<sysroot_target>[a-z0-9_-]+)-any)\.tar\.xz"
)


def describe(archive, url):
    """The [[release]] of an archive, as a dict in the order it is written."""
    match = ARCHIVE.fullmatch(archive.name)
    if match is None:
        sys.exit(f"error: `{archive.name}` is not a name build.sh gives")
    with archive.open("rb") as file:
        digest = hashlib.file_digest(file, "sha256").hexdigest()
    sysroot = match["sysroot"] is not None
    return {
        "kind": "sysroot" if sysroot else "gcc",
        "family": "gcc",
        "version": match["sysroot"] or match["gcc"],
        "platform": "any" if sysroot else match["platform"],
        "target": match["sysroot_target"] or match["target"] or "",
        "min-glibc": "" if sysroot else MIN_GLIBC,
        "url": f"{url.rstrip('/')}/{archive.name}",
        "sha256": digest,
    }


def statement(release):
    """What is signed: the same text as `compilers::toolchain_statement` in cx."""
    return (
        f"cx-toolchain 1\nkind = {release['kind']}\nversion = {release['version']}\n"
        f"platform = {release['platform']}\ntarget = {release['target']}\nsha256 = {release['sha256']}\n"
    )


def sign(release, key, cx):
    with tempfile.TemporaryDirectory() as directory:
        file = pathlib.Path(directory) / "statement"
        file.write_bytes(statement(release).encode())
        subprocess.run([cx, "-q", "index", "sign", "--key", key, file], check=True)
        return pathlib.Path(f"{file}.sig").read_text().strip()


def table(args):
    dist = pathlib.Path(args.dist)
    archives = sorted(dist.glob("*.tar.xz"))
    if not archives:
        sys.exit(f"error: no .tar.xz archives in `{dist}`")
    text = "# The toolchains of this release. toolchains/release.py pin writes them into cx's source.\n"
    sums = ""
    for archive in archives:
        release = describe(archive, args.url)
        if args.sign:
            release["signature"] = sign(release, args.sign, args.cx)
        # Nothing in these values needs escaping: they match ARCHIVE, are hex or base64, or the URL.
        text += "\n[[release]]\n" + "".join(f'{key} = "{value}"\n' for key, value in release.items())
        sums += f"{release['sha256']}  {archive.name}\n"
    (dist / "toolchains.toml").write_text(text)
    (dist / "SHA256SUMS").write_text(sums)
    print(f"wrote {dist / 'toolchains.toml'}: {len(archives)} archives{'' if args.sign else ', not signed'}")


def pin(args):
    releases = tomllib.loads(pathlib.Path(args.table).read_text())["release"]
    fields = ("kind", "version", "platform", "target", "min-glibc", "url", "sha256", "signature")
    rows = ""
    for release in releases:
        if not release.get("signature"):
            sys.exit(f"error: `{release['url']}` has no signature; cx would refuse to install it")
        values = [release[field] for field in fields]
        if any(re.search(r'["\\\n]', value) for value in values):
            sys.exit(f"error: `{release['url']}` has a value with a quote, backslash or line break")
        rows += "    {" + ", ".join(f'"{value}"' for value in values) + "},\n"
    source = pathlib.Path(args.source)
    text = source.read_text()
    start, end = text.index(BEGIN) + len(BEGIN), text.index(END)
    new = f"inline constexpr std::array<ProjectPin, {len(releases)}> kProjectPins{{{{\n{rows}}}}};\n"
    source.write_text(text[:start] + new + text[end:])
    print(f"pinned {len(releases)} releases in {source}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(required=True)
    sub = commands.add_parser("table")
    sub.add_argument("dist")
    sub.add_argument("--url", required=True)
    sub.add_argument("--sign", metavar="KEY")
    sub.add_argument("--cx", default="cx")
    sub.set_defaults(run=table)
    sub = commands.add_parser("pin")
    sub.add_argument("table")
    sub.add_argument("source", nargs="?", default=PINS)
    sub.set_defaults(run=pin)
    args = parser.parse_args()
    args.run(args)


if __name__ == "__main__":
    main()
