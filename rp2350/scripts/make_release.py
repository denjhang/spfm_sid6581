"""打包 v1.9 的 bin 与 src 两个 zip。

沿用 v1.3/v1.4 的做法（本仓库没有 zip.exe，也没有压缩工具链）：
用 Python 的 zipfile 直接写。Windows 路径要用反斜杠，/tmp 在 Python 里
不可见，所以全部用仓库内的 build/ 目录中转。
"""
import os
import zipfile

ROOT = r"E:\working\zcode-projects\spfm_sid6581"
OUT_BIN = os.path.join(ROOT, "spfm_sid6581-rp2350-v1.9-bin.zip")
OUT_SRC = os.path.join(ROOT, "spfm_sid6581-rp2350-v1.9-src.zip")

# 固件产物 + 上位机工具
BIN_FILES = [
    ("rp2350/build/rpfm_sid_player.uf2", "firmware/rpfm_sid_player.uf2"),
    ("rp2350/build/rpfm_sid_player.bin", "firmware/rpfm_sid_player.bin"),
    ("rp2350/build/led_test.uf2",        "firmware/led_test.uf2"),
    ("rp2350/build/flashprobe.uf2",      "firmware/flashprobe.uf2"),
    ("rp2350/build/lfstest.uf2",         "firmware/lfstest.uf2"),
    ("rp2350/build/demo_app.elf",        "firmware/demo_app.elf"),
    ("build/rpfm_sid.exe",               "host/rpfm_sid.exe"),
    ("build/rpfm_fs.exe",                "host/rpfm_fs.exe"),
    ("build/flashprobe.exe",             "host/flashprobe.exe"),
    ("build/lfstest.exe",                "host/lfstest.exe"),
    ("rp2350/tools/rpfm_bootsel.exe",    "host/rpfm_bootsel.exe"),
]

# 源码：只要项目自己的，不含 pico-sdk / third_party / refs / sid 音频
SRC_DIRS = [
    "rp2350/src",
    "rp2350/tools",
    "rp2350/scripts",
    "src",
    "docs",
]
SRC_FILES = [
    "rp2350/CMakeLists.txt",
    "rp2350/README.md",
    "rp2350/pico_sdk_config.h",
    "rp2350/pico_sdk_import.cmake",
    "README.md",
]
# 需要排除的（构建产出、大文件、隐私）
SKIP_EXT = {".o", ".obj", ".a", ".exe", ".elf", ".uf2", ".bin", ".hex",
            ".map", ".dis", ".pyc", ".log"}
SKIP_NAMES = {"__pycache__", ".git"}


def add_file(zf, abspath, arcname):
    if not os.path.isfile(abspath):
        print("  MISSING", abspath)
        return False
    zf.write(abspath, arcname)
    return True


def make_bin():
    with zipfile.ZipFile(OUT_BIN, "w", zipfile.ZIP_DEFLATED) as zf:
        for rel, arc in BIN_FILES:
            add_file(zf, os.path.join(ROOT, rel.replace("/", os.sep)), arc)
    print("bin:", OUT_BIN, os.path.getsize(OUT_BIN), "B")


def make_src():
    n = 0
    with zipfile.ZipFile(OUT_SRC, "w", zipfile.ZIP_DEFLATED) as zf:
        for rel in SRC_FILES:
            p = os.path.join(ROOT, rel.replace("/", os.sep))
            if add_file(zf, p, rel):
                n += 1
        for d in SRC_DIRS:
            base = os.path.join(ROOT, d.replace("/", os.sep))
            for dirpath, dirnames, filenames in os.walk(base):
                dirnames[:] = [x for x in dirnames if x not in SKIP_NAMES]
                for fn in filenames:
                    ext = os.path.splitext(fn)[1].lower()
                    if ext in SKIP_EXT:
                        continue
                    full = os.path.join(dirpath, fn)
                    arc = os.path.relpath(full, ROOT).replace(os.sep, "/")
                    zf.write(full, arc)
                    n += 1
    print("src:", OUT_SRC, os.path.getsize(OUT_SRC), "B,", n, "files")


if __name__ == "__main__":
    make_bin()
    make_src()
