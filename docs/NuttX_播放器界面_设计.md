# 播放器界面改版：设计记录（先在模拟器里做）

日期：2026-12-07
状态：**设计定稿，代码未动。** 这一版全程在 PC 模拟器里调，调清楚了才上板。

---

## 0. 一句话

把 Status 页从"假数据演示页"改成**真正的播放器页**：
时间来自 PC、跑马灯是曲名、三个通道画成 88 键钢琴、`$D418` 画成音量条，
旋钮切子曲、按住 SW 再旋转切文件。数据全部通过**共享内存**下发，
不走 EP0（EP0 有 4.5k~26k 次楔死的既有缺陷）。

---

## 1. 现状：哪些是假的

| 屏上位置 | 现在显示 | 代码 |
|---|---|---|
| 左上角时间 | `clock_base` 写死 2025-06-18 12:59 起算 | `lm_ui.c:45-46`、`oled_ui.c:118-124` |
| 跑马灯（右→左滚） | `"SPFM SID 6581 - RP2350A - NuttX - LUMEN UI - "` | `oled_ui.c:519` |
| 三个图标 | music / monitor / settings 装饰图标，`phase` 自转 | `oled_ui.c:573-575` |
| 中间大数字 `LOAD n%` | 定时器算出来的 `(t*2.5)%101` | `oled_ui.c:543-546` |
| 进度条 | 弹簧跟随上面那个假数字 | `oled_ui.c:594-595` |
| 底部 `balancing/follow chain` | 纯字面量 | `oled_ui.c:599` |
| `spinner` / `switch` | 装饰 | `oled_ui.c:600-603` |

板子上的真实时间：`nsh> date` → `Thu, Jan 01 01:07:57 1970`。
固件没开 `CONFIG_RTC_DATETIME`，也没有 RTC 芯片，所以**上位机不告诉它，
它永远不知道现在几点**。

---

## 2. 数据通道：为什么走共享内存，不走 EP0

`/dev/mirrorshm`（`mirror_shm.h`）已经是三方可直接解引用的普通内存
（`CONFIG_BUILD_FLAT=y`，ioctl 拿指针）。往里加几个字段，ost 为 0：

```
oled_ui  (ELF)  ──open + ioctl(GETBUF)──┐
mirror   (ELF)  ──open + ioctl(GETBUF)──┼─→ 同一块
rpfm_rxreport (EP0 中断) ──mirror_shm_get()──┘
```

**关键**：EP0 那条路有已知缺陷 —— 累计 4.5k~26k 次控制传输后会丢完成中断
（见 `docs/NuttX_播放时开关屏_HID卡死_全部已证事实.md` §1）。所以播放器
下发高频状态**绝不能**每帧发一次 SET_REPORT。共享内存是零成本写入。

### 2.1 要加的字段

```c
/* ---- 主机 → 板端：播放信息（rpfm_rxreport 写，oled_ui 读）---- */
volatile uint32_t info_seq;       /* 每变一次 +1，oled_ui 靠它判"有新信息" */
volatile uint32_t unix_time;      /* UTC 秒。0 = 还没收到过 */
volatile uint32_t tz_off_min;     /* 时区偏移（分钟），东八区 = 480 */
char              title[40];      /* 曲名，UTF-8，NUL 结尾 */
char              dirname[40];    /* 曲目所在目录名 */
```

### 2.2 下发命令

新增 `CMD_UI_INFO 0x3A`（0x39 之后第一个空号，不撞 fscmd 的 0x40..0x4A）。
payload 最多 60 字节，一条 SET_REPORT 装得下：

```
[0]      kind   0 = 时间   1 = 曲名   2 = 目录名   3 = 全部（时间+曲名+目录）
[1..4]   unix_time  (kind 0/3 时有效，小端)
[5..6]   tz_off_min (有符号，小端)
[7..]    文本，长度由 SET_REPORT 的 plen 推出
```

板端在 `rpfm_rxreport()` 里处理，**中断上下文只做 memcpy**（不 open、不睡眠，
和现在的 `CMD_UI_KEY`/`CMD_UI_SW` 一个套路），最后 `info_seq++`。

### 2.3 时间怎么走

`lm_now()` 已经支持 `port.rtc_get`（`lm_ui.c:85`）：

```c
if (ui->port.rtc_get && ui->port.rtc_get(ui->port.ctx, dt))
    return;                      /* 有 RTC 就直接用，不走 clock_base 递推 */
```

所以只需在 `oled_ui.c` 里实现：

