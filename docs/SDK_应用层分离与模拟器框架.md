# SDK：应用层从固件里分离出来，模拟器是第一步

> 日期：2026-12-03
> 状态：**需求梳理 + M0 已实现**。回放式模拟器（`simh5/`）能跑；
> 镜像式模拟器改走**原生 Win32 窗口**（§12.3），WASM 已放弃（§12.2）。
> 本文回答三件事：要做什么、为什么这么切、代价在哪。

---

## 0. 一句话

**固件层留在 NuttX（Linux），应用层搬到 Windows 的 MSYS2，同一份 C 编成两条
执行路径。** 屏幕模拟器不是玩具，是这个 SDK 的第一个可交付件：
它证明"应用层真的能脱离固件跑"，跑通了别的外设才好照抄。

> **路径修正（2026-12-03 晚）**：第二条路径原定 WASM，实测 emcc 的链接阶段
> 要两分半（§12.2），迭代节奏不可接受，**改为原生 Win32 窗口**。
> 同一份 C、零依赖、1~2 秒编译。WASM 相关材料保留但不作为路线（§12.3）。

---

## 1. 你要的是什么（按原话梳理）

| 原话 | 落到工程上 |
|---|---|
| "系统层或者说固件层肯定是放 Linux，这个改不了" | 内核、驱动、USB、I2C、调度**不进 SDK**，保持 NuttX 现状 |
| "应用层要逐步分离出来" | `oled_ui` 这类 app 从 `apps/` 里搬出来，成为可独立编译/独立运行的单元 |
| "SDK 要装在 Windows 上，MSYS2" | 开发、构建、运行、调试四条腿都在 Windows，不依赖 WSL 的日常存在 |
| "调用 WSL 只是去做编译，甚至编译应用程序、ELF 也尽量放在 Windows" | WSL 只在**重编内核**时出现；app 的 ELF 在 Windows 上用 ucrt64 的 `arm-none-eabi-gcc` 编 |
| "屏幕模拟器是第一步，这个肯定好分离" | 先做，作为 SDK 的样板；其它外设（编码器、ADC、I2C）按同一套模式跟进 |
| "在 Windows 上可以轻易地增加或修改功能" | 改 UI → 存盘 → 浏览器刷新，秒级迭代，不烧固件、不重启板子 |
| "选择 H5 是因为要加一些外设模拟，对 AI 来说开发 H5 或 JS 比较容易" | JS 负责"外设的假世界"（编码器、按键、屏幕、将来的触摸/旋钮/传感器） |
| "为了配合 C 的核心，肯定要引入 WASM" | UI 逻辑不重写，同一份 C 编第二遍；外壳只做画图和输入 |

**核心判断**：这不是"做个网页看屏幕"，是**同一份 C 源码，两条执行路径**——
一条给 RP2350（ARM ELF），一条给本机（原生 exe）。两条路径共用同一份 UI 代码，
所以"PC 上改完直接复制过去"是字面意思，不是比喻。

---

## 2. 关键事实：LUMEN 早就是为这个设计的

在动手设计之前先把已有的缝找出来。**这条缝本来就在**，不是我们凿的：

```c
/* lm_ui.h */
typedef struct {
    void *ctx;
    uint32_t (*millis)(void *ctx);
    uint8_t  (*read_keys)(void *ctx);        /* LM_KEYBIT mask */
    void     (*haptic)(void *ctx, uint16_t ms);
    bool     (*rtc_get)(void *ctx, lm_datetime_t *dt);
    bool     (*settings_load)(void *ctx, int32_t *v, int n);
    void     (*settings_save)(void *ctx, const int32_t *v, int n);
    void     (*flush)(void *ctx, const uint8_t *fb, uint16_t pages);
    void     (*set_contrast)(void *ctx, uint8_t level);
    void     (*set_power)(void *ctx, bool on);
    uint8_t  key_layout;
} lm_port_t;
```

九根函数指针，全部可空。**LUMEN 内核里没有任何一行 GPI/O、I2C、文件系统调用**——
它的头文件注释写得很明白：*"the core never includes a platform header or talks to
a panel driver"*。

更直接的证据，两处：

```c
void lm_ui_step(lm_ui_t *ui, float dt);   /* explicit dt (tests/sim) */
const void *lm_probe(lm_ui_t *ui, const char **label, float *value, float *target);
/* "for tooling such as the simulator's motion scope" */
```

