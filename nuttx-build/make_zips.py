"""打包 nuttx-v1.1 的 bin 与 src 两个 zip。

沿用 rp2350/scripts/make_release.py 的做法：本仓库没有 zip.exe，
用 Python 的 zipfile 直接写。

nuttx-v1.1 相对 v1.0 的全部内容：
  - USB HID 设备类（RPFM 协议），和 CDC 同时枚举
  - CDC Union functional descriptor 在复合下补上
  - rp23xx_usbguard.c：20 s 没枚举自动回 BOOTSEL + CMD_BOOTSEL
"""
import os
import zipfile

ROOT = r"E:\working\zcode-projects\spfm_sid6581"
TAG = "nuttx-v1.1"

OUT_BIN = os.path.join(ROOT, f"spfm_sid6581-{TAG}-bin.zip")
OUT_SRC = os.path.join(ROOT, f"spfm_sid6581-{TAG}-src.zip")

# 固件产物 + 上位机工具
BIN_FILES = [
    ("nuttx-build/nuttx-usbnsh-hidproto.uf2",  "firmware/nuttx-usbnsh-hidproto.uf2"),
    ("nuttx-build/nuttx-usbnsh-hidproto.config", "firmware/nuttx-usbnsh-hidproto.config"),
    ("nuttx-build/nuttx-recovery-cdc-only.uf2", "firmware/nuttx-recovery-cdc-only.uf2"),
    ("nuttx-build/nuttx-usbnsh-elf.uf2",       "firmware/nuttx-usbnsh-elf.uf2"),
    ("build/hidbench.exe",                     "host/hidbench.exe"),
    ("build/qprobe.exe",                       "host/qprobe.exe"),
    ("rp2350/tools/rpfm_bootsel.exe",          "host/rpfm_bootsel.exe"),
]

# 源码：只要 NuttX 移植层与协议实现，不含 NuttX 本体（在 WSL 里）也不含 refs
SRC_DIRS = [
    "nuttx-build/nuttx-patch",
    "docs",
]
SRC_FILES = [
    "nuttx-build/apply_hiddev.sh",
    "nuttx-build/nsh.py",
    "nuttx-build/make_release_gh.py",
    "nuttx-build/make_zips.py",
]

SKIP_EXT = {".o", ".obj", ".a", ".elf", ".uf2", ".bin", ".hex",
            ".map", ".dis", ".pyc", ".log", ".exe"}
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
            add_file(zf, os.path.join(ROOT, rel), arc)
        # 说明文件
        for doc in ("docs/NuttX_USBHID_RPFM_实测.md",
                    "docs/NuttX_ELF热加载_实测.md"):
            add_file(zf, os.path.join(ROOT, doc),
                     os.path.join("docs", os.path.basename(doc)))
    print("bin:", OUT_BIN, os.path.getsize(OUT_BIN), "B")


def make_src():
    n = 0
    with zipfile.ZipFile(OUT_SRC, "w", zipfile.ZIP_DEFLATED) as zf:
        for d in SRC_DIRS:
            base = os.path.join(ROOT, d)
            for dirpath, dirnames, filenames in os.walk(base):
                dirnames[:] = [x for x in dirnames if x not in SKIP_NAMES]
                for fn in filenames:
                    if os.path.splitext(fn)[1].lower() in SKIP_EXT:
                        continue
                    full = os.path.join(dirpath, fn)
                    arc = os.path.relpath(full, ROOT)
                    zf.write(full, arc)
                    n += 1
        for rel in SRC_FILES:
            if add_file(zf, os.path.join(ROOT, rel), rel):
                n += 1
    print("src:", OUT_SRC, os.path.getsize(OUT_SRC), "B,", n, "files")


if __name__ == "__main__":
    make_bin()
    make_src()
