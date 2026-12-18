#!/usr/bin/env python3
"""Writes cx's package-manager packages from a release: render.py <dist-dir> <out-dir>

<dist-dir> holds what the release workflow publishes: cx-release.toml and the archives it
lists (cx-<version>-<platform>.tar.gz, .zip on Windows). Every channel repackages those
archives as they are, so the SHA-256 in SHA256SUMS identifies what each one installs.

<out-dir> gets one directory per channel:

  homebrew/cx.rb               the formula for the AKJ7/homebrew-cx tap
  scoop/cx.json                the manifest for the AKJ7/scoop-cx bucket
  winget/AKJ7.cx*.yaml         the manifests `wingetcreate submit` sends to winget-pkgs
  aur/PKGBUILD, aur/.SRCINFO   the cx-bin AUR package
  nix/release.json             what flake.nix installs (packaging/nix/release.json in the repository)
  pypi/cx_bin-*.whl            one wheel per platform with the programs as scripts
  docker/                      the image's build context: Dockerfile and the Linux archives

Templates are the *.in files next to this script. A template names a platform's archive as
@URL_<PLATFORM>@ and @SHA256_<PLATFORM>@ (PLATFORM like LINUX_X86_64), and the version as
@VERSION@ (@PKGVER@: the AUR's form). Every platform a template names must be in the release.

Wheel and archive entry times come from SOURCE_DATE_EPOCH (else 1980-01-01), so the output
is the same on every run.
"""

from __future__ import annotations

import base64
import hashlib
import io
import json
import os
import re
import shutil
import stat
import sys
import tarfile
import time
import tomllib
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPOSITORY = "https://github.com/AKJ7/cortex"
SUMMARY = "Package manager and build tool for C and C++"

# The tags each platform's wheel is installable on. Linux's programs are static, so they run
# on glibc and musl distributions alike. macOS's need 13.3; wheel tags only carry the major
# version from macOS 11 on.
WHEEL_TAGS = {
    "linux-x86_64": "manylinux_2_17_x86_64.manylinux2014_x86_64.musllinux_1_1_x86_64",
    "linux-aarch64": "manylinux_2_17_aarch64.manylinux2014_aarch64.musllinux_1_1_aarch64",
    "macos-x86_64": "macosx_13_0_x86_64",
    "macos-aarch64": "macosx_13_0_arm64",
    "windows-x86_64": "win_amd64",
}

CHANNEL_PYPI = "PyPI (`uv tool upgrade cx-bin`, `pipx upgrade cx-bin` or `pip install --upgrade cx-bin`)"


def fail(message: str) -> None:
    print(f"render.py: error: {message}", file=sys.stderr)
    sys.exit(1)


def read_release(dist: Path) -> dict:
    manifest = dist / "cx-release.toml"
    if not manifest.is_file():
        fail(f"no cx-release.toml in {dist}")
    release = tomllib.loads(manifest.read_text(encoding="utf-8"))
    version = release.get("version")
    if not isinstance(version, str) or not version:
        fail("cx-release.toml has no version")
    assets = {}
    for asset in release.get("asset", []):
        file = asset["file"]
        if "/" in file or "\\" in file:
            fail(f"asset file {file!r} is not a plain file name")
        archive = dist / file
        if archive.is_file():
            actual = hashlib.sha256(archive.read_bytes()).hexdigest()
            if actual != asset["sha256"]:
                fail(f"{file} has sha256 {actual}, but cx-release.toml says {asset['sha256']}")
        assets[asset["platform"]] = {
            "file": file,
            "sha256": asset["sha256"],
            "url": f"{REPOSITORY}/releases/download/v{version}/{file}",
            "path": archive if archive.is_file() else None,
        }
    return {"version": version, "assets": assets}