```c
static bool port_rtc_get(void *ctx, lm_datetime_t *dt)
{
  /* 读 shm->unix_time，加 tz_off_min，拆成年月日时分秒。
   * 没收到过（unix_time == 0）返回 false，退回原来的 clock_base 行为。 */
}
```

精确到秒就够：库里 `clock_base` 的递推补足秒内的时间，画面每秒最多变
一次，不会抖。**不需要**在中断里做时间累加。

### 2.4 什么时候发

播放器**一开播就发一次**（这是用户明确要求的"播放就立刻下发"），之后：

- 每 10 秒发一次校时（修正上位机与板子的漂移）；
- 切曲 / 切子曲时补发曲名 + 目录名；
- 暂停/停止不需要发（板上不知道停不停，也不该由它决定显示什么）。

---

## 3. 新布局（128×128）

```
 y=0  ┌────────────────────────────────────────────┐
      │ 18:42                    ▕▂▃▅▊ ▂▃▅        │ 0..7   status_bar（时间是真的）
 y=8  ├· · · · · · · · · · · · · · · · · · · · · · ··┤      lm_dotted_hline
      │ Giana Sisters                              │ 10..18 跑马灯 = 曲名
 y=20 │                                            │
      │ ▐█▌▐█▌▐█▌▐█▌▐█▌ … 88 键 …  voice 1        │ 20..29 钢琴①
      │ ▐█▌▐█▌▐█▌▐█▌▐█▌ … 88 键 …  voice 2        │ 31..40 钢琴②
      │ ▐█▌▐█▌▐█▌▐█▌▐█▌ … 88 键 …  voice 3        │ 42..51 钢琴③
 y=54 ├────────────────────────────────────────────┤
      │ ████████████████░░░░░░░░░░░░  vol 12/15    │ 56..64 $D418 音量条
 y=66 ├────────────────────────────────────────────┤
      │ ▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓▓░░░░░░░░░░░░░░░░░░░░░  │ 68..77 进度条（保持原样）
 y=79 ├────────────────────────────────────────────┤
      │ sid/games                                  │ 82..90 目录名
      │ subsong 3/23        ◜◝ spinner             │ 94..104
      └────────────────────────────────────────────┘
```

尺寸预算（128 高足够，还剩十几像素）：

| 块 | y 范围 | 高 |
|---|---|---|
| status_bar | 0..7 | 8 |
| dotted line | 8 | 1 |
| 曲名跑马灯（`LM_FONT_UI`） | 10..18 | 9 |
| 钢琴 ×3（每块 10 行 + 1 行间隔） | 20..51 | 32 |
| `$D418` 音量条（框 + 填充） | 56..64 | 9 |
| 进度条（原样搬） | 68..77 | 10 |
| 目录名（`LM_FONT_TINY`） | 82..90 | 9 |
| 子曲 / 文件序号 + spinner | 94..104 | 11 |

**进度条保持原样**：曲长不明确、而且默认无限循环，做百分比是假的。
保留"弹簧跟随"的观感即可，但**数据源可以从假数字改成一个恒速推进的
占位值**（或者干脆让它慢慢来回摆），不要让人以为那是真实进度。

---

## 4. 88 键钢琴怎么画（像素风、紧凑）

### 4.1 几何

标准 88 键 = **52 白键 + 36 黑键**，最低 A0、最高 C8。

面板横向可用 128 px，两侧留 4 px → 120 px。取**白键 2 px**：

```
52 × 2 = 104 px   剩余 16 px 分到两侧留白（各 8 px）
```

黑键 1 px 宽，落在白键交界处偏左一格，高 ≈ 白键的 60%。

三块总宽 104，x 起始 = (128 - 104) / 2 = 12。

### 4.2 每个通道一行的画法

```
for k in 0..87:                      /* 88 个音符 */
    if 白键:  x = 12 + white_index*2;  w = 2;  h = 10
    else:     x = 12 + boundary-1;     w = 1;  h = 6
```

键被"按下"（该通道当前 gate 且有对应频率）就填实，否则只画轮廓：

| 状态 | 画法 |
|---|---|
| 未按 | 只画白键顶边一条 1 px 线（10 行里只点第 0 行） |
| 按住 | 白键整块填充 10 行；黑键填充 6 行 |
| 释放后余韵 | 用 `lm_gfx_alpha()` 抖动填充（半亮），能看出"最近响过" |

### 4.3 频率 → 键位

