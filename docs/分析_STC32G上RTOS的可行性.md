# STC32G144K246 chiptune 固件：要不要上 RTOS？

日期：2026-12-01
被分析的工程：`E:\working\vscode-projects\STC_Chiptune\STC32G144K246`
芯片：**STC32G144K246** —— 32 位 1T 8051 内核（兼容 C251），
**144 KB SRAM + 246 KB Flash**，100-pin LQFP，12-bit DAC，USB HID/CDC
工具链：**Keil C251**（`L251` 链接器，从 `build/MAIN.MAP` 读出）
实测现状：`SAMPLE_RATE 17640`、`TASK_DIVIDER 294`（≈60 Hz 业务调度）

> **本文档经过三次修正。** 第一版把 RAM 说成"KB 级"（那是 12K128 的参数，
> 张冠李戴差了 20 倍），第二版修正了 RAM 但漏了内存**分层**这个更关键的限制。
> 第三版（本版）把三层内存的真实约束、以及 `link.args` 里白扔 112 KB 这件事写清楚。
> 修正过程保留在 §7，因为"错在哪"比"结论"更有参考价值。

---

## 0. 结论

**这颗芯片 RAM 完全够跑 FreeRTOS（144 KB），真正的瓶颈在别处：
最快的 `data` 段只有 128 字节硬上限，已被八个音源的热路径占满；
工具链是 Keil C251 不是 gcc；17640 Hz 的 ISR 预算没有余量。**

推荐路线：**抬链接器上限（白捡 112 KB）→ 业务出 ISR → 才谈调度器。**

---

## 1. 型号含义：144K 是 SRAM，246 是 Flash

同一个仓库里三个型号互相印证命名规律：

```
STC8H8K64U    →   8K SRAM +  64K Flash
STC32G12K128  →  12K SRAM + 128K Flash
STC32G144K246 → 144K SRAM + 246K Flash
```

**144K = SRAM，246 = Flash（单位 KB）。**

⚠️ 这个工程自己的 `docs/README.md:3` 写的是"144KB Flash"，**是错的**，同一型号两个数字颠倒。
改文档时把这一句一并修正。

---

## 2. 三层内存：这才是真正的约束

8051 派生的核和 ARM 最大的不同：**最快的那个区是硬上限，跟总容量无关。**

| 段 | C251 关键字 | 大小 | 寻址方式 | 周期 | 本工程谁在用 |
|---|---|---|---|---|---|
| **data** | `data` | **128 字节（硬上限）** | 直接寻址 | **1** | ISR 每采样必访的标量 |
| idata | `idata` | 256 字节（含 data） | 间接 `@Ri` | 2 | — |
| **edata** | `edata` | `link.args` 给了 **16 KB** | `SP`/`SPH` 指向 | 2~3 | **C251 的栈在这里** |
| **hdata / xdata** | `xdata` / `hdata` | `link.args` 给了 **16 KB** | 指针 | 3~4 | 冷数据、大缓冲 |

### 2.1 工程自己的注释已经把话说明了

`usb_cdc_test/src/gb.c:109`：

```c
/* 热路径标量放 data 段 (直接寻址, 1 机器周期), 对齐 SCC scc_cnt 等.
 * SOUND 结构体较大 (~40 字节 × 4 = 160B), 全放 data 会和 SCC/USB 挤爆, 故留 xdata.
 * data 段只给 render 每采样必访的标量: base_count + ctrl. */
static SOUND xdata gb_snd1, xdata gb_snd2, xdata gb_snd3, xdata gb_snd4;
static SOUNDC xdata gb_ctrl;
static u8     xdata gb_regs[0x30];
static u32    data gb_base_count;
```

`usb_cdc_test/src/scc.c:8`：

```c
/* ISR 热路径: data */
static u32 data scc_cnt[SCC_CHANS];
static u32 data scc_step_val[SCC_CHANS];
static u8  data scc_vol[SCC_CHANS];
static u8  data scc_key[SCC_CHANS];
/* 非热路径: xdata */
static u16 xdata scc_freq[SCC_CHANS];
static s8  xdata scc_wav[SCC_CHANS][SCC_WAVLEN];
```

**注意这里的设计逻辑**：`scc_wav`（波形表，读得少）放 `xdata`；`scc_cnt`（每采样都要读写）放 `data`。
这是有意识的、必须在 C251 上做的划分，因为在 `data` 里多放一个字节，
`xdata` 里就少一个字节的 3~4 周期访问。**这是 8051 上最基本的性能优化手法。**

### 2.2 所以"144K 很够"要打折扣

- **总量够**：144 KB SRAM，FreeRTOS 要 3–5 KB，占 3%，可忽略。
- **最快的那 128 字节不够**：一个 TCB 至少要保存 `R0-R11` + `DPTR` + `PSW` + `SP` + `SPH`
  ≈ 20 字节。**6 个任务的 TCB 就把 `data` 段吃光**，而 `data` 现在正被八个音源的热路径用着。
