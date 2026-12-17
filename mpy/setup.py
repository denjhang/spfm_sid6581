"""Install pinned build inputs under build/mpy-tools without changing PATH."""
import hashlib
import sys
import zipfile

from dev import BIN, ARM, CACHE, SRC, TOOLS, run


def archive(name, url, digest):
    path = TOOLS / name
    if not path.exists():
        tmp = path.with_suffix(".part")
        run("curl.exe", "--ssl-revoke-best-effort", "-fLSs", "--retry", "3",
            "--proto", "=https", url, "-o", tmp)
        tmp.replace(path)
    with path.open("rb") as file:
        if hashlib.file_digest(file, "sha256").hexdigest() != digest:
            raise SystemExit(f"SHA256 mismatch: {path}")
    return path


if __name__ == "__main__":
    for exe in [BIN / "cmake.exe", BIN / "ninja.exe", ARM / "bin/arm-none-eabi-gcc.exe",
                ARM / "bin/picotool.exe"]:
        if not exe.exists():
            raise SystemExit(f"Missing {exe}. Check MSYS_ROOT.")
    TOOLS.mkdir(parents=True, exist_ok=True)
    cc = archive("cc.zip",
                 "https://github.com/ccache/ccache/releases/download/v4.14.4/"
                 "ccache-4.14.4-windows-x86_64.zip",
                 "e3084bd3660319dd27d561edb95e33a926b11ca1617985ea50ed8a2ec24fe80e")
    if not CACHE.exists():
        with zipfile.ZipFile(cc) as package:
            package.extractall(TOOLS)
    mp = archive("mp.tar.xz",
                 "https://micropython.org/resources/source/micropython-1.26.1.tar.xz",
                 "12be6514df6272c0fcb328122b534af6b12abdd52435c19f40ee1707cc43ac98")
    if not (SRC / "tools/makemanifest.py").exists():
        run("tar.exe", "-xf", mp, "-C", TOOLS)
    cross = TOOLS / "cross"
    if not (cross / "mpy_cross/mpy-cross.exe").exists():
        run(sys.executable, "-m", "pip", "install", "--target", cross,
            "mpy-cross==1.26.1.post2")
    deps = TOOLS / "ui-deps"
    if not (deps / "elftools/elf/elffile.py").exists():
        run(sys.executable, "-m", "pip", "install", "--target", deps, "pyelftools==0.32")
    run(CACHE, "--version")
    run(cross / "mpy_cross/mpy-cross.exe", "--version")
