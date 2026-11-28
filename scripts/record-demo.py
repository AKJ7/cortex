#!/usr/bin/env python3
"""Records the README's demo: `cx new`, `cx add nlohmann_json` and `cx run`, from an empty cache.

    python3 scripts/record-demo.py build/cx            # writes docs/assets/demo.gif (and demo.cast)

The commands really run, in a terminal (a pty) of a fresh temporary directory with its own
CX_HOME, so nlohmann/json is fetched from GitHub on camera; only typing is simulated. Ninja
is installed into that CX_HOME first, off camera, like the compiler. The temporary
directory is shown as `~`. Needs the network and Pillow (`pip install pillow`).
"""

from __future__ import annotations

import fcntl
import json
import os
import pty
import select
import shutil
import struct
import subprocess
import sys
import tempfile
import termios
import time
from pathlib import Path

COLS, ROWS = 92, 23
PROMPT = "\x1b[1;34m~/hello\x1b[0m $ "
TYPE_DELAY = 0.03  # seconds per typed character
PAUSE = 0.45  # after typing a command, before Enter

MAIN_CPP = """#include <nlohmann/json.hpp>
#include <print>

int main() {
    nlohmann::json j = {{"tool", "cx"}, {"fast", true}};
    std::println("{}", j.dump());
}
"""

# (shown command, argv or None for a shell builtin)
SESSION = [
    ("cx new hello", ["cx", "new", "hello"]),
    ("cd hello", None),
    ("cx add nlohmann_json --git https://github.com/nlohmann/json --tag v3.12.0",
     ["cx", "add", "nlohmann_json", "--git", "https://github.com/nlohmann/json", "--tag", "v3.12.0"]),
    ("cat src/main.cpp", ["cat", "src/main.cpp"]),
    ("cx run", ["cx", "run"]),
]


class Recorder:
    def __init__(self) -> None:
        self.start = time.monotonic()
        self.events: list[tuple[float, str]] = []

    def out(self, text: str) -> None:
        self.events.append((time.monotonic() - self.start, text))

    def type(self, text: str) -> None:
        for ch in text:
            self.out(ch)
            time.sleep(TYPE_DELAY)


def run_in_pty(argv: list[str], cwd: Path, env: dict[str, str], rec: Recorder, home: str) -> None:
    pid, fd = pty.fork()
    if pid == 0:
        os.chdir(cwd)
        os.execvpe(argv[0], argv, env)
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", ROWS, COLS, 0, 0))
    while True:
        ready, _, _ = select.select([fd], [], [], 0.05)
        if not ready:
            continue
        try:
            data = os.read(fd, 4096)
        except OSError:
            break
        if not data:
            break
        rec.out(data.decode("utf-8", "replace").replace(home, "~"))
    os.close(fd)
    os.waitpid(pid, 0)


def record(cx: Path, cast: Path) -> list[tuple[float, str]]:
    work = Path(tempfile.mkdtemp(prefix="cx-demo-")).resolve()
    try:
        env = {k: v for k, v in os.environ.items() if k not in ("NO_COLOR", "CX_REGISTRY")}
        env.update(CX_HOME=str(work / ".cx"), XDG_CONFIG_HOME=str(work / ".config"), TERM="xterm-256color",
                   PATH=f"{cx.parent}{os.pathsep}{env.get('PATH', '')}", CLICOLOR_FORCE="1")
        if shutil.which("ninja", path=env["PATH"]) is None:
            subprocess.run([str(cx), "tools", "install", "ninja"], env=env, check=True, capture_output=True)

        rec = Recorder()
        cwd = work
        first_prompt = PROMPT.replace("~/hello", "~")
        for i, (shown, argv) in enumerate(SESSION):
            rec.out(first_prompt if cwd == work else PROMPT)
            time.sleep(0.3 if i else 0.6)
            rec.type(shown)
            time.sleep(PAUSE)
            rec.out("\r\n")
            if argv is None:
                cwd = work / shown.split()[1]
            else:
                if argv[0] == "cat":
                    (cwd / "src/main.cpp").write_text(MAIN_CPP)  # the edit, between `cx add` and `cx run`
                run_in_pty(argv, cwd, env, rec, str(work))
        rec.out(PROMPT)
        time.sleep(2.0)
        rec.out("")  # hold the last frame
    finally:
        shutil.rmtree(work, ignore_errors=True)

    with cast.open("w") as f:
        f.write(json.dumps({"version": 2, "width": COLS, "height": ROWS, "env": {"TERM": "xterm-256color"}}) + "\n")
        for t, text in rec.events:
            f.write(json.dumps([round(t, 3), "o", text]) + "\n")
    return rec.events