- TCB 放 `xdata` 不是不行，但每次上下文切换就是几十次 3~4 周期的 MOVX，
  在 56.7 µs 的 tick 预算里这是实打实的损耗。

---

## 3. 白扔了 112 KB：`link.args` 的问题

工程根目录的 `link.args`（决定 `L251` 怎么划地址空间）：

```
CASE CLASSES (HCONST(0x0-0xFFFFF), EDATA(0x0-0x3FFF), HDATA(0x0-0x3FFF))
```

换算：

| 类 | 声明上限 | 实际 |
|---|---|---|
| `EDATA` | `0x0000-0x3FFF` | **16 KB** |
| `HDATA` | `0x0000-0x3FFF` | **16 KB** |
| 合计 | | **32 KB** |
| 芯片实际 SRAM | | **144 KB** |

**112 KB 完全闲置。** 这不是芯片的限制，是这一行配置没跟着芯片型号更新。

**影响**：
- 栈（`edata`）只有 16 KB 的声明空间
- 冷数据/大缓冲（`hdata`）也只有 16 KB
- 而芯片有 144 KB

**这一条是零风险、零改代码的收益**：抬上去，栈和缓冲立刻宽松一倍以上。
但它**碰不到 `data` 段那 128 字节**——那是物理上限，不在 `link.args` 控制范围内。

---

## 4. 现在的代码真实结构

### 4.1 一个 ISR 干了五件事

```c
void timer0_isr(void) interrupt 1 {          /* 17640 Hz → 56.7 µs/tick */
    ... 渲染 6~8 个音源 ...
    out = 128 + (u8)mix;
    PWMB_CCR5L = out;                        /* DAC 输出 */
    sample_tick++;

    if (++task_div >= TASK_DIVIDER) {        /* 每 294 tick ≈ 60 Hz */
        task_div = 0;
        process_uart();                      /* ← 业务代码在 ISR 里 */
        if (test_active) test_tick();
        led_tick_update();                   /* ← 8 颗 LED 刷新 */
    }
}
```

**混音（硬实时）和业务（软实时）住在同一个中断里。** `TASK_DIVIDER 294`
的本质是"把业务频率压到 60 Hz，好让混音别被顶掉"——用降低业务响应换音频稳定。

### 4.2 规模实测

| 文件 | 行数 | 职责 |
|---|---|---|
| `ay8910.c` | 229 | AY8910 |
| `sn76489.c` | 165 | SN76489 |
| `fm.c` | 526 | FM |
| `gigatron.c` | 123 | Gigatron TTL |
| `wt.c` | 469 | 波形表 |
| `adpcm.c` | 442 | ADPCM |
| `brr.c` | 370 | BRR（SNES） |
| `nes.c` | 364 | NES APU |
| `gb.c` | 553 | GB DMG |
| `saa1099.c` | 280 | SAA1099 |
| `ym2413.c` | 359 | YM2413 |
| `main.c` | 457 | ISR + 串口 + 混音 + 调度 |
| **合计** | **~9600 行** | |

- **115 个可变 `static` 全局**（`grep '^static [^(]*;' *.c | grep -v const | wc -l`）
- **19 个跨文件 `extern`**
- `process_uart()` 是 **200 行手工状态机**（`peek+wait` 模式：
  `if (TX1_Cnt == RX1_Cnt) break;` 反复用）
- `ay_active`/`sn_active`/`fm_active`/`gt_active`/`wt_active`/`pcm_active`/`brr_active`
  **七个 bit 散在 `main.c`**，业务和音频靠它们耦合

### 4.3 "核心越多越慢"是真实现象

每加一个音源，ISR 里就固定多一段：

```c
if (xxx_active) mix += xxx_render() * 3 / 2;
if (xxx_active) { if (!xxx_channel_mask()) xxx_active = 0; }
```

多一次判断 + 一次调用 + 两次乘除，**线性叠加**。
而且 `* 3 / 2` 这种在 C251 上要调 `STC32G_MDU32.LIB`（软件库，无硬件除法器）。

---

## 5. 三条路分别算账

### 5.1 NuttX：不行，但理由不再是 RAM

| 项 | NuttX 需求 | 本芯片 | 判定 |
|---|---|---|---|
| RAM | 最小 32 KB | **144 KB** | ✅ **满足** |
| 工具链 | gcc/clang + GNU ld + ELF | **Keil C251 + L251 + HEX** | ❌ 硬障碍 |
| 内存模型 | 平坦 32 位地址空间 | `data`/`edata`/`hdata` 分段 + 8 位 `SP` | ❌ 不在其抽象内 |
| 中断向量 | NVIC 风格 | 8051 传统 + `interrupt N` 语法 | ❌ |

**RAM 这一条我原来写错了，现在划掉。** 真正的障碍是工具链和内存模型。

### 5.2 FreeRTOS：装得进，但收益/代价要掰清

**能装进**：6–10 KB Flash / 1–2 KB RAM，144 KB SRAM 里占 3%。