SID 的频率寄存器是 16 位：`f = reg * clock / 16777216`（`clock` = 985248 Hz PAL）。

```c
double f  = reg * 985248.0 / 16777216.0;
int    n  = (int)lround(69.0 + 12.0 * log2(f / 440.0));   /* MIDI 音号 */
int    k  = n - 21;                                       /* A0 = 21 -> 键 0 */
if (k < 0 || k > 87) 不画
```

**注意**：这块板子的 PHI2 是 1.000 MHz 晶振（比 PAL 的 1.023 MHz 低 2.3%），
所以实际音高偏低约 39 音分。键位映射要按**曲子里写的寄存器值**算，
不要按实际听到的音高算 —— 否则同一个音在不同板子上会落在不同的键上。
（这一条和 `docs/` 里 `24 分/26 音分` 的记录一致。）

### 4.4 三个通道从哪读

板端固件已经在 `rpfm_rxreport()` 里**逐条看到每一次寄存器写**
（`CMD_SID_EVENTS` 的 `[dt_lo,dt_hi,addr,data]`，`CMD_SID_WRITE` 的
`[addr,data]`）。所以在中断里顺手维护一份影子寄存器即可：

```c
/* rp23xx_hidrpfm.c 里，紧跟 sid_source_push() 之后 */
if (addr < 0x19)  shm->sid_reg[addr] = data;      /* 0x00..0x18 单芯片编址 */
```

`shm->sid_reg[32]` 加进 `mirror_shm.h`。`oled_ui` 每帧读三个通道：

| 通道 | 频率寄存器 | Gate |
|---|---|---|
| voice 1 | 0x00 / 0x01 | 0x04 bit0 |
| voice 2 | 0x07 / 0x08 | 0x0B bit0 |
| voice 3 | 0x0E / 0x0F | 0x12 bit0 |

（编址按单芯片 0x00..0x18，和 `docs/` 里"片选是常量"的结论一致。）

**这一份数据在板上是免费的**：寄存器写本来就要经过 `rxreport`，多一次
`shm->sid_reg[addr] = data` 是十几纳秒。

### 4.5 `$D418` 音量条

`0x18` 低 4 位 = 主音量（0..15）。画成一个和钢琴**等宽**（104 px）的条：

```
x = 12, w = 104, h = 9
外框 lm_frame，内部填充 w * vol / 15
右侧小字 "12/15"（可选，128 px 宽度可能放不下，模拟器里试）
```

注意：`$D418` 低半字节在大多数曲子的第一帧就是 `0x0F`，然后几乎不变。
所以这条**大部分时间是满的**——这是正常的，它确实是音量而不是"活跃度"。
（对比：WS2812 的红灯显示的是 `$D415-$D418` 的**写入密度**，不是这个值，
两者不要混。）

---

## 5. 旋钮语义

| 操作 | 现在 | 改成 |
|---|---|---|
| 旋转 | `NEXT`/`PREV` 直接进 LUMEN 事件队列 | 在 Status 页上：**切子曲** |
| 短按 SW | `OK` | 进入"选文件"模式（或切到文件列表） |
| 按住 SW 再旋转 | 无 | **切文件** |

实现要点（三处）：

1. **`pump_encoder()`（`oled_ui.c:1764`）** 现在是无条件
   `lm_ui_post(NEXT/PREV)`。改成：先看当前栈顶页要不要接管旋钮
   （页 ops 里加一个可选 `int (*step)(lm_page_t*, int delta)`，
   返回非 0 表示"我消费了"），没消费才走原来的 `lm_ui_post`。
2. **`port_keys()`（`oled_ui.c:1802`）** 已经有 SW 电平（物理 + 遥控 OR）。
   页里用 `lm_hold_progress()` 或自己记电平就能实现"按住 + 旋转"。
3. **发给谁**：板上没有 SD 卡，曲库在上位机。所以"切子曲/切文件"最终
   必须变成**发给 PC 的命令**，而不是板上自己换。

### 5.1 板上 → PC 的按键回传

现在共享内存只有 `key_head/key_tail`（PC → 板）。反过来要加一条：

```c
/* 板端 → 主机：用户在播放器页上的意图 */
volatile uint32_t nav_head;
volatile uint32_t nav_tail;
uint8_t           nav[32];        /* [0] = op   [1..2] = 参数(小端) */

#define NAV_OP_SUBSONG  1         /* 参数 = ±1 */
#define NAV_OP_FILE     2         /* 参数 = ±1 */
```

