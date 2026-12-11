# simimgui v1.0 — SID 屏幕模拟器

把 `OledSimulator.exe` 解压到一个空目录直接双击。它是**独立 exe**（静态链接
MinGW 运行库），不装任何东西，只依赖系统自带的 DirectX / WinMM。

---

## 这一版改了什么

### 1. 两个可选音频核心（左栏「核心」单选）

| 选择 | 用什么 | 什么时候选 |
|---|---|---|
| 自动（默认） | 按文件头判 | 绝大多数情况；`.sid` 走 libsidplayfp，PSID v4E 走 WebSid |
| libsidplayfp | 原版 reSIDfp | 音质基准，和 `lsfpref` 逐字节一致 |
| WebSid | Wothke 的 WebSid | 想听 WebSid 的音色，或验证 v4E 文件 |

选「自动」时下面会显示**实际用了哪个**。

### 2. 立体声真的出来了

以前整条输出链是单声道（`AUD_CH 1` + 两个引擎都 `(L+R)/2`），所以不管核心
算出多好的声像，到音箱就剩一条。现在：

- 声卡开 2 声道，两个引擎各加 `*_fill_stereo` 原样送左右。
- 单芯片左右本来就相同，音色与以前**逐字节一致**（`R-Type.sid` 5 秒
  与 `lsfpref` 的 wav md5 相同）。

实测 R/L 能量比（`probes/stereofill.exe`、`probes/stereows.exe`，静默）：

```
one.sid (1SID)                R/L 1.000  L==R       本来就没分离
two.sid (2SID)                R/L 0.655  SEPARATED
A_Walk_in_the_Countryside (3) R/L 0.763  SEPARATED
Quad_Core_4SID (v5)           R/L 1.958  SEPARATED
The_Tuneful_Eight_8SID        R/L 0.877  SEPARATED
Nutcracker_10SID (v4E)        R/L 0.620  SEPARATED
```

### 3. 多芯片

PSID v3/v4 的 2SID/3SID、v5 的 4~8SID、v4E 的 4/8/10SID 都能开。第 2 块以后
的芯片只在钢琴上表示音高（128 px 上没地方再排通道行）。

### 4. 钢琴

黑键点亮只填**下半截**（2×3）。以前填整块 2×6，一亮面积是白键的两倍，
看着像整个键被反色。

### 5. 文件浏览器

从 ImGui 文件浏览器切曲之后，OLED 文件列表的光标和左侧三角会跟过去。
以前同一目录里换一首（条数不变）它不认，光标永远停在老文件上。

### 6. 音量条标签改成 `D418`

音量条左边原来印的是四个纯数字 `4018` —— **那个地址不存在**。SID 的总音量
/ 滤波模式寄存器是 `$D418`。现在写 `D418`（去掉 `$` 是因为它在 4×6 小字里
占一整列，但 `D` 必须留；宽度一点没变）。

### 7. 左栏清理

删掉三个确实没人用的控件（`GetsPerPoll` 滑条、串口回退、恒真的 `chunk N`
计数），长按阈值改成 500/1500 ms 与板端一致，其余标签改中文。

---

## 怎么用

1. 双击 `OledSimulator.exe`。
2. 左栏「核心」选 **自动** 就行。
3. 右下角文件浏览器点一个 `.sid` → 播放。
4. 顶上有两个模式：**模拟**（跑一份真的 `oled_ui.c`）和 **投屏**（连开发板）。

### 命令行

```
.\OledSimulator.exe                       正常开
.\OledSimulator.exe --autopilot           无人值守自检，跑完自动退出
.\OledSimulator.exe --shot=图.png --play=曲.sid     截图 + 播一首
.\OledSimulator.exe --status              直接进播放器页
```

⚠ `--play=` 会真的从音箱出声。

---

## 目录

```
OledSimulator.exe          模拟器本体
board/oled_ui.c            板端界面源码（这一版跟着改了黑键与文件列表）
probes/                    静默验尸工具（都不开声卡、不开窗口）
  stereofill.exe           左/右能量、下混一致性（libsidplayfp）
  stereows.exe             同上（WebSid）
  pianoblack.exe           黑键点亮只亮下半截（纯像素）
  filelistprobe.exe        切曲后 file_cur 是否正确
  simrender.exe            渲染 wav，用来和 lsfpref 逐字节比
docs/                      交接文档、自检说明、播放器用法
RELEASE-NOTES.md           本文件
```

---

## 已知限制

- **没有 WASM / 网页版**：这一版只有 Windows 原生 exe。
- **WebSid 只认它自己的 v4E**：官方 PSID v5（`0x7A` 那套）它会拒绝，界面会
  提示改用 libsidplayfp。选「自动」时不会遇到。
- **SPFM 硬件上限 4 芯片**：屏幕上能画到 10 块，真的接到 SID 只有 4 根片选。
- **子曲名/时长靠 HVSC 数据库**：本 exe 已经把 `STIL.txt` 与
  `Songlengths.md5` 编进去了，不需要额外文件。

---

## 自己重编

源码包解压后是一棵完整的树：

```
MSYS2 mingw64 终端
cd nuttx-build/simimgui
mkdir -p build && cd build
cmake -G Ninja \
  -DCMAKE_C_COMPILER=/d/msys64/mingw64/bin/gcc.exe \
  -DCMAKE_CXX_COMPILER=/d/msys64/mingw64/bin/g++.exe \
  ..
cmake --build . -j8
```

必须是 **mingw64**，不能用 ucrt64 —— 预编译的 `libsidplayfp.a` 是 mingw64
ABI，混两套 libstdc++ 会在 `SidTune::SidTune` 里崩。CMakeLists 里有硬检查。

`third_party/local/lib` 已经带了三份 strip 过的静态库，不想自己编就可以直接
链接；要重编跑 `tools/build_libsidplayfp.sh`（需要 MSYS2 自带的 bash，
Git Bash 的 autoconf 找不到 gcc）。