作者把"显式 dt"和"动画探针"写进 API 了。这不是我们凑出来的可移植性，
是上游留好的入口。

**所以第二条执行路径的真实工作量，不是"移植 UI"，是"实现一个 port"。**

---

## 3. 三层结构

```
┌─────────────────────────────────────────────────────────────┐
│ 固件层（不进 SDK）                                            │
│   NuttX 内核 · rp23xx 驱动 · USB HID · I2C · 看门狗 · 调度    │
│   跑在 RP2350；编译在 WSL；改动频率：低                        │
└──────────────────────────┬──────────────────────────────────┘
                           │ 只透出 POSIX 接口（open/read/ioctl/mmap）
┌──────────────────────────┴──────────────────────────────────┐
│ 应用层（SDK 的主体）                                          │
│   LUMEN core/widget/fonts  +  你的页面代码（原 oled_ui.c）     │
│   纯 C、无 malloc、静态实例、无平台头文件                       │
│   编译两份：ARM ELF（上板）/ 原生 exe（本机窗口）               │
└──────────────────────────┬──────────────────────────────────┘
                           │ lm_port_t 九根指针
┌──────────────────────────┴──────────────────────────────────┐
│ 外壳层（每台机器一份）                                         │
│   RP2350：sh1107_page.c + enc.c + conmon + littlefs           │
│   Windows：host_win32.c（建窗、画位图、键盘、外设假世界）        │
└─────────────────────────────────────────────────────────────┘
```

**分离的判据只有一条**：这段代码里有没有出现平台头文件
（`<nuttx/*>`、`<sys/ioctl.h>`、`/dev/xxx`、GPIO）。有 → 外壳层；没有 → 应用层。

按这条判据过一遍现在的 `oled_ui.c`（2240 行）：

| 段 | 行数 | 归属 | 备注 |
|---|---|---|---|
| 页面 / 菜单 / 动画 / 渲染 | ~1900 | **应用层** | 一行都不用改 |
| `port_flush` / `port_contrast` / `port_power` | 15 | 外壳层 | 已经是最薄的一层皮 |
| `pump_encoder` / `port_keys` | ~40 | 外壳层 | 读编码器、翻 180 度方向 |
| `term_*`（Console 页） | ~180 | 应用层 + 数据源 | 读 `/dev/conmon`，数据源要抽象 |
| `main()` / `--walk` / `dump_fb` | ~340 | 外壳层 | 启动、走查、落盘 |

**约 85% 的代码天然属于应用层。** 这就是"屏幕模拟器肯定好分离"的底气。

---

## 4. 为什么不用 JS 重写（以及为什么最终不用 WASM）

**核心原则不变：同一份 C 编第二遍，绝不重写。** 重写就是两个实现，必然发散，
改一处要改两遍，而且永远无法证明两边一致 —— 这一条是否决所有"重画一遍"方案
的理由，包括 Dear ImGui。

至于第二条路径到底是 WASM 还是原生 exe：

| 路径 | 编译/链接 | 结论 |
|---|---|---|
| WASM（emcc） | 编译 5 秒，**链接 143 秒**，`ASYNCIFY` 更慢 | ❌ 实测无法接受（§12.2） |
| 原生 Win32 exe（gcc） | 全量 1~2 秒，改一行 < 1 秒 | ✅ 现行 |

两者在**正确性**上是等价的：都是同一份 C、都是 IEEE754 binary32、都不加
`-ffast-math`，帧缓冲都能直接落盘和 `WSHOT*.txt` 逐像素比。差别只有迭代
速度和"能不能在浏览器里开"。选后者。

> 早期版本这里写的是"WASM 是唯一选择"，理由是浮点确定性。那个理由本身成立，
> 但它不是**唯一**能满足的 —— 本机 gcc 出的 x86-64 同样满足。真正的决定性
> 因素是迭代速度，而这一点当初没有量。

---

## 5. 边界设计：C 里放什么，外壳里放什么

### 5.1 C（镜像侧，与板上完全同一份）

