"""打包 nuttx-v1.13 的 bin 与 src 两个 zip。

nuttx-v1.13：屏幕不再"随机死机"
  - I2C 填 FIFO 的无限自旋改成 10 ms 有界等待：排线抖一下只丢一帧
  - USB 枚举后自动拉起 oled_ui：任何复位之后界面自己回来
  - 面板三级自愈：连续失败三轮就整片重初始化 + 整屏重发
  - 复位取证：POWMAN_SCRATCH 心跳（CHIP_RESET 分不出复位类型）
  - 新探针 whyreset / wdtest / scrtest
  - 四向屏幕旋转（0/90/180/270）

nuttx-v1.7：屏幕变成终端
  - serial 层新增 /dev/conmon：控制台字节流镜像（固件 md5 fc1cd8ce...）
  - 新 app oled_term：真终端解析（提示符/输入回显/退格/ANSI/滚屏），21x16
  - apply_conmon.sh 一键把 4 处内核改动打到干净的 NuttX 树上
  - 文档 NuttX_控制台镜像_conmon与屏幕终端.md
"""
import os
import zipfile

ROOT = r"E:\working\zcode-projects\spfm_sid6581"
TAG = "nuttx-v1.13"

OUT_BIN = os.path.join(ROOT, f"spfm_sid6581-{TAG}-bin.zip")
OUT_SRC = os.path.join(ROOT, f"spfm_sid6581-{TAG}-src.zip")

# 固件产物 + 上位机工具 + 已编好的热加载 app
BIN_FILES = [
    ("nuttx-build/nuttx-usbnsh-v114.uf2",       "firmware/nuttx-usbnsh-v1.13.uf2"),
    ("nuttx-build/nuttx-usbnsh-v114.config",    "firmware/nuttx-usbnsh-v1.13.config"),
    # 上一版固件，留作对照（没有自动启动和 I2C 超时）
    ("nuttx-build/nuttx-usbnsh-v112.uf2",       "firmware/prev-v1.12.uf2"),
    # 救砖用的 CDC-only 固件
    ("nuttx-build/nuttx-recovery-cdc-only.uf2", "firmware/nuttx-recovery-cdc-only.uf2"),
    # 上一个版本，留作对照（有心跳灯、无 /dev/gpio）
    ("backup/uf2/nuttx-v1.3-heartbeat.uf2",     "firmware/prev-v1.3-heartbeat.uf2"),
    ("build/hidbench.exe",                      "host/hidbench.exe"),
    ("build/qprobe.exe",                        "host/qprobe.exe"),
    ("build/rpfm_fs.exe",                       "host/rpfm_fs.exe"),
    ("build/rpfm_bootsel.exe",                  "host/rpfm_bootsel.exe"),
    # 已经编好的热加载 app，可以直接 put 上去
    ("nuttx-build/tmp/oled_ui-v112.elf",        "apps/oled_ui"),
    # 诊断探针：复位原因 / 看门狗 / POWMAN_SCRATCH
    ("nuttx-build/tmp/whyreset.elf",             "apps/whyreset"),
    ("nuttx-build/tmp/wdtest.elf",               "apps/wdtest"),
    ("nuttx-build/tmp/scrtest.elf",              "apps/scrtest"),
    ("nuttx-build/tmp/hello.elf",               "apps/hello"),
    ("nuttx-build/tmp/gpiotest.elf",            "apps/gpiotest"),
    ("nuttx-build/tmp/oled.elf",                "apps/oled"),
    ("nuttx-build/tmp/gpiodump.elf",            "apps/gpiodump"),
    ("nuttx-build/tmp/ledoff.elf",              "apps/ledoff"),
    ("nuttx-build/tmp/ledprobe.elf",            "apps/ledprobe"),
    ("nuttx-build/tmp/watch.elf",               "apps/watch"),
    ("nuttx-build/tmp/oled_console.elf",        "apps/oled_console"),
    ("nuttx-build/tmp/oled_music.elf",          "apps/oled_music"),
    ("nuttx-build/tmp/oled_whistle.elf",        "apps/oled_whistle"),
    ("nuttx-build/tmp/oled_term.elf",           "apps/oled_term"),
    ("tools/nsh.ps1",                           "tools/nsh.ps1"),
    # 上位机工具的源码，跟着 bin 包一起发，拿到就能自己重编
    ("rp2350/tools/rpfm_link.h",                "host-src/rpfm_link.h"),
    ("rp2350/tools/rpfm_link.c",                "host-src/rpfm_link.c"),
    ("rp2350/tools/rpfm_fs.c",                  "host-src/rpfm_fs.c"),
    ("rp2350/tools/rpfm_bootsel.c",             "host-src/rpfm_bootsel.c"),
    ("rp2350/tools/hidbench.c",                 "host-src/hidbench.c"),
    ("rp2350/tools/qprobe.c",                   "host-src/qprobe.c"),
    ("rp2350/scripts/build_host.sh",            "host-src/build_host.sh"),
    ("rp2350/scripts/build_probes.sh",          "host-src/build_probes.sh"),
]

# 源码：只要 NuttX 移植层与协议实现，不含 NuttX 本体（在 WSL 里）也不含 refs
SRC_DIRS = [
    "nuttx-build/nuttx-patch",
    "docs",
]
SRC_FILES = [
    "nuttx-build/apply_hiddev.sh",
    "nuttx-build/apply_conmon.sh",
    "nuttx-build/nsh.py",
    "nuttx-build/make_release_gh.py",
    "nuttx-build/make_zips.py",
    "nuttx-build/tmp/mkapp.sh",
    "nuttx-build/tmp/cfg_all.py",
    "nuttx-build/tmp/rebuild.sh",
    "nuttx-build/tmp/buildall.sh",
    "nuttx-build/tmp/inventory.sh",
    # 上位机工具：源码 + 一键重编脚本
    "rp2350/tools/rpfm_link.c",
    "rp2350/tools/rpfm_link.h",
    "rp2350/tools/rpfm_fs.c",
    "rp2350/tools/rpfm_bootsel.c",
    "rp2350/tools/hidbench.c",
    "rp2350/tools/qprobe.c",
    "rp2350/scripts/build_host.sh",
    "rp2350/scripts/build_probes.sh",
    "tools/nsh.ps1",
]

SKIP_EXT = {".o", ".obj", ".a", ".elf", ".uf2", ".bin", ".hex",
            ".map", ".dis", ".pyc", ".log", ".exe"}
SKIP_NAMES = {"__pycache__", ".git"}

DOCS_BIN = (
    "docs/NuttX_控制台镜像_conmon与屏幕终端.md",
    "docs/NuttX_应用开发全流程.md",
    "docs/NuttX_PowerShell客户端.md",
    "docs/框架横评_单片机开发生态.md",
    "docs/分析_STC32G上RTOS的可行性.md",
    "docs/选型_ESP32与PicoRuby对比.md",
    "docs/NuttX_HID文件通道.md",
    "docs/NuttX_屏幕应用_使用说明.md",
    "docs/NuttX_屏幕驱动_字形残缺定位.md",
    "docs/NuttX_外设全开清单.md",
    "docs/NuttX_底层一次性基线.md",
    "docs/NuttX_热加载应用开发指南.md",
    "docs/NuttX_板载灯与WS2812关闭.md",
    "docs/NuttX_上板操作手册.md",
    "docs/NuttX_USBHID_RPFM_实测.md",
    "docs/NuttX_ELF热加载_实测.md",
    "docs/NuttX_旋转编码器排查.md",
    "docs/NuttX_整机重启排查.md",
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