def pep440(version: str) -> str:
    """1.5.0 -> 1.5.0, 1.5.0-rc.1 -> 1.5.0rc1 (alpha -> a, beta -> b)."""
    match = re.fullmatch(r"(\d+\.\d+\.\d+)(?:-(alpha|beta|rc)\.?(\d+))?", version)
    if not match:
        fail(f"version {version} has no PyPI form (only X.Y.Z and X.Y.Z-alpha/beta/rc.N)")
    base, kind, number = match.groups()
    if kind is None:
        return base
    short = {"alpha": "a", "beta": "b", "rc": "rc"}[kind]
    return f"{base}{short}{number}"


def render(template: Path, release: dict) -> str:
    text = template.read_text(encoding="utf-8")
    values = {"VERSION": release["version"], "PKGVER": release["version"].replace("-", "_")}
    for platform, asset in release["assets"].items():
        key = platform.upper().replace("-", "_")
        values[f"URL_{key}"] = asset["url"]
        values[f"SHA256_{key}"] = asset["sha256"]
        values[f"SHA256_{key}_UPPER"] = asset["sha256"].upper()

    def replace(match: re.Match) -> str:
        name = match.group(1)
        if name not in values:
            fail(f"{template.name} uses @{name}@, which this release doesn't have")
        return values[name]

    return re.sub(r"@([A-Z0-9_]+)@", replace, text)


def write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8", newline="\n")


def epoch_time() -> tuple:
    seconds = max(int(os.environ.get("SOURCE_DATE_EPOCH", "0")), 315532800)  # zip starts in 1980
    return time.gmtime(seconds)[:6]


def archive_members(archive: Path) -> dict[str, tuple[bytes, bool]]:
    """The regular files of a release archive, below its top directory: name -> (bytes, executable)."""
    files = {}
    if archive.name.endswith(".zip"):
        with zipfile.ZipFile(archive) as z:
            for info in z.infolist():
                if info.is_dir():
                    continue
                name = info.filename.split("/", 1)[-1]
                mode = info.external_attr >> 16
                files[name] = (z.read(info), name.endswith(".exe") or bool(mode & 0o111))
    else:
        with tarfile.open(archive, "r:gz") as t:
            for info in t.getmembers():
                if not info.isfile():
                    continue
                name = info.name.split("/", 1)[-1]
                data = t.extractfile(info)
                files[name] = (data.read() if data else b"", bool(info.mode & 0o111))
    return files


def record_hash(data: bytes) -> str:
    digest = base64.urlsafe_b64encode(hashlib.sha256(data).digest()).rstrip(b"=").decode()
    return f"sha256={digest}"


