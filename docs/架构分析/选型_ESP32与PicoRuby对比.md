# ESP32-P4 / S3 选型（复古音频方向）+ PicoRuby 与 NuttX 的关系

日期：2026-12-01
方法：在 NuttX 主树（WSL `~/nuttx-ws/nuttx`）+ `refs/picoruby-src` 上实测，
不看宣传材料。

---

## 0. 结论

| 问题 | 答案 |
|---|---|
| ESP32-P4 还是 S3？ | **S3。** 见 §1，P4 在 NuttX 上是残的 |
| 复古音频芯片项目的最佳平台？ | **RP2350（因为 PIO），不是 ESP32**。见 §2 |
| PicoRuby 是完整操作系统吗？ | **不是**。是 mruby VM + 一层外设驱动 + shell 的集合。见 §3 |
| PicoRuby 相对 NuttX 的优势？ | **三样真的**：PIO 运行时装载、Ruby 热加载、RAM 占用。见 §4 |

---

## 1. ESP32-P4 vs S3：NuttX 上的实测对比

### 1.1 板级数量（成熟度最直接的指标）

```
ESP32-S3（xtensa）  10 个板级目录
  esp32s3-devkit / esp32s3-eye / esp32s3-box / esp32s3-korvo-2
  esp32s3-lcd-ev / esp32s3-m5-cardputer / esp32s3-8048S043
  esp32s3-lhcbit / esp32s3-meadow / esp32s3-r8

ESP32-P4（risc-v）   3 个板级目录
  esp32p4-function-ev-board / esp32p4-pico-wifi-wareshare / esp32p4-tab5
```

### 1.2 SMP：S3 有，P4 一个都没有

```bash
$ grep -rn 'CONFIG_SMP=y' boards/xtensa/esp32s3/
boards/xtensa/esp32s3/esp32s3-devkit/configs/smp/defconfig:53:CONFIG_SMP=y
boards/xtensa/esp32s3/esp32s3-devkit/configs/spiflash/defconfig:53:CONFIG_SMP=y
boards/xtensa/esp32s3/esp32s3-devkit/configs/mbedtls/defconfig:97:CONFIG_SMP=y
...（共 5 处）

$ grep -rn 'CONFIG_SMP=y' boards/risc-v/esp32p4/
（空）
```

**P4 是双核 RISC-V，但 NuttX 上没有任何板级配置开过 SMP。** 这意味着双核里
一个核要么闲置，要么得你自己把它拉起来——和 RP2350 上的情况一模一样。

### 1.3 I2S（音频输出必经之路）：两边都有，但成熟度不同

`arch/risc-v/src/common/espressif/esp_i2s.c` 是**共享驱动**，P4 和 RISC-V 系的
C3/C6/H2 都走它。两边都有 `i2schar` 板级配置：

```
boards/xtensa/esp32s3/esp32s3-devkit/configs/i2schar/defconfig
boards/risc-v/esp32p4/esp32p4-function-ev-board/configs/i2schar/defconfig
```

P4 的配置里连引脚都写好了（`I2S0_DOUTPIN=10`、`I2S0_MCLKPIN=21`），
S3 的配置里没有具体引脚（用板级默认）。**两边都能跑，但 S3 的样板更多。**

### 1.4 ESP32 家族没有 PIO 的等价物

这是对复古音频芯片最关键的一条。NuttX 里 ESP32 的"特殊时序外设"清单：

| 驱动 | 行数 | 能做什么 | 能不能替代 PIO |
|---|---|---|---|
| `esp_rmt.c` | 459 | 红外/RGB LED 的单线时序 | ❌ 只做收发脉冲串，没有状态机 |
| `esp_dedic_gpio.c` | 440 | 几个 GPIO 并行输出 | ❌ 只有 `out` 语义，没有 `wait`/`in`/分支 |
| `esp_mcpwm.c` | — | 电机 PWM | ❌ |
| `esp_pcnt.c` | — | 脉冲计数 | ❌ |
| `esp_ledc.c` | — | LED PWM | ❌ |
| `esp_i2s.c` | — | I2S 音频 | ⚠️ 能出音频，但做不了总线时序 |

**没有一个能做出 RP2350 PIO 那种"自定义总线状态机"。**

---

## 2. 复古音频芯片项目：为什么 RP2350 更合适

复古音频芯片（SID / AY8910 / YM2612 / SN76489 / SCC / NES APU）的共同需求：

**① 寄存器写入的时序必须准。** SID 的写入窗口是 1 µs 级；YM2612 的
`/WR` 脉宽有下限；AY 相对宽松但鼓点间隔是 137–181 µs。

**② 有时候要自己造总线。** 我们这块 RP2350 板上，SID 的 11 根线（数据 8 + A0 + /CS + /WR）
全靠 PIO 状态机驱动，`wait 0` → `out` → `wait 1` 的 PHI2 定相是自己写的。

**③ 采样回放要 DMA 协同。** ADPCM / DMC / BRR 都是"定时器触发 → 取一个字节 →
算一步"。

