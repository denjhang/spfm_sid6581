# 仿真器进度（ImGui 版）

> 2026-12-03 晚。参考工程 `Denjhang_Music_Player_v16` 的骨架已搬过来，
> 板上 `oled_ui.c` + LUMEN 已经能在 PC 上跑，屏幕点对点画出来。

## 1. 目录

```
nuttx-build/simimgui/
├─ CMakeLists.txt          只编 imgui + 骨架 + 四个面板 + oled_ui_lib
├─ imgui/                  参考工程原样（6 个 .cpp）
└─ src/
   ├─ main.cpp             WinMain + DockSpace + 主循环（照抄参考工程）
   ├─ core/
   │   ├─ gui_renderer.*   DX11 设备管理 + WndProc（照抄）
   │   └─ log_panel.*      日志缓冲（30 行，顶替 YM2163::log_command）
   ├─ file_browser/
   │   └─ file_browser.*   文件浏览器 / 浏览记录 / 历史文件夹
   ├─ panels/
   │   ├─ browser_panels.* 三个面板的 ImGui 绘制（逐行照搬参考工程）
   │   ├─ oled_panel.*     128x128 点阵绘制
   │   ├─ panel_model.*    SH1107 面板模型（h5 的 Panel 类逐行 C 翻译）
   │   └─ panel_replay.*   .bin 回放
   └─ oled/
       ├─ host_sh1107.c    顶替板上 sh1107_page.c
       ├─ host_enc.c       顶替板上 enc.c
       ├─ host_panel.*     帧数据从 C 侧交给 ImGui 侧
       ├─ host_oled_ui.*   在独立线程里跑 oled_ui_main
       └─ host_posix.h     -include 强制包含，补 O_NONBLOCK / SIGHUP
```

## 2. 关键决定

**`oled_ui.c` 和 LUMEN 不复制，直接编原目录的文件。**
`CMakeLists.txt` 里 `OLED_UI_DIR = ../nuttx-patch/apps/oled_ui`，
24 个 `.c` 全部从那里取。复制一份过来就变成两份实现，早晚分叉。
判据是这一条：板子和 PC 编的是同一个文件。

**平台层只换两个模块。** 板上 `sh1107_page.c`（I2C）和 `enc.c`（GPIO）
换成 `src/oled/host_sh1107.c` 和 `host_enc.c`，函数签名逐条对齐 `sh1107_page.h`
和 `enc.h`。`oled_ui.c` 里那九个 `lm_port_t` 指针本来就是它自己实现的
（`port_millis` / `port_keys` / `port_flush` / `port_contrast` / `port_power`），
它们只调 `sh1107_*` 和 `enc_*`，所以**一行都不用改**。

**用线程而不是拆 main。** `oled_ui.c` 的 `main` 是 `while(!s_quit)` 死循环。
拆成 tick 函数要改它，那就不叫"同一份代码"。所以 `-Dmain=oled_ui_main` 改名，
`host_oled_ui.c` 用 `_beginthreadex` 在独立线程里原样跑。

**点对点。** `oled_panel.cpp` 不用 `ImGui::Image`（D3D11 线性采样会让边缘发虚），
直接往 draw list 里铺矩形，整数倍放大（`fitScale()` 取整）。和 h5 的
`render()` 一致：一个源像素 = N×N 个屏幕像素，硬边。

## 2.1 三种数据源（优先级从高到低）

| 模式 | 数据从哪来 | 要板子 | 要重烧 |
|---|---|---|---|
| **MIRROR** | 串口每帧 2060 字节的包 | 要 | 要（`mirror_stream.c`） |
| REPLAY | `.bin`（WTRACE 原始事务流） | 不要 | 不要 |
| LIVE | PC 上跑同一份 `oled_ui.c` | 不要 | 不要 |

MIRROR 接上之后屏幕面板显示的就是**板子上的实时画面**，右侧换成串口统计
（frames / bad pkt / dropped / rot）。协议和板端接法见
[实时镜像协议.md](实时镜像协议.md)。

## 3. 已验证

| 项 | 结果 |
|---|---|
| 全量构建 | 32 秒（44 个目标，imgui 6 个 + oled_ui 24 个 + 骨架） |
| 增量构建 | 0.3 秒（不动任何源码时）/ 3–5 秒（改一个文件） |
| exe 大小 | 2.1 MB（参考工程是十几 MB 起） |
| 窗口 | DockSpace + 菜单栏 + 左侧 300px + 右侧三层，正常起来 |
| `oled_ui.c` 上屏 | 正常（`--demo` 模式，巡游页面在跑） |
| **trace 对拍** | **24 对 WTRACE/WSHOT 全部 0 差异**（含四个旋转角） |

### 对拍明细

`walkout/trace/WTRACE*.BIN` 是板上录的原始 I2C 事务流，`walkout/WSHOT*.txt`
是同名帧的 ASCII 快照。用 `pm_feed` 回放 + 反变换，逐字节比：