- LUMEN 全部 `core/` `widget/` `fonts/` `u8g2/` 子集
- 页面代码（现在的 `oled_ui.c` 主体，**一行不改**）
- `lm_port_t` 的实现**也在 `oled_ui.c` 里**（`port_millis` / `port_keys` /
  `port_flush` / `port_contrast` / `port_power`）—— 它只调 `sh1107_*` 和
  `enc_*`，所以外壳只需顶替这两个平台层，不必再写一份 port

外壳（Win32 版）只提供：

```c
/* host_win32.c —— 顶替 sh1107_page.c + enc.c，约 150 行 */
int  sh1107_open(void);                    /* CreateWindow，建 128x128 位图 */
void sh1107_flush_pages(const uint8_t *fb, uint16_t pages, int rot);
void sh1107_page_bytes(const uint8_t *fb, int rot, int page, uint8_t *out);
int  enc_sw_pressed(void);                 /* 键盘 SW 状态 */
int  enc_step_pop(void);                   /* 方向键累积的格数 */
```

窗口消息循环里喂 `lm_ui_tick()`，和板上主循环同构。

### 5.2 外壳（Win32 版）

- `StretchBlt` 把 128×128 单色位图放大到窗口（`SetStretchBltMode(COLORONCOLOR)`）
- 键盘：方向键 → `enc_step_pop()` 的格数；`Enter`/`Space` → `enc_sw_pressed()`
- 时间：`GetTickCount64()` 或 `QueryPerformanceCounter`，喂给 `lm_ui_tick()`
- 外设的假世界：以后要模拟触摸/传感器，就在这一层加

### 5.3 按键必须传**电平**，不能传事件

这一条最容易做错。`lm_input.c` 的 3 键布局里：

```
ENTER 按住 < 400ms   → OK   PRESS
ENTER 按住 400..1200 → BACK PRESS（退一级）
ENTER 按住 ≥1200ms   → BACK LONG（回主页 / 休眠）
```

**松开时才判定。** 所以外壳不能发一个"OK 事件"，必须让 `enc_sw_pressed()`
如实返回"现在按住没有"，由 `lm_input.c` 自己按 `now_ms` 算时长。做成事件
的话，长按回主页和长按退级这两级永远测不出来 —— 这个坑在 `simh5/` 的
JS 版上已经踩过一次（`KEY.ENTER` 没定义，3 键分支进不去）。

同理方向键：`LM_KEY_REPEAT_MS 420` 之后每 `110ms` 重复一次，按住加速
也是 C 侧算的，外壳只需保持电平。

### 5.4 一帧的代价

```
静态实例: 2048 B 帧缓冲 + 约 60 KB LUMEN 静态数据 + u8g2 字库
每帧:  128×128 位图 → StretchBlt 到窗口
       C 侧渲染约等于 ARM 上 3~8 ms 的那一帧
```

一帧 2048 字节，60 fps 也只有 120 KB/s。**瓶颈不在拷贝，在 C 侧渲染**，
而 C 侧本来就是 30~100 fps 的东西。Win32 的 `StretchBlt` 是这个量级里最省事
的画法。

---

## 6. 编译布局：Windows 为主，WSL 退到"只编内核"

### 6.1 已核实的 Windows 侧工具（本机实测）

| 工具 | 路径 | 版本 |
|---|---|---|
| 宿主编译器 | `/d/msys64/mingw64/bin/gcc.exe` | 16.2.0 |
| **ARM 交叉编译器** | `/d/msys64/ucrt64/bin/arm-none-eabi-gcc.exe` | 16.2.0 |
| make | `/d/msys64/usr/bin/make.exe` | 有 |
| node | 全局 `node` | v24.14.1 |
| python | `/d/msys64/ucrt64/bin/python.exe` | 3.15.1 |
| **emscripten** | pacman `mingw-w64-ucrt-x86_64-emscripten` | 7.0.0-1 ✅ **已装**（配置要手改，见下） |

> 更正一条以前的笔记：宿主 gcc **不在 ucrt64**，ucrt64 里只有 `arm-none-eabi-*`。
> 之前记的"ARM gcc 在 ucrt64"是对的，但顺带以为宿主 gcc 也在那儿，那是错的。

### 6.2 emscripten 放 MSYS2，不放 WSL

```bash
# 在 MSYS2 的 MINGW64 shell 里（不是 WSL）
pacman -S mingw-w64-ucrt-x86_64-emscripten     # 下载 460 MB / 装完 1.84 GB
```

