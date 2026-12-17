"""Native Windows RP2350 build and preview commands."""
import argparse
import datetime
import hashlib
import json
import os
import re
from pathlib import Path
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "build/mpy-tools"
SRC = TOOLS / "micropython-1.26.1"
OUT = ROOT / "build/mpy-pico2"
DIST = ROOT / "build/mpy-firmware"
MSYS = Path(os.getenv("MSYS_ROOT", "D:/msys64"))
ARM = MSYS / "ucrt64"
BIN = MSYS / "mingw64/bin"
CACHE = TOOLS / "ccache-4.14.4-windows-x86_64/ccache.exe"


def run(*args):
    flags = 0 if args[0] == "mpremote" else subprocess.BELOW_NORMAL_PRIORITY_CLASS
    subprocess.run(args, check=True, cwd=ROOT, creationflags=flags)


def prepare_rules():
    rules = SRC / "py/mkrules.cmake"
    if not rules.exists() or not CACHE.exists():
        raise SystemExit("Run python mpy/setup.py first.")
    old = rules.read_text()
    if "spfm-qstr.cmake" in old:
        return
    helper = Path(__file__).with_name("qstr.py").as_posix()
    fragment = Path(__file__).with_name("spfm-qstr.cmake").as_posix()
    start = old.index("# Generate qstrs")
    end = old.index("add_custom_command(\n    OUTPUT ${MICROPY_QSTRDEFS_SPLIT}", start)
    old = old[:start] + f'include("{fragment}")\n' + old[end:]
    lines = []
    for line in old.splitlines():
        if "COMMAND cat " in line:
            line = '    COMMAND ${Python3_EXECUTABLE} "' + helper + '" filter ${CMAKE_C_COMPILER} ${MICROPY_QSTRDEFS_PREPROCESSED} ${MICROPY_QSTRDEFS_PY} ${MICROPY_QSTRDEFS_PORT} ${MICROPY_QSTRDEFS_COLLECTED}'
        lines.append(line.replace("COMMAND touch ", "COMMAND ${CMAKE_COMMAND} -E touch "))
    rules.write_text("\n".join(lines) + "\n")


def check_inputs():
    config = (SRC / "py/mpconfig.h").read_text()
    version = tuple(re.search(rf"#define MICROPY_VERSION_{part}\s+(\d+)", config)[1]
                    for part in ("MAJOR", "MINOR", "MICRO"))
    if version != ("1", "26", "1"):
        raise SystemExit(f"Expected pinned MicroPython 1.26.1, got {version}")
    # Locally installed toolchains may be replaced by a system package manager.
    tools = [ARM / "bin/arm-none-eabi-gcc.exe", ARM / "bin/arm-none-eabi-g++.exe",
             BIN / "cmake.exe", BIN / "ninja.exe", ARM / "bin/picotool.exe",
             CACHE, TOOLS / "cross/mpy_cross/mpy-cross.exe"]
    state = {str(p): [p.stat().st_size, p.stat().st_mtime_ns] for p in tools}
    lock = TOOLS / "local-tools.json"
    if not lock.exists():
        lock.write_text(json.dumps(state, indent=2))
    else:
        old = json.loads(lock.read_text())
        changed = [name for name in state if old.get(name) != state[name]]
        if changed:
            raise SystemExit("Toolchain changed. Build stopped before recompiling: " +
                             ", ".join(changed))


def build(jobs, configure):
    prepare_rules()
    check_inputs()
    # Keep mpversion.h stable overnight. Both variants share the first build date.
    epoch = TOOLS / "build-epoch.txt"
    if not epoch.exists():
        day = datetime.date.today()
        start = datetime.datetime.combine(day, datetime.time(), datetime.timezone.utc)
        epoch.write_text(str(int(start.timestamp())))
    os.environ.setdefault("SOURCE_DATE_EPOCH", epoch.read_text().strip())
    os.environ.update(
        PATH=os.pathsep.join([str(ARM / "bin"), str(BIN), os.environ["PATH"]]),
        CCACHE_DIR=str(TOOLS / "cache"), CCACHE_MAXSIZE="5G",
        MICROPY_GIT_TAG="v1.26.1",
        CMAKE_BUILD_PARALLEL_LEVEL=str(jobs), PYTHON_CPU_COUNT=str(jobs),
        MICROPY_MPYCROSS=(TOOLS / "cross/mpy_cross/mpy-cross.exe").as_posix(),
    )
    variants = {size: build_variant(size, jobs, configure) for size in (4, 16)}
    if variants[4] == variants[16]:
        raise SystemExit("Flash variants unexpectedly produced the same UF2")
    DIST.mkdir(exist_ok=True)
    for size, data in variants.items():
        dest = DIST / f"spfm-pico2-{size}M.uf2"
        if not dest.exists() or dest.read_bytes() != data:
            tmp = dest.with_suffix(".tmp")
            tmp.write_bytes(data)
            tmp.replace(dest)
        print(dest, hashlib.sha256(data).hexdigest())