```
WTRACE00…12  → rot 0    diff 0
WTRACE14     → rot 90   diff 0
WTRACE16     → rot 180  diff 0
WTRACE18     → rot 270  diff 0
WTRACE20…27  → rot 0    diff 0
```

这证明两件事：
1. `panel_model.c` 的事务解析（含命令参数跨事务、0x40 起始行、段重映射）是对的；
2. 四个旋转角的映射和板上 `sh1107_page_bytes` 完全一致。

## 4. h5 的功能对照表

h5 版（`nuttx-build/simh5/index.html`）右栏那三块，现在都在 StatusArea
的 tab 里：

| h5 | ImGui 版 | 状态 |
|---|---|---|
| 载入 `WTRACE*.BIN` | 点文件浏览器里的 `.bin` | ✅ |
| 面板状态表 `renderStat` | tab「面板」 | ✅ 16 行全有 |
| 命令流 `renderCmds` | tab「命令流」 | ✅ cmd/data 两类 + 「只看命令」 |
| 载入 `WSHOT*.txt` 参考帧 | 点文件浏览器里的 `.txt` | ✅ |
| 对拍 `diffCurrent` | tab「对拍」 | ✅ 总差异 / 格位外 / 一致-不一致 |
| 差异红点 `renderDiffMarks` | 叠在屏幕格子上 | ✅ |
| 反旋转 0/90/180/270 | LeftPane 里的单选 | ✅ |
| 点对点整数倍放大 | `fitScale()` + 铺矩形 | ✅ |
| 拖目录进来 | `WM_DROPFILES` | ✅ |
| 导出 PNG | 屏幕旁「Export PNG」 | ✅ 手写 PNG，无第三方库 |
| 旋钮 / SW 按键 | LeftPane 按钮 + 键盘 | ✅ |
| Console 页 | `host_conmon` 环形缓冲 | ✅ |

对拍语义和 h5 完全一致：
- 读**原始 GRAM**，不是 `pm_pixel`（前者回答"固件把逻辑像素放到哪个地址"，
  后者回答"面板怎么显示"）
- 右侧选项数值那一格（`lx>=92 && ly>=78`）随时间变，计入总差异但**不算**
  格位外差异

实测 5 组：WTRACE00/0°、14/90°、16/180°、18/270°、20/0°，全部
`total=0 outside=0`。反例（故意配错）也验过：WTRACE00 vs WSHOT14 报
`total=1847 outside=1790`，WSHOT00 + 90° 报 `total=1204 outside=1117`，
说明对拍真的在比，不是恒返回 0。

## 5. 现在还没做的

只剩一件：

- **回放多帧**：一个 WTRACE 文件是一整场走查的连续事务流，现在一次解析完
  显示最终态。h5 也是这个行为（选一帧看一帧），所以不算缺功能；
  要做"逐帧播放"得在 `pm_feed` 上切分（每 2048 字节数据算一帧）。

其它都完成了：
- 按键：LeftPane 的「<< Prev / Next >> / SW」+ 键盘（↑↓ [ ]、空格）。
  两条路径严格分开：旋钮 → `enc_step_pop` → `pump_encoder` 投事件；
  SW → `enc_sw_pressed` → `port_keys` → `lm_input` 三档按住判定。
- demo 可开关：勾掉 "Demo (self-driving)" 会 `raise(SIGINT)` 优雅停掉
  `oled_ui` 线程，再以无 `--demo` 参数重启。
- Console 页：`host_posix.h` 用宏把 `open/read/close` 换成包装（只对
  `oled_ui.c` 生效，`-DHOST_POSIX_WRAP_IO`），`/dev/conmon` 返回魔法 fd，
  读 `host_conmon` 的 4 KB 环形缓冲。`LogPanel::Add()` 同时镜像一份进去，
  所以屏上 Console 页显示的就是这个仿真器自己的日志。
- 拖放：`WM_DROPFILES`，`.bin` → 回放、`.txt` → 参考帧、目录 → 浏览器跳过去。
- PNG 导出：`png_write.c` 手写 IHDR/IDAT/IEND，deflate 用存储块，
  不引 libpng/zlib。已验证 CRC32 和 zlib 解压都对（chunks 顺序、raw 长度
  65664 = 128×(512+1) 全对）。

## 6. 怎么用

```powershell
# 构建
cd E:\working\zcode-projects\spfm_sid6581\nuttx-build\simimgui
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8

# 运行
.\bin\OledSimulator.exe
```

窗口里：
- 左上「OLED Simulator」面板显示当前是 LIVE 还是 REPLAY
- 屏幕面板（原钢琴键盘位置）点对点显示 128×128
- 左下文件浏览器：进 `nuttx-build\walkout\trace`，点一个 `.bin` 就回放
- 右下日志 + 历史文件夹

## 7. 对拍脚本（不进 exe）

`/tmp/pmtest.c` 和 `/tmp/rottest.c` 是一次性验证工具，做法是：
`gcc -Isrc/panels /tmp/pmtest.c src/panels/panel_model.c` 编成小 exe，
喂 WTRACE 出 ASCII，和 WSHOT 做 diff。想复现就照这个思路写一份，
没必要提交进仓库。