对照三种平台：

| 平台 | 寄存器写入时序 | 自定义总线 | 采样回放 |
|---|---|---|---|
| **RP2350** | PIO 精确到 1 个 PIO 时钟（默认 1 µs，可调） | ✅ **PIO 任意写** | DMA + PIO |
| ESP32-S3 | GPIO 直写，受中断/调度干扰 | ❌ RMT 只能做脉冲串 | I2S + DMA ✅ |
| ESP32-P4 | 同上 | ❌ 同上 | I2S + DMA ✅ |

**如果说 ESP32 有一个明确的优势场景，是"用 I2S 输出已经算好的音频"**
——也就是软件合成（像这个 STC 工程、或者 `spfmplayer` 那类）。
**而"要精确驱动一颗真实的老芯片"，PIO 是无可替代的。**

### 2.1 如果非要在 ESP32 上做，选 S3 而不是 P4

| 判据 | S3 | P4 |
|---|---|---|
| NuttX 板级数 | 10 | 3 |
| SMP 配置 | ✅ 5 个 | ❌ 0 个 |
| I2S | ✅ | ✅ |
| 无线（若要串流/OTA） | ✅ WiFi+BLE 内置 | ❌ **没有内置无线**，要靠 C6 协处理器 |
| MIPI 屏（若要大屏 UI） | ❌ | ✅ MIPI-DSI + PPA + H.264 |
| 主频 | 240 MHz 双核 Xtensa | 400 MHz 双核 RISC-V |

**结论：复古音频方向选 S3。** P4 的价值全在"大屏 + 视频"（MIPI-DSI、2D 加速、
H.264），对音频毫无增益，而且 NuttX 支持明显更薄。

---

## 3. PicoRuby 是完整操作系统吗

**不是。** 实测它的分层：

```
你的 .rb 应用
    ↓
PicoRuby shell（36 个 .rb 命令：ls/cat/cp/free/df/vim/irb/ping/ntpdate…）
    ↓
mruby VM（mruby 或 mruby/c 两种，4.x 起分别叫 PicoRuby / FemtoRuby）
    ↓
mrbgems（120 个，含 picoruby-pio / picoruby-gpio / picoruby-i2c / picoruby-littlefs）
    ↓
标准 C 库（glibc / Newlib / Newlib-nano）
    ↓
裸机
```

### 3.1 它有什么

| 能力 | 有没有 | 实测 |
|---|---|---|
| 抢占式调度器 | ✅ **有** | `mruby-task` 2,156 行，`MRB_TICK_UNIT 4` ms、`MRB_TIMESLICE_TICK_COUNT 3` → **时间片 12 ms** |
| 优先级 | ✅ 有 | 0–255，数值小优先 |
| 文件系统 | ✅ littlefs | `mrbgems/picoruby-littlefs` |
| shell | ✅ 36 个命令 | 含 `vim`、`irb`、`ping`、`ntpdate` |
| 网络 | ✅ lwIP + CYW43 | 需要在 gem 里选 |
| PIO | ✅ **运行时装载** | `picoruby-pio` |
| 系统调用边界 | ❌ **没有** | 所有代码在同一个地址空间 |
| 进程隔离 | ❌ 没有 | |
| 内存保护 | ❌ 没有 | |

### 3.2 它缺什么

**没有内核态/用户态边界**（`grep syscall README.md` 返回空）。所有 Ruby 代码和
C 驱动在同一个特权级、同一个地址空间。所以：

- 一个 Ruby 死循环会锁死整个系统（调度器只能抢在 VM 指令边界）
- 一个野指针能改掉任何东西
- **没有"app 崩了系统还在"这回事**

**所以它更像"一个带调度器的固件框架"，不是"操作系统"。**
和 NuttX 的差别不是功能多少，是**有没有那层边界**。

### 3.3 一个容易踩的命名坑

README 第 16 行明写：

> From version 4.x, we call the artifacts below:
> - **PicoRuby** (used to be MicroRuby) ... mruby VM version
> - **FemtoRuby** (used to be PicoRuby) ... mruby/c VM version

**4.x 之后 "PicoRuby" 这个名字指代变了。** 老资料（2024 年之前的）说"PicoRuby"
指的是现在的 FemtoRuby。RAM 指标也对应不同：
- PicoRuby（mruby VM）：**512 KB RAM 或更少**（带网络）
- FemtoRuby（mruby/c VM）：**128 KB RAM 或更少**

---

## 4. PicoRuby 相对 NuttX 的优势

按"是否真的对我们有用"排序：

### 4.1 ✅ PIO 运行时装载 —— 这是真的优势

`picoruby-pio` 提供 `pio_sm_config_t` 的 Ruby 绑定（`src/mruby/pio.c` 316 行），
可以运行时配置状态机。对比我们 NuttX 线的现状：

| | PicoRuby | NuttX（我们的实现） |
|---|---|---|
| PIO 程序装载 | ✅ gem 里现成 | ⚠️ 我们自己写了 `pio_job` / blob_loader |
| 卸载/重配 | ✅ | ⚠️ 自己写了租约表 |
| 引脚 FUNCSEL 重映射 | ✅ | ⚠️ 自己处理 |