主机侧 `rpfm_sid` 每收到一份上行报告就顺手看一眼 `nav_head != nav_tail`
（中断 IN 每 1 ms 一份，**不需要额外 EP0 传输**），有货就切曲/切子曲。
这就是用户说的"旋转编码器已经可以控制电脑上的上位软件了"。

**注意顺序**：`rpfm_sid` 现在每 20 帧才读一次水位（`intr_queue_level()`），
读的正是这份报文头。顺带读 nav 不增加任何开销。

---

## 6. 模拟器怎么接（先做这个）

`nuttx-build/simimgui` 已经是**直接编板上那份 `oled_ui.c` + LUMEN**
（`CMakeLists.txt:45`，`-Dmain=oled_ui_main`，不改一行源码）。
所以只缺两样东西：

### 6.1 假 SID 状态源

新加 `src/oled/host_sidstate.c`，和 `host_panel.c` / `host_enc.c` 平级：

```c
/* 模拟器里没有真 SID，也没有 HID。这里直接给 oled_ui 的读点喂数据：
 *   - sid_reg[32]：由"当前曲目"的上位机后端算出来
 *   - unix_time / title / dirname：由模拟器的文件浏览器给出 */
```

`oled_ui.c` 里读 `shm` 的代码在模拟器下要能编译 —— 现在
`HAVE_MIRROR_SHM` 是板端宏，模拟器里给一份等价的本地结构体即可
（`host_sidstate.c` 提供 `mock_shm_get()`，编译期选它还是 `mirror_shm_get()`）。

### 6.2 libsidplayfp 后端接起来

工具链里已经有（`third_party/local/lib/libsidplayfp.a` +
`libresidfp.a`，`rp2350/scripts/build_host.sh` 在用）。模拟器这样接：

```
.sid 文件 ──libsidplayfp──→ 每帧的寄存器写 ──→ sid_reg[32] ──→ 钢琴 + $D418
                                          └──→ title/dirname（SidTuneInfo）
```

关键：**不要重新实现一遍 SID**。`src/sid_lsfp.cpp` 已经有
`ck_clock_hz()` / `resolve_clock()` 和逐周期回调，直接复用。

模拟器里"播放"就是跑这个后端，界面看到的就是**真曲子**驱动出来的钢琴。

### 6.3 模拟器要多一个播放控制面板

```
[打开 .sid]  [▶ 播放] [⏸]  曲目: xxx.sid   子曲 [3/23]
时间: 2026-12-07 18:42:05  (每次播放/校时推给界面)
```

旋钮面板（`input_panel.cpp`）已经存在，直接用它验证"旋转 = 切子曲"。

---

## 7. 落盘：要改的文件

| 文件 | 改什么 |
|---|---|
| `boards/.../mirror_shm.h` | 加 `sid_reg[32]`、`unix_time`、`tz_off_min`、`title[40]`、`dirname[40]`、`info_seq`、`nav_*` |
| `boards/.../rp23xx_hidrpfm.c` | `CMD_UI_INFO 0x3A` 写进 shm；`sid_source_push` 旁边顺手写 `sid_reg` |
| `apps/oled_ui/oled_ui.c` | Status 页重画（钢琴 / 音量条 / 曲名 / 目录名）；`port.rtc_get`；`pump_encoder` 支持页内 step；nav 回传 |
| `simimgui/src/oled/host_sidstate.c`（新） | 模拟器里的假 shm + libsidplayfp 数据源 |
| `simimgui/src/panels/play_panel.cpp`（新） | 打开 .sid、播放/暂停、子曲选择 |
| `rp2350/tools/rpfm_sid.c` | 开播时发 `CMD_UI_INFO`；每 10 s 校时；切曲补发曲名；读 nav |
| `rp2350/tools/rpfm_link.c` | `rpfm_ui_info()` 封装 |

**固件这一版会变**（要加 shm 字段和 `0x3A` 命令），但那是最后一步 ——
先在模拟器里把界面调到满意，再动板端。

---

## 8. 验收顺序

1. **模拟器**：打开一首真 `.sid`，播放，看钢琴键是否跟着音走、
   `$D418` 条是否满格、曲名/目录名/时间是否正确。
   → 截图对比，这一步不需要板子。
2. **模拟器**：旋钮切子曲、按住 SW 旋钮切文件，看 `rpfm_sid` 的播放位置是否跟着变。
3. **板端界面**：只换 `oled_ui.elf`（`HAVE_MIRROR_SHM` 老版本没有新字段时
   要能优雅退化 —— 钢琴画成"全未按下"而不是崩）。
