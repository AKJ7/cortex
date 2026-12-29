#!/usr/bin/env bash
# Performance budgets for cx. Usage: perf.sh /path/to/cx [/path/to/base/cx]
#
# Times what users wait for, offline and with a warm cache, and fails when a measurement is over its
# budget. With a second cx (the base branch's, built the same way) both run in turns on the same
# machine, and a measurement also fails when it got slower than the base by more than the noise.
# Use release builds: a debug cx is several times slower. Takes about a minute.
#
#   CX_PERF_RUNS=15      runs of each quick measurement (those that compile run a third as often)
#   CX_PERF_SCALE=1      multiplies every budget, for slower machines
#   CX_PERF_JSON=FILE    also writes the results as JSON
set -euo pipefail

CX="$(realpath "$1")"
BASE=""
if [[ $# -gt 1 ]]; then BASE="$(realpath "$2")"; fi
PYTHON="$(command -v python3 || command -v python)"
command -v ninja >/dev/null || { echo "perf.sh needs Ninja in PATH" >&2; exit 2; }
command -v cmake >/dev/null || { echo "perf.sh needs CMake in PATH" >&2; exit 2; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/cx-perf.XXXXXX")"
WORK="$(cd "$WORK" && pwd -P)"
trap 'rm -rf "$WORK"' EXIT
export CX_HOME="$WORK/cx-home" XDG_CONFIG_HOME="$WORK/config" NO_COLOR=1 CX_OFFLINE=1
export CX_CMAKE=system CX_NINJA=system
unset CX_BUILD_BACKEND CFLAGS CXXFLAGS LDFLAGS

# A registry of 30 packages, p01 to p30: each has three versions and needs up to three later ones.
INDEX="$WORK/index"
"$PYTHON" -I - "$INDEX" "$WORK" <<'PY'
import hashlib, io, pathlib, sys, tarfile

index, work = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
(index / "archives").mkdir(parents=True)
(index / "config.toml").write_text('dl = "archives/{name}-{version}.tar.gz"\n')
COUNT = 30
for i in range(1, COUNT + 1):
    name = f"p{i:02}"
    needs = [f"p{j:02}" for j in (i + 1, i + 2, i * 2) if i < j <= COUNT]
    needs = sorted(set(needs))
    dependencies = "".join(f'{n} = "^1"\n' for n in needs)
    entries = ""
    for version in ("1.0.0", "1.1.0", "1.2.0"):
        files = {
            "cx.toml": f'[package]\nname = "{name}"\nversion = "{version}"\n\n[dependencies]\n{dependencies}',
            f"include/{name}/{name}.hpp": f"#pragma once\nint {name}();\n",
            f"src/{name}.cpp": f"#include <{name}/{name}.hpp>\nint {name}() {{ return {i}; }}\n",
        }
        data = io.BytesIO()
        with tarfile.open(fileobj=data, mode="w:gz") as tar:
            for path, text in files.items():
                info = tarfile.TarInfo(f"{name}-{version}/{path}")
                info.size = len(text)
                tar.addfile(info, io.BytesIO(text.encode()))
        (index / "archives" / f"{name}-{version}.tar.gz").write_bytes(data.getvalue())
        entries += (f'[[version]]\nversion = "{version}"\nbuild = "cx"\nlanguage = "c++"\nstandard = 23\n'
                    f'checksum = "sha256:{hashlib.sha256(data.getvalue()).hexdigest()}"\n'
                    f"[version.dependencies]\n{dependencies}\n")
    file = index / "3" / "p" / name
    file.parent.mkdir(parents=True, exist_ok=True)
    file.write_text(entries)

graph = work / "graph"
(graph / "src").mkdir(parents=True)
every = "".join(f'p{i:02} = "^1"\n' for i in range(1, COUNT + 1))
(graph / "cx.toml").write_text(f'[package]\nname = "graph"\n\n[dependencies]\n{every}')
(graph / "src" / "main.cpp").write_text("#include <p01/p01.hpp>\nint main() { return p01() - 1; }\n")

many = work / "many"
(many / "src").mkdir(parents=True)
(many / "cx.toml").write_text('[package]\nname = "many"\n')
for i in range(49):
    (many / "src" / f"f{i:02}.cpp").write_text(f"int f{i:02}() {{ return {i}; }}\n")
(many / "src" / "main.cpp").write_text("int f00();\nint main() { return f00(); }\n")
PY
export CX_REGISTRY="file://$INDEX"

"$PYTHON" -I - "$WORK" "$CX" "$BASE" <<'PY'
import json, os, pathlib, shutil, statistics, subprocess, sys, time

work = pathlib.Path(sys.argv[1])
programs = {"cx": sys.argv[2]} | ({"base": sys.argv[3]} if sys.argv[3] else {})
RUNS = int(os.environ.get("CX_PERF_RUNS", "15"))
SCALE = float(os.environ.get("CX_PERF_SCALE", "1"))


def run(cx, *args, cwd, env=None):
    done = subprocess.run([cx, *args], cwd=cwd, env=os.environ | (env or {}), stdin=subprocess.DEVNULL,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if done.returncode != 0:
        sys.exit(f"`cx {' '.join(args)}` failed:\n{done.stdout.decode(errors='replace')}")


# Every cx works in its own copy, so neither one's changes to target/ are the other's work.
places = {}
for name, cx in programs.items():
    place = work / name
    place.mkdir()
    for project in ("graph", "many"):
        shutil.copytree(work / project, place / project)
        run(cx, "build", cwd=place / project)
    shutil.copytree(place / "many", place / "many-cmake", ignore=shutil.ignore_patterns("target"))
    run(cx, "build", cwd=place / "many-cmake", env={"CX_BUILD_BACKEND": "cmake"})
    places[name] = place


def first_build(backend):
    def measure(cx, place):
        shutil.rmtree(place / "fresh", ignore_errors=True)
        start = time.perf_counter()
        run(cx, "new", "fresh", "--vcs", "none", cwd=place)
        run(cx, "build", cwd=place / "fresh", env={"CX_BUILD_BACKEND": backend})
        return time.perf_counter() - start
    return measure


def command(project, *args, env=None, before=None):
    def measure(cx, place):
        if before:
            before(place / project)
        start = time.perf_counter()
        run(cx, *args, cwd=place / project, env=env)
        return time.perf_counter() - start
    return measure


counter = 0


def change_one_file(project):
    global counter
    counter += 1
    (project / "src" / "f07.cpp").write_text(f"int f07() {{ return {counter}; }}\n")


def forget_lockfile(project):
    (project / "cx.lock").unlink(missing_ok=True)


cmake = {"CX_BUILD_BACKEND": "cmake"}
# (what, budget in ms, share of the runs, measurement). The budgets are ceilings with room for a busy
# CI machine; the comparison with the base finds smaller changes.
MEASUREMENTS = [
    ("cx --version", 10, 1, command("many", "--version")),
    ("cx metadata, 30 packages", 40, 1, command("graph", "metadata")),
    ("cx build, nothing to do, 50 files", 30, 1, command("many", "build")),
    ("cx build, nothing to do, 50 files, CMake", 100, 1, command("many-cmake", "build", env=cmake)),
    ("cx build, nothing to do, 30 packages", 60, 1, command("graph", "build")),
    ("cx run, nothing to do, 50 files", 40, 1, command("many", "run")),
    ("cx lock, no cx.lock, 30 packages", 40, 1, command("graph", "lock", before=forget_lockfile)),
    ("cx build, one of 50 files changed", 250, 3, command("many", "build", before=change_one_file)),
    ("cx new and first cx build", 2500, 3, first_build("ninja")),
    ("cx new and first cx build, CMake", 4000, 3, first_build("cmake")),
]

results, failures = [], []
print(f"{'':42} {'budget':>8} " + " ".join(f"{name:>17}" for name in programs))
for what, budget, share, measure in MEASUREMENTS:
    budget *= SCALE
    times = {name: [] for name in programs}
    for i in range(max(5, RUNS // share) + 1):
        # In turns, and in the other order each time, so a busy moment hits both.
        for name in (list(programs) if i % 2 == 0 else reversed(programs)):
            elapsed = measure(programs[name], places[name]) * 1000
            if i > 0:  # the first run only warms the file cache
                times[name].append(elapsed)

    def summary(values):
        quarter = statistics.quantiles(values, n=4)
        return statistics.median(values), quarter[2] - quarter[0]

    median, spread = summary(times["cx"])
    row = {"name": what, "budget_ms": budget, "median_ms": median, "spread_ms": spread}
    text = f"{what:42} {budget:6.0f}ms {median:8.1f} ±{spread:5.1f}ms"
    if median - spread > budget:
        failures.append(f"`{what}` takes {median:.1f} ms; the budget is {budget:.0f} ms")
    if "base" in times:
        base, base_spread = summary(times["base"])
        row |= {"base_median_ms": base, "base_spread_ms": base_spread}
        text += f" {base:8.1f} ±{base_spread:5.1f}ms {(median / base - 1) * 100:+6.1f}%"
        # Inside the two runs' spreads is noise, and so is what nobody could notice.
        if median - base > max(spread + base_spread, base * 0.1, 2):
            failures.append(f"`{what}` got slower: {base:.1f} ms before, {median:.1f} ms now")
    print(text, flush=True)
    results.append(row)

if path := os.environ.get("CX_PERF_JSON"):
    pathlib.Path(path).write_text(json.dumps({"format_version": 1, "measurements": results}, indent=2) + "\n")
if failures:
    sys.exit("\n" + "\n".join(f"FAIL: {f}" for f in failures))
print("\nevery measurement is within its budget" + (" and as fast as the base" if "base" in programs else ""))
PY