体积和 WSL 的 `apt` 版本相当，但**位置不同带来三个实际差别**：

1. 和 ARM GCC、make、node 在同一个 shell 里，一条命令编两种目标
2. 产物直接落在 `E:\...`，浏览器 `file://` 或本地服务立刻能开
3. 不引入 ext4 ↔ NTFS 的双向路径翻译（`MSYS_NO_PATHCONV` 那一套）

WSL 里那套 `apt` 版我已经**卸干净了**（`emcc` 不存在，`/var/cache/apt/archives`
从 678 MB 回到 16 KB）。

#### 6.2.1 装完必须手改配置（2026-12-03 实测，踩了三个坑）

pacman 装完**不能直接用**。它的 INSTALL 脚本自己就报错：

```
You need to login again or 'source /ucrt64/etc/profile.d/emscripten.sh'
/tmp/alpm_xxx/.INSTALL: line 7: ${WIN_PATH}/lib/emscripten/.emscripten: ambiguous redirect
```

`D:/msys64/ucrt64/lib/emscripten/.emscripten` 里自动生成的两个值都是错的：

| 键 | pacman 生成的 | 为什么错 | 正确值 |
|---|---|---|---|
| `LLVM_ROOT` | `/usr/bin` | ucrt64 里没有 `/usr/bin/clang.exe` | `D:/msys64/ucrt64/opt/emscripten-llvm/bin` |
| `NODE_JS` | `D:/msys64/ucrt64/bin/node.EXE` | 那个 node 起不来（rc `3221225781`，缺 DLL） | `D:/Program Files/nodejs/node.exe` |

两个坑之外还有第三个，也是最坑的：

**PATH 里的 `ucrt64/bin/clang.exe` 是 23.1.5，不能用。** emscripten 7.0.0 的
`tools/shared.py:67` 写着 `EXPECTED_LLVM_VERSION = 24`。用 23.1.5 编 libc 时
会崩在：

```
system/lib/libc/emscripten_memset.c:30:5: error: use of unknown builtin
  '__builtin_wasm_memory_fill'
```

（`__builtin_wasm_memory_copy` 同理）。必须指向 emscripten 包自带的
`ucrt64/opt/emscripten-llvm/bin/`，那份是 `clang version 24.0.0git`。

所以正确的 `.emscripten` 是：

```
LLVM_ROOT = 'D:/msys64/ucrt64/opt/emscripten-llvm/bin'
BINARYEN_ROOT = 'D:/msys64/ucrt64'
NODE_JS = 'D:/Program Files/nodejs/node.exe'
```

还要装 `mingw-w64-ucrt-x86_64-llvm`（提供 `llvm-ar.exe` 等），否则报
`cannot find D:/msys64/ucrt64/bin/llvm-ar.exe`。

**路径必须写 `D:/...` 而不是 `/d/...`**：emcc 是 sh 脚本，但真正读配置的是
ucrt64 那份 Windows python，它不认识 MSYS2 的挂载点。

调用时 PATH 里要有 `ucrt64/bin`（那份 clang 需要 `libz-1.dll`）和
`ucrt64/lib/emscripten`（emcc 本体）。

### 6.3 app 的 ELF 在 Windows 上编：要一个 sysroot

`arm-none-eabi-gcc` 只管编译链接，它不知道 NuttX 的 `Make.defs`、头文件和
`.config`。这些现在都在 WSL 的 `/home/administrator/nuttx-ws/nuttx`（673 MB，
全树）。**SDK 不该拷整棵树**。

做法：**冻结一份 sysroot 快照**。

```
sdk/sysroot/                 # 从 nuttx 树里抽出来，签入或单独分发
  include/                   # NuttX 公共头          11 MB（实测）
  arch/arm/include/          # ARM 架构头            4.3 MB（实测）
  apps/include/              # 应用头                2.5 MB（实测）
  Make.defs                  # 编译选项（含 CROSSDEV / arch flags）
  .config                    # 配置快照，决定有哪些 CONFIG_*
  nuttx.map                  # 内核导出的符号表（模块加载要它）
```

**实测约 18 MB**（三个 include 目录），加配置文件与符号表不到 20 MB。

