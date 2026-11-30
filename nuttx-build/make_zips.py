"""打包 nuttx-v1.2 的 bin 与 src 两个 zip。

沿用 rp2350/scripts/make_release.py 的做法：本仓库没有 zip.exe，
用 Python 的 zipfile 直接写。

nuttx-v1.2 相对 v1.1 的全部内容：
  - HID 延迟应答（hiddev_deferredreply），文件传输真正通了
  - 4 KB / 64 KB / 1 MB / 3 MB 往返 md5 全对，写 68-81 KB/s、读 82-95 KB/s
  - usbguard 加 /dev/watchdog0（10 s），卡死能自愈
  - rpfm_link.c 的 2 秒轮询删掉，退回 v1.9 的一次往返
"""
import os
import zipfile

ROOT = r"E:\working\zcode-projects\spfm_sid6581"
TAG = "nuttx-v1.2"

OUT_BIN = os.path.join(ROOT, f"spfm_sid6581-{TAG}-bin.zip")
OUT_SRC = os.path.join(ROOT, f"spfm_sid6581-{TAG}-src.zip")

# 固件产物 + 上位机工具
BIN_FILES = [
    ("nuttx-build/nuttx-usbnsh-fs.uf2",        "firmware/nuttx-usbnsh-fs.uf2"),
    ("nuttx-build/nuttx-usbnsh-fs.config",     "firmware/nuttx-usbnsh-fs.config"),
    # 救砖用的 CDC-only 固件：复合描述符再出问题时烧它
    ("nuttx-build/nuttx-recovery-cdc-only.uf2", "firmware/nuttx-recovery-cdc-only.uf2"),
    # 上一个版本，留作对照
    ("nuttx-build/nuttx-usbnsh-hidproto.uf2",  "firmware/nuttx-usbnsh-hidproto.uf2"),
    ("build/hidbench.exe",                     "host/hidbench.exe"),
    ("build/qprobe.exe",                       "host/qprobe.exe"),
    ("build/rpfm_fs.exe",                      "host/rpfm_fs.exe"),
    ("build/rpfm_bootsel.exe",                 "host/rpfm_bootsel.exe"),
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
    "rp2350/tools/rpfm_link.c",
    "rp2350/tools/rpfm_link.h",
    "rp2350/tools/rpfm_fs.c",
    "rp2350/tools/rpfm_bootsel.c",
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
