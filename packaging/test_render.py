#!/usr/bin/env python3
"""Checks packaging/render.py on a fake release: python3 -I packaging/test_render.py

ci.yml runs it, so a broken template fails a pull request instead of a release.
"""

from __future__ import annotations

import hashlib
import io
import json
import subprocess
import sys
import tarfile
import tempfile
import tomllib
import unittest
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
VERSION = "1.5.0"
UNIX = ["linux-aarch64", "linux-x86_64", "macos-aarch64", "macos-x86_64"]


def fake_release(dist: Path) -> None:
    dist.mkdir(parents=True)
    files = []
    for platform in UNIX:
        top = f"cx-{VERSION}-{platform}"
        with tarfile.open(dist / f"{top}.tar.gz", "w:gz") as t:
            for name, data, mode in [
                ("cx", b"\x7fELF cx", 0o755),
                ("cx-registry", b"\x7fELF cx-registry", 0o755),
                ("LICENSE", b"Apache License", 0o644),
                ("completions/cx.bash", b"# bash", 0o644),
                ("share/man/man1/cx.1", b".TH CX 1", 0o644),
            ]:
                info = tarfile.TarInfo(f"{top}/{name}")
                info.size, info.mode = len(data), mode
                t.addfile(info, io.BytesIO(data))
        files.append((platform, f"{top}.tar.gz"))
    top = f"cx-{VERSION}-windows-x86_64"
    with zipfile.ZipFile(dist / f"{top}.zip", "w") as z:
        z.writestr(f"{top}/cx.exe", b"MZ cx")
        z.writestr(f"{top}/cx-registry.exe", b"MZ cx-registry")
    files.append(("windows-x86_64", f"{top}.zip"))
    text = f'version = "{VERSION}"\n'
    for platform, file in sorted(files):
        digest = hashlib.sha256((dist / file).read_bytes()).hexdigest()
        text += f'\n[[asset]]\nplatform = "{platform}"\nfile = "{file}"\nsha256 = "{digest}"\n'
    (dist / "cx-release.toml").write_text(text)


class RenderTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.tmp = tempfile.TemporaryDirectory()
        root = Path(cls.tmp.name)
        fake_release(root / "dist")
        cls.out = root / "out"
        subprocess.run([sys.executable, "-I", str(HERE / "render.py"), str(root / "dist"), str(cls.out)],
                       check=True, stdout=subprocess.DEVNULL, env={"SOURCE_DATE_EPOCH": "1700000000"})
        release = tomllib.loads((root / "dist" / "cx-release.toml").read_text())
        cls.sums = {a["platform"]: a["sha256"] for a in release["asset"]}

    @classmethod
    def tearDownClass(cls) -> None:
        cls.tmp.cleanup()

    def test_no_placeholder_is_left(self) -> None:
        for path in self.out.rglob("*"):
            if path.is_file() and path.suffix not in (".whl", ".gz"):
                self.assertNotRegex(path.read_text(), r"@[A-Z0-9_]+@", path.name)

    def test_every_channel_names_the_release_archives(self) -> None:
        formula = (self.out / "homebrew" / "cx.rb").read_text()
        pkgbuild = (self.out / "aur" / "PKGBUILD").read_text()
        for platform in UNIX:
            self.assertIn(self.sums[platform], formula)
        for platform in ("linux-x86_64", "linux-aarch64"):
            self.assertIn(self.sums[platform], pkgbuild)
        scoop = json.loads((self.out / "scoop" / "cx.json").read_text())
        self.assertEqual(scoop["architecture"]["64bit"]["hash"], self.sums["windows-x86_64"])
        installer = (self.out / "winget" / "AKJ7.cx.installer.yaml").read_text()
        self.assertIn(self.sums["windows-x86_64"].upper(), installer)
        nix = json.loads((self.out / "nix" / "release.json").read_text())
        self.assertEqual(nix["version"], VERSION)
        self.assertEqual(sorted(nix["assets"]), UNIX)

    def test_wheels(self) -> None:
        wheels = sorted(p.name for p in (self.out / "pypi").glob("*.whl"))
        self.assertEqual(len(wheels), 5)
        linux = next(self.out.glob("pypi/*manylinux_2_17_x86_64*.whl"))
        with zipfile.ZipFile(linux) as z:
            names = z.namelist()
            self.assertIn(f"cx_bin-{VERSION}.data/scripts/cx", names)
            self.assertIn(f"cx_bin-{VERSION}.data/data/share/cx/install-channel", names)
            self.assertEqual(z.getinfo(f"cx_bin-{VERSION}.data/scripts/cx").external_attr >> 16 & 0o777, 0o755)
            record = z.read(f"cx_bin-{VERSION}.dist-info/RECORD").decode()
            self.assertEqual(len(record.splitlines()), len(names))
            self.assertIn("Tag: py3-none-musllinux_1_1_x86_64", z.read(f"cx_bin-{VERSION}.dist-info/WHEEL").decode())

    def test_docker_context(self) -> None:
        self.assertTrue((self.out / "docker" / "Dockerfile").is_file())
        self.assertTrue((self.out / "docker" / f"cx-{VERSION}-linux-aarch64.tar.gz").is_file())


if __name__ == "__main__":
    unittest.main()