注意一个布局事实：这棵树的 `apps/` **不在 `nuttx/` 里面**，而在
`/home/administrator/nuttx-ws/apps`（NuttX 的 external apps 布局，全树 71 MB，
但只需要它的 `include/` 2.5 MB）。所以取 sysroot 时两个根都要看。

有了它，`make MODULE=m` 在 Windows 上直接出 `.elf`，
`rpfm_fs put` 传上板就完事，**不碰 WSL**。

代价与边界（必须说清）：
- sysroot 是**快照**，内核改了 `CONFIG_*` 或导出符号，app 要重新对一遍
- 内核重编仍然要 WSL：`bash nuttx-build/apply_hiddev.sh --build`
- 所以规则是：**改 app → Windows；改内核 → WSL**。这条线要守住，否则又会滑回去。

---

## 7. 屏幕模拟器的两个模式

现在仓库里的 `nuttx-build/simh5/` 只是第一个模式。

| 模式 | 输入 | 证明什么 | 状态 |
|---|---|---|---|
| **回放（replay）** | `WTRACE*.BIN`（固件录下的原始 I2C 事务） | 固件**真的把这些字节发到总线上**了；四向旋转的转置是对的 | ✅ 已做，已对拍 |
| **镜像（mirror）** | 本机 exe 里跑的真实 UI（原定 WASM，改 Win32） | UI **逻辑与动画**与上板一致；交互路径可回放 | ⬜ 待做 |

两个必须都留。回放是"证据"（上板出问题时唯一能拿回来的现场），
镜像是"开发工具"（改 UI 不用烧固件）。

镜像模式还有个副产品：**它天然就是 `--walk` 的 GUI 版**。`--walk` 在板上跑
96 步要 6 分钟还要取文件；镜像模式里同样的步序几秒钟跑完，还能停在任意
一帧上看。

---

## 8. 里程碑

| # | 内容 | 判据 | 状态 |
|---|---|---|---|
| **M0** | 布局修复：右面板可收起/调宽 + 画面随窗口缩放 | 窗口缩到 600 px 宽，画面仍然完整且最大 | ✅ |
| ~~M1~~ | MSYS2 装 emscripten，编一个 hello.wasm 跑通 | 浏览器弹出 alert | ✅ 跑通但**弃用**（§12.2） |
| **M2'** | `host_win32.c` + 128×128 窗口，画出开机动画 | 静帧与 `WSHOT00.txt` **逐点一致** | ⬜ 下一步 |
| **M3'** | 键盘接到同一条 `lm_input` 路径，走完五个页面 | 与板上 `--walk` 同序 | ⬜ |
| **M4** | 冻结 sysroot，在 Windows 上编 app ELF 并上板 | `rpfm_fs put` 后 `--walk` 通过，全程不启 WSL | ⬜ |

M2' 的判据是硬指标：**静止一帧必须与板上帧缓冲逐点相同**。这一条不过，
后面全部没有意义（说明浮点或渲染路径有分歧）。

M3' 的判据也是硬指标：**同一个按键序列，镜像和板上 `--walk` 走过相同的页面栈**。

---

## 9. 风险与代价（不粉饰）

### 9.1 硬伤：LUMEN 是 AGPL-3.0

`vendor/LICENSE-LUMEN-AGPL3`。AGPL 的关键条款是「通过网络提供服务也算分发」，
且**衍生作品必须同样以 AGPL 开源**。

这意味着：**如果 SDK 要卖给客户，而 SDK 里含 LUMEN，那客户拿到的就是一个
必须开源的 SDK，而且客户自己的应用也会被"传染"。**

这条在真正对外发布前必须解决，三个选项：

| 选项 | 代价 |
|---|---|
| 换掉 LUMEN，自己写这 3300 行 UI 内核 | 一次性投入，之后完全自主 |
| 找 LUMEN 作者要商业授权 | 谈判 + 费用，但代码不用动 |
| SDK 只内部用，不对外分发 | 不解决最终问题，只是推迟 |

**我建议现在就决定，不要等 SDK 成型再撞。** 这也是为什么本文要把 85% 的
"应用层"划清楚——如果将来要换 UI 内核，被换掉的只有 3300 行，页面代码
（正因为它们只依赖 `lm_port_t` 和绘图原语）改动量可控。

u8g2 那部分是 olikraus 的 BSD 类许可（"Redistributions of source code must
retain the above copyright notice"），可以随产品走，只要保留声明。

