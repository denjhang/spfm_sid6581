"""打包 nuttx-v1.14 的 bin 与 src 两个 zip。

nuttx-v1.14：投屏 + 遥控功能上板（连续可用性仍受限，见下）

  - 投屏走 HID 上行，`mirror` 是可开关的独立 ELF
  - GUI 有了显式"模拟 / 投屏"两个模式，顶部按钮唯一决定
  - 遥控：旋钮 / OK / BACK / 回主页三档，SW 走**电平**（0x39）
  - 长按进度条会动（板上 port_keys 把遥控电平与物理键 OR）
  - 主机侧自愈：EP0 停摆后自动端口复位，3~17 秒恢复
  - 文件日志 oled_sim.log（毫秒时间戳 + 每条下行写耗时）
  - 窗口不在前台时不抢键盘（修掉"打字被干扰"）
  - 五把无头验收工具：swprobe / keylat / cyclefile / kbtest / devwatch

⚠ 这一版的真实边界：**连续只能操作约 5 秒**，之后 EP0 停摆等自愈。
功能齐了，连续可用性没齐。固件侧根治 EP0 停摆还没做（三种改法试过回退）。

历史：
nuttx-v1.13：屏幕不再"随机死机"（I2C 超时 + 自动启动 + 三级自愈 + 四向旋转）
nuttx-v1.7 ：屏幕变成终端（/dev/conmon + oled_term）
"""
import os
import zipfile

ROOT = r"E:\working\zcode-projects\spfm_sid6581"
TAG = "nuttx-v1.15"

OUT_BIN = os.path.join(ROOT, f"spfm_sid6581-{TAG}-bin.zip")
OUT_SRC = os.path.join(ROOT, f"spfm_sid6581-{TAG}-src.zip")

# 固件产物 + 上位机工具 + 已编好的热加载 app
BIN_FILES = [
    # 本版固件（含 CMD_UI_SW 0x39 的 SW 电平通道）
    ("nuttx-build/nuttx-hidmirror-inuplink.uf2", "firmware/nuttx-v1.15.uf2"),
    ("nuttx-build/tmp/nuttx-v115.config",       "firmware/nuttx-v1.15.config"),
    # 上一版（屏幕 v1.13）
    ("nuttx-build/nuttx-usbnsh-v114.uf2",       "firmware/prev-v1.13.uf2"),
    # 救砖用的 CDC-only 固件
    ("nuttx-build/nuttx-recovery-cdc-only.uf2", "firmware/nuttx-recovery-cdc-only.uf2"),

    # 桌面模拟器（模拟 / 投屏两个模式）
    ("nuttx-build/simimgui/bin/OledSimulator.exe", "gui/OledSimulator.exe"),

    # 已经编好的热加载 app，可以直接 put 上去
    ("nuttx-build/tmp/oled_ui-v115.elf",        "apps/oled_ui"),
    ("nuttx-build/tmp/mirror-v115.elf",         "apps/mirror"),

    # 无头验收工具（大多链的是 GUI 那份 mirror_hid.cpp）
    ("nuttx-build/tools/swprobe.exe",           "tools/swprobe.exe"),
    ("nuttx-build/tools/keylat.exe",            "tools/keylat.exe"),
    ("nuttx-build/tools/cyclefile.exe",         "tools/cyclefile.exe"),
    ("nuttx-build/tools/kbtest.exe",            "tools/kbtest.exe"),
    ("nuttx-build/tools/devwatch.exe",          "tools/devwatch.exe"),
    # 救板子 / 压测那套
    ("nuttx-build/tools/soakrecover.exe",       "tools/soakrecover.exe"),
    ("nuttx-build/tools/soak.exe",              "tools/soak.exe"),
    ("nuttx-build/tools/wedgediag.exe",         "tools/wedgediag.exe"),
    ("nuttx-build/tools/unwedge.exe",           "tools/unwedge.exe"),
    ("nuttx-build/tools/hubcycle.exe",          "tools/hubcycle.exe"),
    ("nuttx-build/tools/hidbootsel.exe",        "tools/hidbootsel.exe"),
    ("nuttx-build/tools/hidreset.exe",          "tools/hidreset.exe"),
    ("nuttx-build/tools/serreboot.exe",         "tools/serreboot.exe"),
    ("nuttx-build/tools/dualprobe.exe",         "tools/dualprobe.exe"),
    ("nuttx-build/tools/mirrorprobe.exe",       "tools/mirrorprobe.exe"),
    ("nuttx-build/tools/fwver.exe",             "tools/fwver.exe"),
    ("nuttx-build/tools/intrprobe.exe",         "tools/intrprobe.exe"),
    ("nuttx-build/tools/intrsoak.exe",          "tools/intrsoak.exe"),

    # 上位机文件/命令通道
    ("build/rpfm_fs.exe",                       "host/rpfm_fs.exe"),
    ("build/rpfm_bootsel.exe",                  "host/rpfm_bootsel.exe"),
    ("build/hidbench.exe",                      "host/hidbench.exe"),
    ("build/qprobe.exe",                        "host/qprobe.exe"),

    # 拿到 bin 包就能自己重编 GUI / 工具的源码
    ("nuttx-build/tools/swprobe.cpp",           "tools-src/swprobe.cpp"),
    ("nuttx-build/tools/keylat.cpp",            "tools-src/keylat.cpp"),
    ("nuttx-build/tools/cyclefile.cpp",         "tools-src/cyclefile.cpp"),
    ("nuttx-build/tools/libsoak.cpp",           "tools-src/libsoak.cpp"),
    ("nuttx-build/tools/kbtest.c",              "tools-src/kbtest.c"),
    ("nuttx-build/tools/devwatch.c",            "tools-src/devwatch.c"),
    ("nuttx-build/tools/build_probe.sh",        "tools-src/build_probe.sh"),
    ("nuttx-build/tools/build_rescue.sh",       "tools-src/build_rescue.sh"),
    ("nuttx-build/wsl_build_mirror.sh",         "tools-src/wsl_build_mirror.sh"),
    ("nuttx-build/apply_hiddev.sh",             "tools-src/apply_hiddev.sh"),
    ("nuttx-build/sync_apps.sh",                "tools-src/sync_apps.sh"),

    ("rp2350/tools/rpfm_link.h",                "host-src/rpfm_link.h"),
    ("rp2350/tools/rpfm_link.c",                "host-src/rpfm_link.c"),
    ("rp2350/tools/rpfm_fs.c",                  "host-src/rpfm_fs.c"),
    ("rp2350/tools/rpfm_bootsel.c",             "host-src/rpfm_bootsel.c"),
    ("rp2350/tools/hidbench.c",                 "host-src/hidbench.c"),
    ("rp2350/tools/qprobe.c",                   "host-src/qprobe.c"),
    ("rp2350/scripts/build_host.sh",            "host-src/build_host.sh"),
    ("rp2350/scripts/build_probes.sh",          "host-src/build_probes.sh"),
]

