"""打包模拟器（OledSimulator）的 bin 与 src 两个 zip。

版本线说明：以前 OledSimulator.exe 是挂在 nuttx-vX.Y 的 gui/ 目录里一起发的，
但这一轮改动全部落在**模拟器自己**身上（第二个音频核心、立体声输出、左栏
清理、钢琴黑键），板端固件一个字节没动。所以单开一条 simimgui-vX.Y 的线，
不再让"模拟器更新"逼着人重烧固件。

simimgui-v1.0
  - 两个可选音频核心，单选：
      libsidplayfp（默认，reSIDfp 音质基准） / WebSid（原生吃 PSID v4E）
      AUTO 按文件头判：0x4E -> WebSid，其它 -> libsidplayfp
  - 立体声输出（以前全链路单声道，3SID/4SID 听不出左右）：
      AUD_CH 2，两个引擎各加 *_fill_stereo；单芯片与 lsfpref 仍逐字节相同
  - 多芯片：PSID v3/v4 的 2SID/3SID 与 v5/v4E 的 4~10SID 都能开
  - 钢琴：黑键点亮只填下半截（以前整块反色）
  - 文件浏览器：从 ImGui 切曲后，OLED 文件列表光标跟着走
  - 左栏：删掉三个死控件（GetsPerPoll / 串口回退 / 恒真计数），
          长按阈值 400/1200 -> 500/1500 与板端一致，其余标签改中文
  - 截图改全分辨率（以前 4 倍降采样，字看不清）

libsidplayfp 从 3.1.2 升到 3.2.0（多芯片 panning 与 PSID v5 解析都在这一版），
静态库已 strip，三份合计从 11.5 MB 降到 1.3 MB，播放行为不变。
"""
import os
import zipfile

ROOT = r"E:\working\zcode-projects\spfm_sid6581"
TAG = "simimgui-v1.0"
VER = TAG.split("-", 1)[1]

OUT_BIN = os.path.join(ROOT, f"spfm_sid6581-{TAG}-bin.zip")
OUT_SRC = os.path.join(ROOT, f"spfm_sid6581-{TAG}-src.zip")

# ---------------------------------------------------------------- bin

BIN_FILES = [
    ("nuttx-build/simimgui/bin/OledSimulator.exe", "OledSimulator.exe"),

    # 验收探针（静态链接，挪走也能跑；不开声卡、不开窗口）
    ("nuttx-build/simimgui/bin/stereofill.exe", "probes/stereofill.exe"),
    ("nuttx-build/simimgui/bin/stereows.exe",   "probes/stereows.exe"),
    ("nuttx-build/simimgui/bin/pianoblack.exe", "probes/pianoblack.exe"),
    ("nuttx-build/simimgui/bin/filelistprobe.exe", "probes/filelistprobe.exe"),
    ("nuttx-build/simimgui/bin/simrender.exe",  "probes/simrender.exe"),

    # 板端 app 源码（这一版跟着改了黑键和文件列表；要上板自己编）
    ("nuttx-build/nuttx-patch/apps/oled_ui/oled_ui.c",
     "board/oled_ui.c"),
]

# ---------------------------------------------------------------- src
#
# 目录镜像仓库结构，解压后就是一棵能 cmake --build 的树。
# 缺 refs/hvsc 只会丢子曲名（CMake 里是 warning，不是 error）。

SRC_DIRS = [
    "nuttx-build/simimgui/src",
    "nuttx-build/simimgui/imgui",
    "nuttx-build/simimgui/tools",
    # 板端 oled_ui.c + LUMEN 是**原样编进模拟器**的，不是复制品
    "nuttx-build/nuttx-patch/apps/oled_ui",
    "nuttx-build/nuttx-patch/boards/arm/rp23xx/common/src",
    "src",
    # 预编译的 libsidplayfp / libresidfp / libstilview（已 strip）
    "third_party/local/include",
    "third_party/local/lib",
    "third_party/websid/src",
    "third_party/websid/win",
    # sidmd5.h（host_websid_engine 用它算 MD5，算法和 createMD5New 一致）
    "third_party/upstream/libsidplayfp-3.2.0/src",
]