### 9.2 浮点一致性要盯住

- 必须**禁用** `-ffast-math`、`-ffinite-math-only`、`-funsafe-math-optimizations`
- 不要用 `double` 参与像素计算（ARM 上 `double` 是软的，WASM 是硬的，
  但精度路径不同；LUMEN 全 `float`，保持现状即可）
- M2 的对拍就是这个风险的验收器

### 9.3 sysroot 会腐化

快照和真树之间一旦漂移，症状是"Windows 上编得过、上板不跑"或反过来。
缓解：把 sysroot 的来源 commit 记在文件里，`apply_hiddev.sh` 顺便校验一次，
漂移就报警——而不是等出问题再查。

### 9.4 H5 不是万能的

- 浏览器里**没有真实时序**。I2C 400 kHz 下"一帧要多久"是编不出来的，
  这部分只能靠回放模式和上板实测
- 外设模拟是"理想器件"。真编码器会抖、会丢格、会有触点噪声——镜像是
  测不出这些的。所以 `--walk` 和上板依旧不可替代

---

## 10. 明确不做的事

- **不把 NuttX 搬上 Windows。** 没有 `nuttx.exe`，内核只跑在板子上
- **不用 JS 重写 UI。** 见 §4
- **不追求"网页里仿真 I2C 电气层"。** 回放模式看的是字节，不是电平和时序
- **不把 `--walk` 的落盘逻辑搬进来。** 镜像模式的"截图"是浏览器下载 PNG，
  不需要 littlefs，也不需要那套 WTRACE 录制

---

## 11. 当前真实状态（避免误判）

| 项 | 状态 |
|---|---|
| `simh5/` 回放模式 | ✅ 能用，四向旋转已对拍（格位外差异 0） |
| 镜像模式 | ⬜ 没有。**没有 `host_win32.c`**（WASM 版已弃，见 §12.2） |
| M0 右面板收起 / 自动缩放 | ✅ **已做**。收起/展开与拖动调宽挂在同一根 12px 分隔条上（中间胶囊点切换、双击回 330、`←/→/Home/Enter` 键盘可达、宽度存 `localStorage`）；`ResizeObserver` 读 `#stage.clientWidth/Height` 算最大整数倍（1–8）；缩放下拉默认「自动」 |
| M0 面板宽度可拖 | ✅ **已做**（修到第三轮才对，根因见 §11.2） |
| M0 按键 = 编码器 | ✅ **已做**。`index.html` 里的 `Keys` 是 `vendor/core/lm_input.c` 的移植：3 键布局、12ms 去抖、420/110ms 自动重复、ENTER 三档（400/1200ms，长按档按住即发）。**与真 C 逐字节对拍**：`simh5/xcheck/run.sh` 喂 1563 拍电平，36 个事件完全一致 |
| emscripten | ✅ 已装并跑通 hello.wasm，**但不再使用**（§12.2） |
| sysroot 冻结 | ⬜ 未做 |
| Windows 编 app ELF | ⬜ 未验证 |
| LUMEN 许可 | ⚠️ AGPL-3.0，商业化前必须决策（§9.1） |

### 11.1 M0 的验收基线（可重跑）

```
bash nuttx-build/simh5/xcheck/run.sh      # 按键 FSM 对拍：36 events, 0 diff
node nuttx-build/simh5/test.js            # 面板模型：四向旋转格位外差异 0
node nuttx-build/simh5/check_ui.js        # 浏览器：DOM + 布局 + 按键（需先起 serve.py）
```

`check_ui.js` 的两条硬判据：

- **布局**：600×800 下画面不溢出（`bezel.right <= stage.right`）且**最大**
  （`stage.bottom - bezel.bottom < 128`，否则还能再进一档）
- **按键**：ENTER 短按 / 700ms / 1400ms 三档分别落到 OK / BACK / HOME，
  且 500ms 时状态**完全不动**、HOME 松手后不再补一次

> 踩过的坑：`KEY.ENTER` 一开始没定义（`KEY` 里只写了 OK），于是 3KEY 分支
> 永远进不去，现象是"短按正常、长按永远判不出来"。这正是必须有 C↔JS
> 对拍的原因 —— 光点界面看不出来。
>
> 第二个坑：`xcheck` 里 `gcc` 必须以 `PATH=/d/msys64/mingw64/bin:$PATH` 调，
> 只给绝对路径会以 `rc=1` 静默失败（`cc1.exe` 找不到 `libz-1.dll`，
> 没有任何诊断输出）。