4. **板端数据**：烧新固件，`rpfm_sid` 播真曲子，看钢琴动。

**第 3 步必须能单独成立**：界面先上板、数据后到，这样万一数据链路有问题，
屏幕不会变成黑屏或者乱码。

---

## 9. 明确不做的

- **进度条不做百分比**：曲长不明、默认无限循环，做出来是假的。保持观感。
- **不在板上做 SID 仿真**：钢琴读的是寄存器影子值，不是重新跑一遍 SID。
- **不每帧发 SET_REPORT**：EP0 的楔死缺陷还在，所有状态走共享内存。
- **不碰屏幕初始化逻辑**：`sh1107_open()` / `sh1107_recover()` 保持 v1.18 原样。

---

## 10. 实现进度（2026-12-07 晚，模拟器已跑通）

### 10.1 已完成

| 项 | 位置 |
|---|---|
| 共享内存加字段（版本 1 → 2，**只在尾部追加**） | `mirror_shm.h` |
| `sid_reg[32]` / `sid_reg_seq` / `unix_time` / `tz_off_min` / `title` / `dirname` / `subsong_cur,n` / `file_cur,n` / `info_seq` / `nav` 环 | 同上 |
| `MSHM_IOCTL_ARG()`：ioctl 第三参宽度（板上 32 位 / PC 64 位） | 同上 |
| `port_rtc_get()` 读共享内存时间 | `oled_ui.c` |
| Status 页重画（曲名跑马灯 / 3×88 键钢琴 / `$D418` 音量条 / 目录名 / 子曲序号） | `oled_ui.c` |
| `pump_encoder()` 页内接管：切子曲 / 按住 SW 切文件 → `mshm_nav_push()` | `oled_ui.c` |
| 模拟器共享内存替身 | `simimgui/src/oled/host_sidstate.c` |
| 模拟器 ioctl 垫片 | `simimgui/src/oled/host_posix.c` + `src/oled/sys/ioctl.h` |
| libsidplayfp 播放线程 | `simimgui/src/oled/host_player.c` |
| 命令行 `--play=` `--status` `--steps=` `--holdsteps=` `--ascii=` | `simimgui/src/main.cpp` |

### 10.2 模拟器实测结果

启动：
```
OledSimulator.exe --play=E:\...\sid\games\A_Pig_Quest.sid --status --ascii=st.txt,14
```

`--ascii` 落盘的 128×128 点阵（agent 看不了 PNG，只能这么判版面）：

```
 y=10..18   曲名跑马灯 "A Pig Quest [1/16] - "
 y=20..29   钢琴 voice 1（20 行是整条键床边线，21..29 是 52 条白键缝）
 y=31..40   钢琴 voice 2
 y=42..51   钢琴 voice 3
 y=56..64   $D418 音量条（实测 0x0F -> 满格）
 y=68..76   进度条
 y=84..88   目录名 "games"
 y=95..99   subsong 1/16
```

寄存器实测（`shm regs` 日志，正在出声）：`b2 02 00 86 40 b4 ff dc 20 00 86 40 b4 ff 3a 1d 00 86 40 b4 ff 00 00 00 0f`
→ 三个声部频率都非 0，`$D418 = 0x0F`。

**旋钮切子曲已验证**：`--steps=10,3` 之后 `title='A Pig Quest [2/16]' sub=2/16`。

### 10.3 三个坑（都实际踩到）

1. **`lm_marquee_set()` 只存指针并清零 `t`** —— 每帧调一次等于永不滚动。
   必须靠 `info_seq` 变化触发。
2. **ioctl 第三参宽度**：写法 `(unsigned long)(uintptr_t)&p` 在 PC 上把
   64 位地址截成 32 位，GDB 实测 `r8=0xaf4c5668`（高 32 位没了）⇒ 立刻 SIGSEGV。
   统一走 `MSHM_IOCTL_ARG()`。
3. **3 键布局的 SW 长按是 BACK/主页**：模拟"按住 SW 再转"必须把整个按住
   窗口压在 `LM_KEY3_BACK_MS`(400 ms) 以内，否则松手就退页。

### 10.4 还没做

- 板端：`rpfm_rxreport()` 里写 `sid_reg[]` 和 `CMD_UI_INFO 0x3A`
- 板端：`rpfm_sid` 开播时下发时间/曲名 + 读 `nav` 环
- 模拟器：`play_panel.cpp` 的图形播放控制（现在靠命令行参数）
- 上板验收