SRC_FILES = [
    # 三份预编译静态库：SKIP_EXT 里有 .a（那是给上游 build junk 用的），
    # 这三个是链接必需的，单独列出来
    "third_party/local/lib/libsidplayfp.a",
    "third_party/local/lib/libresidfp.a",
    "third_party/local/lib/libstilview.a",
    "nuttx-build/simimgui/CMakeLists.txt",
    "nuttx-build/simimgui/.gitignore",
    "third_party/websid/README.md",
    "third_party/websid/UPSTREAM_README.md",
    # 想自己重编静态库时用
    "tools/build_libsidplayfp.sh",
    "third_party/upstream/libsidplayfp-3.2.0.tar.gz",
    "third_party/upstream/libresidfp-1.3.0.tar.gz",
    "third_party/upstream/websid-master.zip",
]

SKIP_EXT = {".o", ".obj", ".a", ".elf", ".uf2", ".bin", ".hex",
            ".map", ".dis", ".pyc", ".log", ".exe", ".png", ".ini",
            ".zip", ".dmp", ".lo", ".la", ".Plo", ".Po"}
SKIP_DIRS = {"__pycache__", ".git", "build", "bin", "meta",
             ".deps", ".libs", "CMakeFiles"}
SKIP_NAMES = {"Makefile", "libtool", "config.h", "config.status",
              "stamp-h1", ".dirstamp", "CMakeCache.txt",
              "build.ninja", "cmake_install.cmake", "imgui.ini",
              "simimgui_config.ini"}

DOCS = [
    "docs/交接文档_播放器界面与模拟器.md",
    "docs/模拟器自检与三个bug.md",
    "docs/播放器用法_两个播放器.md",
]


def add_file(zf, abspath, arcname):
    if not os.path.isfile(abspath):
        print("  MISSING", abspath)
        return False
    zf.write(abspath, arcname)
    return True


def add_tree(zf, reldir, counter):
    base = os.path.join(ROOT, reldir)
    if not os.path.isdir(base):
        print("  MISSING DIR", base)
        return
    for dp, dn, fn in os.walk(base):
        dn[:] = [d for d in dn if d not in SKIP_DIRS
                 and not d.startswith('.')]
        for f in sorted(fn):
            if f in SKIP_NAMES or os.path.splitext(f)[1] in SKIP_EXT:
                continue
            full = os.path.join(dp, f)
            rel = os.path.relpath(full, ROOT).replace(os.sep, "/")
            if add_file(zf, full, rel):
                counter[0] += 1


def make_bin():
    n = 0
    with zipfile.ZipFile(OUT_BIN, "w", zipfile.ZIP_DEFLATED) as zf:
        for rel, arc in BIN_FILES:
            if add_file(zf, os.path.join(ROOT, rel), arc):
                n += 1
        for doc in DOCS:
            if add_file(zf, os.path.join(ROOT, doc),
                        os.path.join("docs", os.path.basename(doc))):
                n += 1
        if add_file(zf, os.path.join(ROOT, f"nuttx-build/tmp/relnotes-{VER}.md"),
                    "RELEASE-NOTES.md"):
            n += 1
    print("bin:", OUT_BIN, os.path.getsize(OUT_BIN), "B,", n, "files")


def make_src():
    counter = [0]
    with zipfile.ZipFile(OUT_SRC, "w", zipfile.ZIP_DEFLATED) as zf:
        for d in SRC_DIRS:
            add_tree(zf, d, counter)
        for rel in SRC_FILES:
            if add_file(zf, os.path.join(ROOT, rel), rel):
                counter[0] += 1
        for doc in DOCS:
            if add_file(zf, os.path.join(ROOT, doc),
                        os.path.join("docs", os.path.basename(doc))):
                counter[0] += 1
        add_file(zf, os.path.join(ROOT, f"nuttx-build/tmp/relnotes-{VER}.md"),
                 "RELEASE-NOTES.md")
        add_file(zf, os.path.join(ROOT, "README.md"), "README.md")
    print("src:", OUT_SRC, os.path.getsize(OUT_SRC), "B,", counter[0], "files")


if __name__ == "__main__":
    make_bin()
    make_src()