def wheel(release: dict, platform: str, archive: Path, out: Path) -> Path:
    version = pep440(release["version"])
    tag = WHEEL_TAGS[platform]
    name = f"cx_bin-{version}"
    files = archive_members(archive)
    suffix = ".exe" if platform.startswith("windows") else ""
    entries: list[tuple[str, bytes, bool]] = []
    for program in ("cx", "cx-registry"):
        found = files.get(program + suffix)
        if found is None:
            fail(f"{archive.name} has no {program + suffix}")
        # pip installs .data/scripts/ into the environment's bin/ (Scripts\ on Windows).
        entries.append((f"{name}.data/scripts/{program}{suffix}", found[0], True))
    # .data/data/ goes to the environment's prefix: <prefix>/share/cx/install-channel sits at
    # ../share/cx/ from the programs, where `cx self update` looks.
    entries.append((f"{name}.data/data/share/cx/install-channel", (CHANNEL_PYPI + "\n").encode(), False))
    for member, (data, _) in sorted(files.items()):
        if member.startswith("share/man/man1/") and member.endswith(".1"):
            entries.append((f"{name}.data/data/{member}", data, False))
    readme = (HERE / "pypi" / "README.md").read_text(encoding="utf-8")
    metadata = (
        "Metadata-Version: 2.1\n"
        "Name: cx-bin\n"
        f"Version: {version}\n"
        f"Summary: {SUMMARY}\n"
        f"Home-page: {REPOSITORY}\n"
        "License: Apache-2.0\n"
        f"Project-URL: Documentation, https://akj7.github.io/cortex/\n"
        f"Project-URL: Source, {REPOSITORY}\n"
        "Classifier: License :: OSI Approved :: Apache Software License\n"
        "Classifier: Programming Language :: C\n"
        "Classifier: Programming Language :: C++\n"
        "Classifier: Topic :: Software Development :: Build Tools\n"
        "Description-Content-Type: text/markdown\n"
        "\n" + readme
    )
    dist_info = f"{name}.dist-info"
    entries.append((f"{dist_info}/METADATA", metadata.encode(), False))
    if "LICENSE" in files:
        entries.append((f"{dist_info}/LICENSE", files["LICENSE"][0], False))
    wheel_text = "Wheel-Version: 1.0\nGenerator: cx packaging/render.py\nRoot-Is-Purelib: false\n"
    for one in tag.split("."):
        wheel_text += f"Tag: py3-none-{one}\n"
    entries.append((f"{dist_info}/WHEEL", wheel_text.encode(), False))
    record = "".join(f"{path},{record_hash(data)},{len(data)}\n" for path, data, _ in entries)
    record += f"{dist_info}/RECORD,,\n"
    entries.append((f"{dist_info}/RECORD", record.encode(), False))

    out.mkdir(parents=True, exist_ok=True)
    target = out / f"{name}-py3-none-{tag}.whl"
    when = epoch_time()
    with zipfile.ZipFile(target, "w", compression=zipfile.ZIP_DEFLATED) as z:
        for path, data, executable in entries:
            info = zipfile.ZipInfo(path, date_time=when)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = ((stat.S_IFREG | (0o755 if executable else 0o644)) & 0xFFFF) << 16
            z.writestr(info, data)
    return target


def main(argv: list[str]) -> int:
    if len(argv) != 3:
        print(__doc__.strip().splitlines()[0], file=sys.stderr)
        return 2
    dist, out = Path(argv[1]), Path(argv[2])
    release = read_release(dist)
    if out.exists():
        shutil.rmtree(out)

    write(out / "homebrew" / "cx.rb", render(HERE / "homebrew" / "cx.rb.in", release))
    scoop = render(HERE / "scoop" / "cx.json.in", release)
    json.loads(scoop)  # a broken template must not reach the bucket
    write(out / "scoop" / "cx.json", scoop)
    for template in sorted((HERE / "winget").glob("*.yaml.in")):
        write(out / "winget" / template.name.removesuffix(".in"), render(template, release))
    write(out / "aur" / "PKGBUILD", render(HERE / "aur" / "PKGBUILD.in", release))
    write(out / "aur" / ".SRCINFO", render(HERE / "aur" / ".SRCINFO.in", release))

    nix = {
        "version": release["version"],
        "assets": {
            platform: {"url": asset["url"], "sha256": asset["sha256"]}
            for platform, asset in sorted(release["assets"].items())
            if not platform.startswith("windows")
        },
    }
    write(out / "nix" / "release.json", json.dumps(nix, indent=2) + "\n")

    for platform, asset in sorted(release["assets"].items()):
        if asset["path"] is None:
            fail(f"{asset['file']} is not in {dist}; the wheels and the image need every archive")
        if platform in WHEEL_TAGS:
            wheel(release, platform, asset["path"], out / "pypi")

    docker = out / "docker"
    docker.mkdir(parents=True)
    shutil.copy(HERE / "docker" / "Dockerfile", docker / "Dockerfile")
    for platform in ("linux-x86_64", "linux-aarch64"):
        if platform not in release["assets"]:
            fail(f"the release has no {platform} archive, which the Docker image needs")
        shutil.copy(release["assets"][platform]["path"], docker / release["assets"][platform]["file"])

    for path in sorted(p for p in out.rglob("*") if p.is_file()):
        print(path.relative_to(out))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