**代价（按严重程度）**：

1. **`data` 段 128 字节已满。** TCB 要么挤掉热路径标量（直接毁性能），
   要么放 `xdata`（每次切换几十次 MOVX）。
2. **`configTICK_RATE_HZ 1000`** 在 17640 Hz 之外再插一个中断；
   `taskENTER_CRITICAL()` 关中断会推迟音频 ISR。
3. **`process_uart()` 解析一条 FM 命令要连写多个寄存器**，这段时间若进临界区就丢 tick。

**收益**：
- 业务不再挤占混音（`TASK_DIVIDER 294` 想做的事，RTOS 能做得更彻底）
- `process_uart()` 那 200 行手工状态机能换成 `xQueueReceive(..., portMAX_DELAY)`，代码短一半
- 优先级、看门狗、超时都是现成的

**判断：可讨论，但不划算。** 瓶颈在 56.7 µs 预算和 128 字节 `data`，
而 RTOS 的所有机制（tick、切换、临界区、TCB）**都只会让这两样更紧**。

### 5.3 最优解：协程 + 状态机 + 协作式任务表

三条改动，按收益排序：

**第一步：抬 `link.args` 的上限（零风险，白捡 112 KB）**

```
EDATA(0x0-0x3FFF) → 抬到芯片实际值
HDATA(0x0-0x3FFF) → 抬到芯片实际值
```

**第二步：`process_uart()` 出 ISR**

```c
/* 现在：在 ISR 里解析 */
if (++task_div >= TASK_DIVIDER) { process_uart(); ... }

/* 改成：ISR 只把字节塞队列，主循环解析 */
void timer0_isr(void) interrupt 1 {
    ...
    while (RX1_Cnt != TX1_Cnt) cmd_queue_push(RX1_Buffer[TX1_Cnt++]);
}

void main(void) {
    while (1) {
        if (cmd_queue_pop(&cmd)) dispatch(cmd);
        /* 其余时间做 LED / 按键 / 状态显示 */
    }
}
```

**第三步：`*_render()` 的乘除换移位**

`mix += ay_render() * 3 / 2;` → `mix += (ay_render() * 3) >> 1;`
抑或 `x + (x >> 1)` = `x * 1.5`。八个核心各一次，省下的周期可测。

**第四步（可选）：协作式任务表，约 50 行**

```c
typedef struct {
    void (*tick)(void);
    u16  period;
    u16  counter;
} task_t;

static task_t g_tasks[] = {
    { uart_service,   1, 0 },
    { led_refresh,  294, 0 },
};
```

主循环轮询这张表。**零 RAM 开销（表在 Flash 里），零抢占**。
它提供"管理"这个属性，不提供"抢占"这个属性。

---

## 6. 一句话

**这颗芯片配不上 NuttX（工具链 + 内存模型，不是 RAM），
勉强能上 FreeRTOS 但会跟热路径抢那 128 字节 `data`。**

**它最适合的是「ISR 只做音频 + 主循环跑协程/状态机 + 纪律严格的接口契约」。**

而且老板说的"没有线程管理是裸机最大的毛病"——**真正的解药不是引入线程，
是引入边界。** 线程只是实现边界的一种手段，代价是 RAM 和不可预测的抢占。
在 56.7 µs 的预算里，主动让出是朋友，被动抢占是敌人。

**最痛的其实不是"没有调度器"，是 `process_uart()` 那 200 行手工状态机和 115 个全局变量。**
先改这个，"要不要 RTOS"的问题自己就消失了。

---

## 7. 修正记录（错在哪比结论更有用）

| 版本 | 我说了什么 | 错在哪 | 打醒我的 |
|---|---|---|---|
| 第一版 | "RAM 是 KB 级（4 KB SRAM + 8 KB XRAM），NuttX 装不进" | 把 `STC32G12K128` 的参数套到了 `144K246` 上，**差 20 倍** | 老板指出"型号含义你知道吗" |
| 第二版 | 修正了 RAM，继续主张不上 RTOS | 漏了内存**分层**：最快的 `data` 只有 128 字节硬上限 | 老板指出"这里面好像分 IRAM 和 XRAM" |
| 第三版（本版） | 补上三层内存、`link.args` 白扔 112 KB、`data` 段是真实瓶颈 | — | — |

**教训**：看到一个型号里的两个数字，**先确认哪个是 RAM 哪个是 Flash**，
不要用同系列低端型号的参数推高端型号。而且 8051 派生的核必须看"段"，
不能只看总容量——**总容量和可用的快内存是两件事。**

---

## 8. 相关文档

- `E:\working\vscode-projects\STC_Chiptune\docs\decoupling.md` —— 该工程自己的解耦计划
- `E:\working\vscode-projects\STC_Chiptune\STC32G144K246\usb_cdc_test\src\gb.c:109`
  —— 热/冷路径分段的原始注释
- `E:\working\vscode-projects\STC_Chiptune\STC32G144K246\link.args` —— 链接器地址空间划分