def build_variant(size, jobs, configure):
    out = OUT if size == 4 else OUT.with_name("mpy-pico2-16m")
    board = "RPI_PICO2" if size == 4 else "SPFM_PICO2_16M"
    options = [] if size == 4 else [
        f"-DMICROPY_BOARD_DIR={ROOT.as_posix()}/mpy/boards/{board}"]
    print(f"Building {board} ({size} MiB)", flush=True)
    if configure or not (out / "build.ninja").exists():
        run(BIN / "cmake.exe", "-S", SRC / "ports/rp2", "-B", out, "-G", "Ninja",
            f"-DMICROPY_BOARD={board}", *options, "-DCMAKE_POLICY_VERSION_MINIMUM=3.5",
            "-DFETCHCONTENT_FULLY_DISCONNECTED=ON",
            f"-DPython3_EXECUTABLE={Path(sys.executable).as_posix()}",
            f"-Dpicotool_DIR={ARM.as_posix()}/lib/cmake/picotool",
            f"-Dpioasm_DIR={ROOT.as_posix()}/rp2350/build/pioasm-install/pioasm",
            f"-DCMAKE_C_COMPILER_LAUNCHER={CACHE.as_posix()}",
            f"-DCMAKE_CXX_COMPILER_LAUNCHER={CACHE.as_posix()}")
    run(BIN / "ninja.exe", "-C", out, "-j", str(jobs))
    link_map = (out / "firmware.elf.map").read_bytes()
    flash = re.search(rb"^FLASH\s+0x10000000\s+(0x[0-9a-fA-F]+)", link_map, re.M)
    if not flash or int(flash[1], 16) != size * 1024**2:
        raise SystemExit(f"Wrong FLASH region for {board}")
    if (out / "firmware.bin").stat().st_size > 1024**2:
        raise SystemExit(f"{board} image exceeds the 1 MiB firmware region")
    return (out / "firmware.uf2").read_bytes()


def flash(port):
    """Use an explicit MicroPython port or a single board already in BOOTSEL."""
    tool = ARM / "bin/picotool.exe"
    if port:
        run("mpremote", "connect", port, "bootloader")
    for _ in range(20 if port else 1):
        info = subprocess.run([tool, "info", "-a"], capture_output=True)
        if info.returncode == 0:
            break
        time.sleep(0.5)
    if info.returncode:
        raise SystemExit("No unique BOOTSEL device. Check picotool info -a.")
    sizes = re.findall(rb"flash size:\s+(\d+)K\b", info.stdout)
    if sizes not in ([b"4096"], [b"16384"]) or not re.search(rb"type:\s+RP2350\b", info.stdout):
        raise SystemExit("Expected one RP2350 with 4 or 16 MiB flash")
    size = int(sizes[0]) // 1024
    image = DIST / f"spfm-pico2-{size}M.uf2"
    print(f"Detected {size} MiB, loading {image}", flush=True)
    run(tool, "load", "-v", image)
    run(tool, "reboot")


def preview(script, port, watch):
    previous = None
    while True:
        try:
            content = script.read_bytes()
        except FileNotFoundError:
            if not watch:
                raise
            time.sleep(0.2)
            continue
        digest = hashlib.sha256(content).hexdigest()
        if digest != previous:
            if watch:
                time.sleep(0.18)
                if not script.exists() or script.read_bytes() != content:
                    continue
            start = time.monotonic()
            try:
                run("mpremote", "connect", port, "run", script)
            except subprocess.CalledProcessError:
                if not watch:
                    raise
                print("Preview failed. Edit the script to retry.", flush=True)
            else:
                print(f"{digest[:8]}: {time.monotonic() - start:.2f}s", flush=True)
            previous = digest
        if not watch:
            return
        time.sleep(0.2)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("action", choices=["build", "stats", "run", "watch", "flash", "ui"])
    parser.add_argument("script", nargs="?", type=Path)
    parser.add_argument("--port")
    parser.add_argument("-j", type=int, choices=range(1, 9), default=3)
    parser.add_argument("--configure", action="store_true")
    args = parser.parse_args()
    start = time.monotonic()
    if args.action == "stats":
        os.environ["CCACHE_DIR"] = str(TOOLS / "cache")
        run(CACHE, "-s")
    elif args.action == "flash":
        flash(args.port)
    elif args.action == "ui":
        subprocess.run([sys.executable, ROOT / "mpy/build_ui.py"], check=True)
        if args.port:
            run("mpremote", "connect", args.port, "fs", "cp",
                "build/mpy-ui/lumen.mpy", ":lumen.mpy", "+",
                "fs", "cp", "mpy/board/sid_bus.py", ":sid_bus.py", "+",
                "fs", "cp", "mpy/board/main.py", ":main.py", "+", "reset")
    elif args.action in ("run", "watch"):
        if not args.port or not args.script:
            parser.error("run requires a script and --port COMx")
        preview(args.script.resolve(), args.port, args.action == "watch")
    else:
        build(args.j, args.configure)
    print(f"{args.action}: {time.monotonic() - start:.2f}s")