# --- rendering: a minimal terminal (SGR colors, \r, \n, ESC[2K) drawn with Pillow ---------

BG = (24, 26, 33)
FG = (220, 223, 228)
COLORS = {30: (40, 42, 54), 31: (255, 110, 103), 32: (90, 247, 142), 33: (243, 249, 157), 34: (87, 199, 255),
          35: (255, 106, 193), 36: (154, 237, 254), 37: FG}


class Screen:
    def __init__(self) -> None:
        self.lines: list[list[tuple[str, tuple[int, int, int], bool]]] = [[]]
        self.x = 0
        self.fg, self.bold = FG, False

    def feed(self, text: str) -> None:
        i = 0
        while i < len(text):
            ch = text[i]
            if ch == "\x1b" and i + 1 < len(text) and text[i + 1] == "[":
                j = i + 2
                while j < len(text) and not text[j].isalpha():
                    j += 1
                params, op = text[i + 2:j], text[j] if j < len(text) else ""
                if op == "m":
                    for p in [int(p) if p else 0 for p in params.split(";")]:
                        if p == 0:
                            self.fg, self.bold = FG, False
                        elif p == 1:
                            self.bold = True
                        elif p in COLORS:
                            self.fg = COLORS[p]
                elif op == "K":
                    self.lines[-1] = self.lines[-1][: self.x] if params in ("", "0") else []
                i = j + 1
                continue
            if ch == "\r":
                self.x = 0
            elif ch == "\n":
                self.lines.append([])
                self.x = 0
            elif ch >= " ":
                line = self.lines[-1]
                line.extend([(" ", FG, False)] * (self.x - len(line)))
                cell = (ch, self.fg, self.bold)
                if self.x < len(line):
                    line[self.x] = cell
                else:
                    line.append(cell)
                self.x += 1
            i += 1
        self.lines = self.lines[-ROWS:]


def render(events: list[tuple[float, str]], gif: Path) -> None:
    from PIL import Image, ImageDraw, ImageFont

    def font(names: list[str], size: int):
        for name in names:
            try:
                return ImageFont.truetype(name, size)
            except OSError:
                continue
        return ImageFont.load_default()

    size = 15
    regular = font(["DejaVuSansMono.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf", "Menlo.ttc"], size)
    bold = font(["DejaVuSansMono-Bold.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf"], size)
    cw = round(regular.getlength("M"))
    ch = round(size * 1.35)
    pad, bar = 18, 30
    width, height = COLS * cw + 2 * pad, ROWS * ch + 2 * pad + bar

    def frame(screen: Screen) -> Image.Image:
        img = Image.new("RGB", (width, height), (13, 14, 18))
        d = ImageDraw.Draw(img)
        d.rounded_rectangle([0, 0, width - 1, height - 1], radius=10, fill=BG)
        for k, color in enumerate([(255, 95, 86), (255, 189, 46), (39, 201, 63)]):
            d.ellipse([pad + k * 20, 10, pad + k * 20 + 12, 22], fill=color)
        top = bar + pad // 2
        for row, line in enumerate(screen.lines):
            for col, (c, fg, b) in enumerate(line):
                if c != " ":
                    d.text((pad + col * cw, top + row * ch), c, font=bold if b else regular, fill=fg)
        row = len(screen.lines) - 1
        d.rectangle([pad + screen.x * cw, top + row * ch + 2, pad + screen.x * cw + cw - 1, top + row * ch + ch - 3],
                    fill=(180, 184, 190))
        return img

    # One frame per moment where the screen changed; GIF delays are in 10 ms steps.
    screen = Screen()
    frames: list[Image.Image] = []
    durations: list[int] = []
    for k, (t, text) in enumerate(events):
        screen.feed(text)
        until = events[k + 1][0] if k + 1 < len(events) else t + 0.01
        ms = max(20, round((until - t) * 100) * 10)
        frames.append(frame(screen))
        durations.append(ms)

    palette = frames[-1].quantize(colors=128, method=Image.Quantize.MEDIANCUT)
    paletted = [f.quantize(palette=palette, dither=Image.Dither.NONE) for f in frames]
    paletted[0].save(gif, save_all=True, append_images=paletted[1:], duration=durations, loop=0, optimize=True)


def main() -> None:
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    cx = Path(sys.argv[1]).resolve()
    out = Path(__file__).resolve().parent.parent / "docs" / "assets"
    out.mkdir(parents=True, exist_ok=True)
    events = record(cx, out / "demo.cast")
    render(events, out / "demo.gif")
    print(f"{out / 'demo.gif'}: {events[-1][0]:.1f} s, {(out / 'demo.gif').stat().st_size // 1024} KiB")


if __name__ == "__main__":
    main()