### 11.2 复盘：一个"拖不动"为什么修了三轮

结论先说：**前两轮修的是真 bug，但都不是他遇到的那个。** 三个 bug 叠在
同一条线、同一个症状（"拖不动"）上，这是整整浪费两小时的直接原因。

#### 三轮各自的病灶

| 轮次 | 我改了什么 | 是不是真 bug | 是不是他的症状 |
|---|---|---|---|
| 1 | 把收起按钮从顶栏挪到分隔条中间 | 不是 bug，是可用性 | ❌ |
| 2 | `pointerdown` 里遇到 `#bSide` 直接 `return` → 中线永远是胶囊，按它不开拖 | ✅ 真 bug | 部分（只在鼠标正好压在胶囊上时） |
| 3 | `maxAsideW()` 在窄窗口下退化成 `== MIN_W`，可拖范围 **0** | ✅ 真 bug | ✅ **就是它** |

#### 根因（第 3 轮才知道）

```js
const MIN_W = 180;
function stageMin() { return 400; }                    // 写死
return Math.max(MIN_W, Math.min(760, wrapW - 400));    // wrapW < 580 时 → 180
```

in-app 浏览器右栏的宽度就在 580 以下，于是上限被 `Math.max(MIN_W, …)`
兜回 180，等于下限。`setAsideWidth()` 每次都把拖动结果夹回 180 ——
**事件全都收到了，夹取函数每次都把它夹回同一个数**。所以现象是
"纹丝不动 + 读数永远 180px"，而不是"没反应"。

#### 为什么前两轮没抓到

这是真正要记住的部分，三条都是方法论错误：

1. **用合成事件测试合成事件**。`check_ui.js` 里拖拽是
   `dispatchEvent(new PointerEvent('pointerdown', …))` —— 它绕过了
   命中测试，所以 `e.target === bSide` 那条分支根本不会进去。
   于是第 2 轮的 bug 在测试里永远是绿的。
   现在改成 `Input.dispatchMouseEvent`（CDP 真鼠标），才第一次真实
   走过 hit-test → pointerdown → window 监听这条完整链路。

2. **断言写在"窗口够宽"的尺寸上**。第 2 轮的拖拽断言全在
   `1400×1200` 下跑。而 bug 只在 `wrapW < 580` 出现。**断言必须扫
   整个输入域**，不是挑一个舒服的点。
   现在有一条专门的断言扫 340/400/460/520/600/700/800/1000/1260/1400
   十个宽度，任何一个宽度下 `max - min < 40` 就红。

3. **把"用户说的是什么"当成了"我以为的是什么"**。他说"拖不动"，
   我第一反应是"拖的手势没接上"，于是两轮都在修手势。实际是他的
   窗口窄，**夹取逻辑把操作吃掉了**。症状描述里"右上角还是显示 180 PX"
   这句话我直到第三轮才当成线索 —— 那个读数只在 `body.resizing` 时
   显示，它一直挂着说明状态机也在卡（顺带修了：`endDrag()` 现在无论
   有没有拖动状态都清标记）。

#### 沉淀成的规矩

- **可用性改动 ≠ bug 修复**，别混在一个"修好了"里交代
- **DOM 交互必须用 CDP 真事件测**，合成事件测不出命中测试和事件流转
- **限幅类函数必须扫边界**：`min`、`max`、以及"两者相等"这种退化
- **他的一句现象描述里往往就有判别信息**（"永远 180px"），先当数据用

#### 现在的实现要点（三轮累计）

```js
// 上限永远比下限大 80 —— 任何窗口下都能拖
function maxAsideW() {
  return Math.max(MIN_W + 80, Math.min(760, wrapW - stageMin()));
}
```

- 起点不限位置（整条 12px 含胶囊）；位移 < 3px 才算"点击胶囊"
- 监听挂 `window` 的捕获阶段，不用 `setPointerCapture`（实测真鼠标
  `gotpointercapture` 之后立刻 `lostpointercapture`，后续 move 全被
  `#wrap` 接走 —— 这是第 2 轮里另一个真 bug）