**但要注意：这个 gem 没有 `pio2` 也没有 IRQ 支持**（`grep -n 'pio2\|irq'` 返回空）。
我们板上 PIO0 和 PIO1 都被占，只剩 PIO2——**这一条正好卡住。**

### 4.2 ✅ Ruby 热加载 —— 比 ELF 更贴近"改文件即生效"

PicoRuby 的应用就是 `.rb` 文件，改完 `mpremote` 或 shell 里 `cp` 一下就生效，
不需要编译。对比我们的 ELF 流程（改 C → `mkapp.sh` 编 60~90 s → `put` → `run`）。

**对"改业务逻辑"这件事，Ruby 热加载确实更快。** 这是它最实在的卖点。

### 4.3 ✅ RAM 占用小

| | PicoRuby | NuttX |
|---|---|---|
| 最小 RAM | 128 KB（FemtoRuby） | 32 KB（理论），实际用起来 100+ KB |
| 我们实测 | — | text 319,740 / RAM 71,104 |

对 RP2350 的 520 KB 来说，两边都装得下，**这一条不是决定性因素**。

### 4.4 ⚠️ 但它的硬伤正好打在我们的红线上

| 我们的需求 | PicoRuby 能不能满足 |
|---|---|
| 1 µs 级 SID 总线写入 | ❌ **纯 Ruby 做不到**，12 ms 时间片差 4 个数量级 |
| PIO2（PIO0/1 已被占） | ❌ gem 不支持 pio2 |
| PIO IRQ | ❌ gem 不支持 |
| Windows 上构建 | ❌ **上游只在 WSL2-Ubuntu 上开发，从没跑通 Windows 构建**（2026-11-30 实测打了 6 个补丁仍未出 uf2） |
| USB HID 设备类 | ⚠️ 有 `picoruby-ble-hid`（BLE），USB HID 未见 |

**结论：PicoRuby 的优势集中在"应用层热加载 + PIO 运行时配置"，
但它解决不了实时域，而且缺少 pio2/IRQ、Windows 构建不可用。**

### 4.5 一句话对比

| | NuttX | PicoRuby |
|---|---|---|
| 是什么 | 完整 RTOS（POSIX + VFS + 设备模型 + 特权级） | mruby VM + 驱动 + shell 的集合 |
| 热加载载体 | ELF（编 60–90 s，put 150 ms） | `.rb` 文件（改即生效） |
| 实时能力 | 无（要 Core 1 裸跑） | 无（12 ms 时间片） |
| 生态 | 10,487 个 .c，6 个 RP2350 板 | 3,623 个 .c + 14,172 个 .rb，120 个 gem |
| Windows 构建 | ✅ WSL 里编 | ❌ 跑不通 |
| 适合 | 多 app、要边界、要稳定 | 快速迭代业务逻辑、脚本化 |

**两者不是替代关系，是层次不同。** 真想两者兼得，理论上可以
"NuttX 管硬件 + PicoRuby 跑业务"，但那是两个调度器摞一起——和之前讨论
PicoRuby+FreeRTOS 时的结论一样：**别把两个调度器摞一起。**

---

## 5. 落到我们的项目上

### 5.1 复古音频芯片 → RP2350 是正确选择

不是"RP2350 性能更好"，是**只有它有 PIO**。ESP32 全家（含 P4）都没有
可编程总线状态机，做不了"用 1 µs 精度驱动一颗真实 SID"。

### 5.2 如果哪天要做"带屏的复古音乐播放器"

那时候 P4 才进入视野：
- MIPI-DSI 大屏 + PPA 2D 加速 + H.264（可以播 MV）
- 但**音频还是软件合成走 I2S**，不是驱动真实芯片

### 5.3 PicoRuby 值得借鉴的三件事

1. **`pio_sm_config_t` 的序列化方式**（我们自己做 blob 时可以参考）
2. **`mruby-task` 的调度实现**（2,156 行，是"轻量抢占调度器"的完整参考）
3. **`.rb` 热加载的体验**（改文件即生效，比编 ELF 快一个数量级）

---

## 6. 参考

| 路径 | 内容 |
|---|---|
| `refs/picoruby-src/` | PicoRuby 全树，965 MB |
| `mrbgems/picoruby-mruby/lib/mruby/mrbgems/mruby-task/src/task.c` | 2,156 行调度器 |
| `mrbgems/picoruby-pio/src/mruby/pio.c` | 316 行 PIO Ruby 绑定 |
| WSL `~/nuttx-ws/nuttx/boards/xtensa/esp32s3/` | 10 个 S3 板级 |
| WSL `~/nuttx-ws/nuttx/boards/risc-v/esp32p4/` | 3 个 P4 板级 |
| WSL `~/nuttx-ws/nuttx/arch/risc-v/src/common/espressif/` | ESP32 共享驱动（含 `esp_i2s.c` / `esp_rmt.c`） |
