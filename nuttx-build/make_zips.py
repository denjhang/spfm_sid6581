"""打包 nuttx-v1.4 的 bin 与 src 两个 zip。

nuttx-v1.5：所有外设一次开全
  - 一次性开好底层：GPIO 字符设备（27 条线）、I2C0（20/17）、
    WS2812（16，4 颗）、ELF 内核符号表（799 项）
  - 板载灯永久熄灭（LED_STACKCREATED 从 1 改 0 + 早初始化拉低）
  - 七个热加载 ELF app：hello / gpiotest / oled / gpiodump / ledoff / ledprobe / watch
  - SH1107 128x128 屏走 /dev/i2c0，已点亮 16 页
  - 三份新文档：底层基线、热加载应用开发指南、板载灯与 WS2812 关闭
"""
import os
import zipfile

ROOT = r"E:\working\zcode-projects\spfm_sid6581"
TAG = "nuttx-v1.5"

OUT_BIN = os.path.join(ROOT, f"spfm_sid6581-{TAG}-bin.zip")
OUT_SRC = os.path.join(ROOT, f"spfm_sid6581-{TAG}-src.zip")

# 固件产物 + 上位机工具 + 已编好的热加载 app
BIN_FILES = [
    ("nuttx-build/nuttx-usbnsh-all.uf2",        "firmware/nuttx-usbnsh-all.uf2"),
    ("nuttx-build/nuttx-usbnsh-all.config",     "firmware/nuttx-usbnsh-all.config"),
    # 救砖用的 CDC-only 固件
    ("nuttx-build/nuttx-recovery-cdc-only.uf2", "firmware/nuttx-recovery-cdc-only.uf2"),
    # 上一个版本，留作对照（有心跳灯、无 /dev/gpio）
    ("backup/uf2/nuttx-v1.3-heartbeat.uf2",     "firmware/prev-v1.3-heartbeat.uf2"),
    ("build/hidbench.exe",                      "host/hidbench.exe"),
    ("build/qprobe.exe",                        "host/qprobe.exe"),
    ("build/rpfm_fs.exe",                       "host/rpfm_fs.exe"),
    ("build/rpfm_bootsel.exe",                  "host/rpfm_bootsel.exe"),
    # 已经编好的热加载 app，可以直接 put 上去
    ("nuttx-build/tmp/hello.elf",               "apps/hello"),
    ("nuttx-build/tmp/gpiotest.elf",            "apps/gpiotest"),
    ("nuttx-build/tmp/oled.elf",                "apps/oled"),
    ("nuttx-build/tmp/gpiodump.elf",            "apps/gpiodump"),
    ("nuttx-build/tmp/ledoff.elf",              "apps/ledoff"),
    ("nuttx-build/tmp/ledprobe.elf",            "apps/ledprobe"),
    ("nuttx-build/tmp/watch.elf",               "apps/watch"),
    ("nuttx-build/tmp/oled_console.elf",        "apps/oled_console"),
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
    "nuttx-build/tmp/mkapp.sh",
    "nuttx-build/tmp/cfg_all.py",
    "nuttx-build/tmp/rebuild.sh",
    "nuttx-build/tmp/buildall.sh",
    "nuttx-build/tmp/inventory.sh",
    "rp2350/tools/rpfm_link.c",
    "rp2350/tools/rpfm_link.h",
    "rp2350/tools/rpfm_fs.c",
    "rp2350/tools/rpfm_bootsel.c",
]

SKIP_EXT = {".o", ".obj", ".a", ".elf", ".uf2", ".bin", ".hex",
            ".map", ".dis", ".pyc", ".log", ".exe"}
SKIP_NAMES = {"__pycache__", ".git"}

DOCS_BIN = (
    "docs/NuttX_外设全开清单.md",
    "docs/NuttX_底层一次性基线.md",
    "docs/NuttX_热加载应用开发指南.md",
    "docs/NuttX_板载灯与WS2812关闭.md",
    "docs/NuttX_上板操作手册.md",
    "docs/NuttX_USBHID_RPFM_实测.md",
    "docs/NuttX_ELF热加载_实测.md",
)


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
        for doc in DOCS_BIN:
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