# 源码：NuttX 移植层 + 桌面模拟器 + 文档，不含 NuttX 本体和 refs
SRC_DIRS = [
    "nuttx-build/nuttx-patch",
    "nuttx-build/simimgui/src",
    "docs",
]
SRC_FILES = [
    "nuttx-build/apply_hiddev.sh",
    "nuttx-build/apply_conmon.sh",
    "nuttx-build/sync_apps.sh",
    "nuttx-build/wsl_build.sh",
    "nuttx-build/wsl_build_mirror.sh",
    "nuttx-build/nsh.py",
    "nuttx-build/make_release_gh.py",
    "nuttx-build/make_zips.py",
    "nuttx-build/simimgui/CMakeLists.txt",
    "nuttx-build/tools/swprobe.cpp",
    "nuttx-build/tools/keylat.cpp",
    "nuttx-build/tools/cyclefile.cpp",
    "nuttx-build/tools/libsoak.cpp",
    "nuttx-build/tools/kbtest.c",
    "nuttx-build/tools/devwatch.c",
    "nuttx-build/tools/build_probe.sh",
    "nuttx-build/tools/build_rescue.sh",
    "nuttx-build/tools/mirrorprobe.cpp",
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
            ".map", ".dis", ".pyc", ".log", ".exe", ".png", ".ini",
            ".zip", ".dmp"}
SKIP_NAMES = {"__pycache__", ".git", "build"}

DOCS_BIN = (
    "docs/投屏卡死_自动恢复.md",
    "docs/实时投屏_HID.md",
    "docs/板子卡死_远程复位办法.md",
    "docs/NuttX_USBHID_RPFM_实测.md",
    "docs/NuttX_上板操作手册.md",
    "docs/NuttX_HID文件通道.md",
    "docs/NuttX_ELF热加载_实测.md",
    "docs/NuttX_热加载应用开发指南.md",
    "docs/NuttX_屏幕应用_使用说明.md",
    "docs/NuttX_控制台镜像_conmon与屏幕终端.md",
    "docs/NuttX_应用开发全流程.md",
    "docs/NuttX_PowerShell客户端.md",
    "docs/NuttX_外设全开清单.md",
    "docs/NuttX_板载灯与WS2812关闭.md",
    "docs/NuttX_旋转编码器排查.md",
    "docs/NuttX_整机重启排查.md",
    "docs/NuttX_屏幕驱动_字形残缺定位.md",
    "docs/NuttX_底层一次性基线.md",
)


def add_file(zf, abspath, arcname):
    if not os.path.isfile(abspath):
        print("  MISSING", abspath)
        return False
    zf.write(abspath, arcname)
    return True


def make_bin():
    n = 0
    with zipfile.ZipFile(OUT_BIN, "w", zipfile.ZIP_DEFLATED) as zf:
        for rel, arc in BIN_FILES:
            if add_file(zf, os.path.join(ROOT, rel), arc):
                n += 1
        for doc in DOCS_BIN:
            if add_file(zf, os.path.join(ROOT, doc),
                        os.path.join("docs", os.path.basename(doc))):
                n += 1
        if add_file(zf, os.path.join(ROOT, "nuttx-build/tmp/relnotes-v115.md"),
                    "RELEASE-NOTES.md"):
            n += 1
    print("bin:", OUT_BIN, os.path.getsize(OUT_BIN), "B,", n, "files")


def make_src():
    n = 0
    with zipfile.ZipFile(OUT_SRC, "w", zipfile.ZIP_DEFLATED) as zf:
        for d in SRC_DIRS:
            base = os.path.join(ROOT, d)
            if not os.path.isdir(base):
                print("  MISSING DIR", base)
                continue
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