- pointer / mouse / touch 三套都挂，按起点坐标去重
- 宽度 = `起点宽度 - Δx`（不用"窗口宽 - clientX"，后者按下第一下跳 6px）
- 分隔条顶部常显当前宽度，`title` 里写明可拖范围 —— 下次范围退化成 0
  会立刻看见，不用再猜两小时

回归断言（`check_ui.js`，全部用真鼠标）：

```
width range is never degenerate (any viewport):
  340:160-240 400:160-240 460:160-253 520:160-286 600:160-330
  700:160-385 800:160-440 1000:160-580 1260:160-760 1400:160-760
drag works in a 520px viewport: 200 -> 275
drag on the line itself works: 330 -> 450
drag starting ON the capsule resizes, not collapses: 450 -> 550
click the capsule collapses / click again expands
no stuck resizing state after drag
width tooltip hidden when not dragging
```

---

## 12. 下一步

M0 已完成（见 §11.1，三个脚本可重跑）。

> **⚠️ 2026-12-03 晚定案：WASM 这条路放弃，以后不要再碰。**
> 原因不是"编译器慢"，而是 emcc 的**链接阶段**慢到无法接受（实测见 §12.2）。
> `simh5/wasm/` 里的四个文件（`Makefile` / `stubs.c` / `bridge.c` / `build.sh`）
> **留着不删**，因为它们是可用的、已经证明"`oled_ui.c` 一行不改就能给另一种
> 目标编出来"的材料；但**默认路线改成原生窗口**（§12.3）。

### 12.2 实测：WASM 慢在哪一段

这是被追问"到底是慢还是怎么样"之后量出来的，不是猜的：

| 阶段 | 实测耗时 | 说明 |
|---|---|---|
| 首次装 emscripten 系统库 | ~4 分钟 | 一次性，之后有缓存 |
| **编译 26 个 .c（`-c`，`make -j8`）** | **5 秒** | obj 时间戳 20:49:46 → 20:49:51 |
| **链接 + 优化（emcc 一条命令）** | **~143 秒** | obj 最后一刻 20:49:51 → wasm 20:52:14 |
| 加上 `-sASYNCIFY` | 更慢（没跑完，用户叫停） | 要对整块 wasm 插桩 |

所以结论很明确：**编译不快也不慢，慢的是链接。** emcc 的链接阶段会把
整个模块交给 binaryen 做全模块优化，26 个 .o 进去要一分多钟；
`-O2` 加 `ASYNCIFY` 之后再翻倍。

改一行代码 → 1 秒编译 + 两分半链接 = 完全无法接受的迭代节奏。
这不是配置问题，是 emcc 设计如此。

### 12.3 换的方案：原生 Win32 窗口

```
同一份 oled_ui.c + LUMEN（一个字节不改）
        │
        ├── ARM ELF     上板（现状，不变）
        └── Win32 exe   本机开窗跑
```

- `host_win32.c` 约 150 行：`sh1107_*` / `enc_*` 的真实现（`CreateWindow`
  + `StretchBlt` 画 128×128，键盘映射到旋钮/按键），`oled_ui.c` 里的
  `main()` 直接当入口用
- 编译：`gcc -O2 *.c` —— 1~2 秒，和任何普通 C 项目一样
- **逐像素对拍照样成立**：同一份 C 在同一台机器上跑，帧缓冲直接落盘，
  和 `WSHOT20.txt` 比
- 代价：只有 Windows 能开；浏览器版以后要的话再说

保留 `simh5/` 的回放模式（它验证的是"固件真发了这些字节"，和这个是两件事，
不冲突）。

**M1（emscripten 工具链）已完成但不再使用**，配置方法留在 §6.2.1 备查。

### 12.4 归零后剩下的里程碑

1. **M2'（下一步）**：`host_win32.c` + 128×128 窗口，画出开机动画，
   静帧与 `WSHOT00.txt` 逐像素一致
2. **M3'**：键盘接到同一条 `lm_input` 路径，走完 Console→Status→Settings→
   Display→About 五个页面，与板上 `--walk` 同序
3. **M4**：冻结 sysroot，Windows 上编 app ELF 上板

**AGPL-3.0 的决策仍然悬着**（§9.1）。它和走 WASM 还是走 Win32 无关 ——
只要 SDK 里打包 LUMEN，对外分发就要面对这条。


