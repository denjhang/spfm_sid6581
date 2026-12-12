# 总线隔离 · SPI 化方案（修订版）

> 2026-12-02。承 [总线隔离_开源方案调研.md](总线隔离_开源方案调研.md)。
>
> **本版修正了上一版三处错误**，上一版的"16 位分法 / 删掉 374 / 595 在哪儿"全部作废：
>
> | 上一版写的 | 错在哪 |
> |---|---|
> | "MegaMod 板上没有 595" | 595 本来就在**主板侧**（MegaGRRL Desktop / 便携主板），音乐模块（MegaMod 载板）只有 165、164245、245。驱动里 `Driver_SrBuf[2]` 一次移 16 位也只在主板上发生。这不是"发现"，是它的正常分层 |
> | "SID 有独立 A0–A4，所以 16 位这样分，374 全删" | **SPFM 总线是固定规格**。加地址线等于重做总线，会打破与 YM 系列的兼容。**374 必须保留**，它是把接口标准化的关键 |
> | "用 ISO7741，PHI2 过不去要换 ADuM151N" | 回读有两路，前向有四路，**ISO7762（4F/2R）才对** |

---

## 0. 正确的位置关系

```
                        ┌──────────────── 隔离栅 ────────────────┐
  MCU ──SCK/MOSI/LOAD/MCLK(4路前向)──► ISO7762 ──► 595 ×2 ──► SPFM 并行总线 ──► 374/02/32 ──► SID
      ◄──QH/IRQ(2路反向)────────────           ◄── 165   ◄── 总线读回 / 中断
```

**595/165 是挂在 MCU 侧的适配器，不是替代 374 的东西。**

它做的事是：把 MCU 的"4 根 SPI 线"翻译成项目自己已经定死的 **SPFM 并行总线规格**
（`D0–D7 / WR# / RD# / A0 / CSn`）。芯片侧一个字节都没变——374 照样锁地址，
02/32 照样编码 `TRIG_n`，8580 的滤波寄存器照样靠这张表。

**这才是"接口标准化"的含义**：芯片侧永远是 SPFM 并行总线，换 MCU 只换适配器另一头。
同一块适配器接 SID、YM2413、AY8910 都不用改，因为它们的芯片侧本来就是同一套总线。

**MCLK 是第 4 路前向，不能省**（详见 §1.2）：SID 内部没有振荡器，
而且我们现在能靠 `CMD_PHI2` 在 PAL/NTSC 之间切频率——隔离侧自己造晶振就把这个能力丢了。

（MegaGRRL 是反过来的：它的 595 直接产出芯片原生静态总线。我们不需要学这一点，
因为我们已经有自己的总线标准了。）

---

## 1. 隔离器的通道账：ISO7762

你列的六路信号正好对得上 **ISO7762 = 4 前向 / 2 反向**（已核实：6 通道、100 Mbps、
5000 Vrms、16-SOIC、传播延迟 10.7 ns）。

| 方向 | 信号 | 说明 | 能不能省 |
|---|---|---|---|
| 前向 1 | SCK | 595 的 SHCP | 不能 |
| 前向 2 | MOSI | 595 的 DS | 不能 |
| 前向 3 | LOAD | 595 的 STCP（锁存输出到总线） | 不能 |
| 前向 4 | MCLK | SID 的 PHI2，985248 / 1022727 Hz | **不能，见 §1.2** |
| 反向 1 | QH | 165 的串行输出，SPI MISO | YM 系要；纯 SID 可先不装 |
| 反向 2 | IRQ | 并行总线中断线 | YM 系要；纯 SID 没有 |

**为什么不是 ISO7741**：7741 是 3F/1R，反向只有一路，装不下 QH 和 IRQ。
**为什么不是 ADuM151N**：151N 是 4F/1R，同样少一路反向。

### 1.2 MCLK 必须从 MCU 侧过栅

**主时钟由 MCU 出，这是通例，不是特例。** MegaGRRL 整个 `clk.c` 就是干这个的，
两根脚在板上是输出：

```c
// clk.c:227
gpio_matrix_out(PIN_CLK_FM, I2S0O_BCK_OUT_IDX, 0, 0);   // I2S 分频出精确频率
// clk.c:231
gpio_matrix_out(PIN_CLK_FM, LEDC_HS_SIG_OUT0_IDX, 0, 0); // 或 LEDC
```

选 I2S+APLL 就是为了**任意频率**：`player.c:390` 按曲目改 `Clk_Set(CLK_FM, FmClock)`。
YM 系那些奇怪频率（OPN 的 8 MHz、OPL 的 3.58 MHz、MSM6258 的 4 MHz…）
都由 MCU 现算现给，**省掉板上那一堆晶振和分频链**。

**SID 尤其如此，而且比 YM 更硬**：6581/8580 内部没有振荡器，PHI2 是它唯一的主时钟，
必须外部灌。我们板上现在是 PIO 的 `phi2_gen` 出 GPIO14（985248 / 1022727 Hz），
上位机还能 `CMD_PHI2` 切 PAL/NTSC。

| 芯片 | 主时钟 | MCLK 过栅 |
|---|---|---|
| **SID 6581 / 8580** | **必须 MCU 给**（内部无振荡器） | **要** |
| YM2413 / YM2608 / AY8910 | MCU 的 I2S/LEDC 出，任意频率 | 要 |
| YMU762（这块载板） | 自带 X1 = 12.288 MHz 晶振 —— **唯一的例外** | 不要 |

**MegaMod 的 YMU762 载板是唯一不给时钟的**：那颗晶振焊在模块上，于是
`SetClk_GPIO()`（`ymu762_driver.c:121-145`）把 `PIN_CLK_FM` **从输出改成 IRQ 输入**。
换个说法：**这根脚在 MCU 给时钟的板子上是 MCLK 输出，在自带晶振的板子上是 IRQ 输入，
两者不能同时用。** 换芯片时这一根要单独确认。

**结论：我们走通例，MCLK 从 MCU 过栅。** 隔离侧自造时钟的三条退路全是坑：
1.000 MHz 有源晶振让 PAL 曲目偏高 26 音分；0.985248 MHz 没有现成晶振；
而且两条都会丢掉 `CMD_PHI2` 切频率的能力——而 SID 是**必须**同步的那个，
时钟一旦不在 MCU 手里，同步就无从谈起。

过栅本身毫无难度：几十 kHz 到几 MHz 的方波，25 kV/µs CMTI 远超需求，
比 SPI 那几路还宽松。

**所以前向必须是 4 路，MCLK 占死第 4 路。** "3 路前向够不够"这个问题到此关掉。

### 1.1 器件选型

- **74HCT595 ×2**，5 V 供电。不要用 74HC595：5 V 下 VIH = 3.15 V（0.7·VCC），
  隔离器送过来的 3.3 V 摆幅踩在边线上；HCT 的 TTL 阈值 2.0 V 没这个问题。
- **74HCT165**，理由同上。
- 你已经在用的 ISO7741 + IB0505S 组合，把它当已验证的地基：**地平面彻底分开**
  这个程度足够把 USB 噪声干掉，不需要再讨论纹波。

---

## 2. 读回机制：165 的全部控制线都从 595 来

这是整套方案里唯一需要"看懂"的地方，也是 MegaGRRL 只用两路反向就能工作的原因。

### 2.1 复用关系（源码：`ymu762_driver.c:49-58`）

```
SR_BIT_WR   ->  1.ymu762-WR    2.74hc165-CLOCK（移位时钟）
SR_BIT_IC   ->  1.ymu762-RD    2.74hc165-LD（锁存并口数据）
SR_BIT_A0   ->  1.ymu762-A0    2.74hc245-G（识别扩展板类型时隔离 165 数据输出）
SR_BIT_A1   ->  74ALVC164245 1OE（读取时隔离数据总线）
PIN_CLK_PSG <-  74hc165-QH（串行数据回 MCU）
```

**一句话：165 的 /LD 就是总线的 RD 选通，165 的 CLK 就是总线的 /WR。**
两根信号本来就在总线上，复用它们，所以跨栅不需要多一根线。

这也解释了为什么是"两路反向"而不是"一路反向 + 一堆控制线"。

### 2.2 读一个字节的完整动作（`ymu762_driver.c:168-207`）

```c
uint8_t Driver_Ymu762Read(uint8_t Port)
{
    /* ① 选端口：A0 位 */
    if (Port == 0) Driver_SrBuf[SR_CONTROL] &= ~SR_BIT_A0;
    else           Driver_SrBuf[SR_CONTROL] |=  SR_BIT_A0;

    /* ② 预置总线：WR 拉高（165 CLK 空闲高）、A1 拉高（164245 输出高阻） */
    Driver_SrBuf[SR_CONTROL] |= SR_BIT_WR;   // 165 CLK high
    Driver_SrBuf[SR_CONTROL] |= SR_BIT_A1;   // 164245 1OE -> 高阻，595 松开总线
    Driver_Output();

    /* ③ 读周期：CS 低 -> RD 低 -> RD 高（这个上升沿让 165 抓并口数据） */
    Driver_SrBuf[SR_CONTROL] &= ~SR_BIT_FM_CS;   // /cs low
    Driver_SrBuf[SR_CONTROL] &= ~SR_BIT_IC;      // RD low  = 165 /LD
    Driver_Output();
    Driver_SrBuf[SR_CONTROL] |= SR_BIT_IC;       // RD high = 165 /LD 上升沿，锁存
    Driver_SrBuf[SR_CONTROL] |= SR_BIT_FM_CS;    // /cs high
    Driver_SrBuf[SR_CONTROL] &= ~SR_BIT_A0;
    Driver_Output();

    /* ④ 把 CLK 预置低，然后移 8 位 */
    Driver_SrBuf[SR_CONTROL] &= ~SR_BIT_WR;      // 165 CLK low
    Driver_Output();

    for (i = 0; i < 8; i++) {
        data = data << 1;
        if (gpio_get_level(PIN_CLK_PSG) == 1) data |= 0x01;   // 读 QH
        Driver_SrBuf[SR_CONTROL] |=  SR_BIT_WR;   // CLK high
        Driver_Output();
        Driver_SrBuf[SR_CONTROL] &= ~SR_BIT_WR;   // CLK low
        Driver_Output();
    }
    return data;
}
```

四点值得记住：

1. **`SR_BIT_A1` = 164245 的 1OE#。** 写的时候清掉（使能，让 595 驱动总线），
   读的时候置起（高阻，让目标芯片驱动总线）。没有这一步，595 会和芯片抢总线。
   代码里 `ymu762_driver.c:155` 写周期清、`:178` 读周期置，两处对称。
2. **/LD 的上升沿锁存。** 对外部芯片是 RD 的收尾沿，对 165 是并行装载沿，一个沿干两件事。
3. **CLK 用 WR 复用。** 读的时候总线不用写，WR 空闲，拿来移位不会干扰芯片。
4. **QH 是唯一的反向数据线**，接到 MCU 的普通 GPIO（`PIN_CLK_PSG`，GPIO33），
   靠软件逐位采样，不是硬件 SPI 的 MISO。

### 2.3 代价：读一字节 ≈ 21 次 16 位 SPI 传输

`Driver_Ymu762Read` 里 `Driver_Output()` 的调用次数：4 次（选端口/预置/读脉冲/收尾）
+ 1 次（CLK 预置低）+ 8×2（移位）= **21 次**。
26.6 MHz 下一次 16 位约 0.6 µs，加软件开销约 **20–30 µs/字节**。

结论：**读回是给状态轮询和型号探测用的，不是给连续数据流用的。**
SID 没有可读寄存器（`$19/$1A` 电位器、`$1B` 我们都不用），所以 SID 场景下 165 基本闲着，
它存在的意义是让同一块适配器能服务 YM 系芯片（那些芯片有状态寄存器、有 FIFO 标志、有 IRQ）。

### 2.4 协议层怎么用它（`YMU762/mamachdep.c`）

```c
UINT8 machdep_ReadStatusFlagReg(void) { data = Driver_Ymu762Read(0); ... }  // 状态寄存器
UINT8 machdep_ReadDataReg(void)       { data = Driver_Ymu762Read(1); ... }  // 数据寄存器
```

往上追，读回被三处用到：

| 用途 | 位置 |
|---|---|
| FIFO 空/有效数据轮询 | `machdep_CheckStatus` / `machdep_WaitValidData`（`mamachdep.c:230,263`） |
| 读芯片内部 RAM（每字节 = 一次地址包 + 一次读回） | `MaDevDrv_GetDirectRamData`（`madevdrv.c:464-512`） |
| 中断处理里读中断标志寄存器 | `MaDevDrv_IntHandler`（`madevdrv.c:291`） |

**中断路径**（这是第二路反向信号的完整链条，五段都在源码里）：

```
① 使能    MaDevDrv_StartSequencer  → MaDevDrv_ControlInterrupt(0, 0x7F)   madevdrv.c:1623
          （0x7F = bit0~bit6 全开，含 bit7 FIFO；StartSequencer 调用时
            先把 mask_interrupt 存起来置 0x00，发完包再恢复）
② 触发    YMU762 /IRQ ──► GPIO_INTR_NEGEDGE ──► GPIO_EXTI_Callback        ymu762_driver.c:105-110
          ISR 里只有一句：gpin = 1
③ 消费    主循环 while(1) { if (gpin) { gpin = 0; MaDevDrv_IntHandler(); } }  ymu762_driver.c:350-361
④ 读标志  MaDevDrv_IntHandler → machdep_ReadDataReg() = Driver_Ymu762Read(1)  madevdrv.c:291
          → 走 165 的 21 次 SPI，读回中断标志字节
⑤ 重屏蔽  按 ma_int_priority[8] = {0,1,6,7,2,3,5,4} 顺序派发 8 个处理函数，
          末尾 mask_interrupt = 0x80 写回状态寄存器              madevdrv.c:293-322
```

**所以 IRQ 是"真的在用"，而且和 165 是同一套机制的两半**：IRQ 只是"有事了"，
读回才拿到"是什么事"。**没有 165 的 IRQ 通道在 SPFM 上毫无意义**——拿不到中断标志字节。

ISR 里绝对不做读回（要 21 次 SPI），只置 `gpin`。**这一条对我们直接适用**：
IRQ 过栅之后 ISR 也只置标志，读回交给 Core 1 的总线任务。

### 2.5 同一根脚的两个身份

`PIN_CLK_FM`（GPIO5）在**标准 MegaGRRL 板**上是时钟输出（`clk.c:227` 的
`gpio_matrix_out(PIN_CLK_FM, I2S0O_BCK_OUT_IDX, ...)`），
在 **MA-3 MegaMod 的 YMU762 载板**上被 `SetClk_GPIO()` 改成 **IRQ 输入**
（`ymu762_driver.c:121-145`，`GPIO_INTR_NEGEDGE`）。

原因只有一个例外：YMU762 自带 12.288 MHz 晶振（BOM `X1 = OSC-SMD_4P`），
这颗芯片不需要 MCU 给时钟，脚就空出来了。

**注意不要把它读成"YM 系都不给时钟"** —— 恰恰相反，其它 YM（OPN 的 8 MHz、
OPL 的 3.58 MHz…）都是 MCU 出，正因为频率又怪又多，MCU 现算现给比在板上焊一堆晶振省事。
YMU762 这颗是**唯一因为晶振焊在模块上而例外**的。

对 SID 来说这根脚只能是 **MCLK 输出**，没有第二种可能。所以：
**这根脚的方向取决于这一颗芯片要不要外部时钟，不是取决于板子。** 换芯片时单独确认。

---

## 3. 16 位怎么分（不碰总线规格）

SPFM 总线规格固定，一位都不能加。所以 595 的输出就是总线本身：

| 位 | 信号 | 说明 |
|---|---|---|
| 0–7 | D0–D7 | 数据 |
| 8 | WR# | 写选通 |
| 9 | RD# | 读选通（同时是 165 的 /LD） |
| 10 | A0 | 地址相 / 数据相（**复用位，不是地址位**） |
| 11 | CSn | 片选 |
| 12 | IC | SID 复位（低有效） |
| 13–15 | 预留 | 多槽片选、或 YM 系需要的额外控制位 |

**注意 A0 仍然是"相位位"，不是 A0–A4 五根地址线。** 上一版把它写成分立地址线是错的：
那等于改总线规格。SID 的 5 位地址仍然靠"地址相锁进 374 + 数据相写数据"这个两相机制给，
374 因此必须保留。

---

## 4. 时序

现在固件里一次写是 `spfm_bus.pio:124` 的 `sid_pio_write_reg()`：
3 个地址字 + hold(12) 个数据字 + 2 收尾 + 1 idle = 17 个字，每字一个 PHI2 周期 = **17 µs**。

改成 595 之后，**每个 16 位 SPI 传输 = 总线上的一个状态**，所以要逐状态对上现在 PIO 的
17 个字：地址相 3 态 + 数据建立 1 态 + `hold` 个 /WR 低态 + 释放 1 态 + idle 1 态
= **6 + hold = 18 次**（hold=12 时）。25 MHz 下每次约 0.64 µs，加软件开销约 **12–13 µs**。

**和现在的 17 µs 基本持平，不是快几倍。** 详细序列见
[接线表_SPI隔离_ISO7762_595_165.md](../接线/B_595_165隔离/接线表_SPI隔离_ISO7762_595_165.md) §4.3。

### 4.1 但"12 个 PHI2 周期的窗口"要重新实现

现在这个窗口是 PIO 里靠 `wait 0` / `wait 1` 卡着 PHI2 做出来的
（`spfm_bus.pio:24-48`）。换成 595 之后，PIO 没有了，WR 的宽度就变成"两次 SPI 之间的时间"。

好消息是这条路已经验证过：`写入时序调试记录.md` §9 的实测结论是
**6581 在这里就是异步写器件**，`/CS` 与 `R/W` 同时为低就锁存，不需要跨 PHI2 的人工窗口。
所以 595 打出的 WR 脉冲能用。

坏消息是抖动性质变了：从"整数个 PHI2 周期"变成"软件定时"。
digi 鼓（591227 次 `$D418` 写，中位间隔 181 µs，声音本身就是那些间隔）对此敏感。
**这一项必须实测**，不能推断。若抖动毁掉鼓，补一颗 74AHC74 用 PHI2 给 LOAD 做闸门即可。

---

## 5. 这条路真正买到的东西

| 项 | 现在 | 595 化之后 |
|---|---|---|
| 占 MCU 的 GPIO | 11（总线）+ CS + DIR + PHI2 + IC ≈ **14** | **4**（SCK/MOSI/LOAD/MISO）+ 2（MCLK 出、IRQ 入） |
| 换 MCU 要重接的线 | 十几根并口线 | **4 根 SPI + 2 根（MCLK/IRQ）** |
| 374/02/32 | 保留 | **保留**（接口标准化的关键，不动） |
| 芯片侧总线规格 | SPFM 固定规格 | **不变** |
| 单次写 | 17 个字 ≈17 µs | 18 次 SPI ≈12–13 µs |
| 降噪 | — | 隔离栅切断 PC 地与 SID 地 |

**降噪本身和"隔离 USB"是等价的**，断的都是那一条地环路。
595 化额外买的是 **IO 从 14 根降到 4 根 + 2 根**，以及**同一块适配器能服务所有 SPFM 芯片**。

对 NuttX 平台化来说，这 4 根 SPI 才是重点：以后接新 MCU、接带屏带 SD 带 USB 主机的板子，
剩下的 IO 够不够用就不再是问题。

### 5.1 MCLK 为什么不能省

这一条决定 595 方案的**最小引脚集**。

**MCU 给主时钟是通例，SID 是其中最硬的。** SID 6581/8580 内部没有振荡器，
PHI2 是它唯一的主时钟（我们板上是 PIO 的 `phi2_gen` 出 GPIO14），
寄存器采样、包络、滤波器全是 PHI2 的整数分频。**没有 PHI2 芯片完全不工作，
而且它必须和上位机的时间轴同步 —— 时钟不在 MCU 手里，同步就无从谈起。**

YM 系也是 MCU 出（`clk.c:227` 的 I2S 输出），因为频率又怪又多，现算现给比焊晶振省事。
唯一的例外是这块载板上的 YMU762，晶振焊在模块上。

所以：

- **不能改成隔离侧自造晶振。** 1.000 MHz 有源晶振让 PAL 曲目偏高 26 音分；
  0.985248 MHz 没有现成晶振；两条都会丢掉 `CMD_PHI2` 切 PAL/NTSC 的能力。
- **MCLK 从 MCU 过栅。** 50% 占空比方波，隔离器最擅长的信号。

**这就是前向必须 4 路、ISO7762 是下限的原因。** 想省成 3 路只剩自造时钟一条路，
代价是丢频率控制和音准——不划算。

---

## 6. 已定 vs 待定

**已定（本轮确认）：**

- **IRQ 是真在用的。** YMU762 的五段链条完整：`StartSequencer` 里
  `ControlInterrupt(0, 0x7F)` 全局使能 → GPIO 下降沿中断 → ISR 只置 `gpin` →
  主循环调 `MaDevDrv_IntHandler()` → 读 165 拿中断标志字节 → 末尾重屏蔽 `0x80`。
  所以 QH 和 IRQ 是同一套机制的两半，**缺一个另一个就没意义**。
- **MCLK 由 MCU 出、必须过栅，前向 4 路。** 这不只是 SID 的个例：
  给主时钟是通例，YM 系那些怪频率也全靠 MCU 现算现给（`clk.c`），
  省掉板上晶振和分频链。SID 更硬——内部无振荡器，而且必须和上位机时间轴同步。
  隔离侧自造时钟会同时丢掉频率控制和音准（PAL 1.000 MHz 偏高 26 音分）。
  ⇒ **ISO7762 是下限，不是"刚好够"。**

**待定：**

1. **165 采哪一侧的数据线。** MegaGRRL 的 165 并行输入接的是芯片侧（`RD0–RD7`，
   164245 的 1A 侧），不是 595 侧。我们会沿用它吗？如果 SID 侧永远不用读，
   165 甚至可以第一批不装，只留焊盘（但那样 IRQ 通道也一起空着）。
2. **IRQ 在多槽下怎么汇。** 一片 SID 没有 IRQ；一旦上多片 SID 或 YM 系，
   IRQ 是每片一根进隔离器，还是板上先或起来再进一路。影响 595 的位分配
   （第 13–15 位预留）和板上走线。
3. **LOAD 闸门要不要现在就加。** 如果 digi 实测对抖动不敏感，就省一颗 74AHC74。
4. **隔离侧 595 的供电。** 你现在的 IB0505S 后面有没有 LDO？
   HCT 的输入阈值不受影响（2.0 V），但 SID 的 Vcc 会跟着 IB0505S 的纹波抖。

---

## 附：文件坐标

**MegaGRRL（`E:\working\vscode-projects\Reference_Project\ymu762\MA-3-MegaMod-main`）**

```
megagrrl_ymu762 code/firmware/main/
  driver.c:37,47           Driver_SrBuf[2]（两种板型的字节序）
  driver.c:70-83           VSPI 直驱 595：26.6 MHz / mode 0 / STCP 当片选
  driver.c:159             Driver_Output() → disp_spi_transfer_data(2 字节)
  driver.c:218             txn.length = 16（位）
  driver.c:244-280         Driver_ModDetect：用 165 回读识别载板型号
  ymu762_driver.c:28-46    SR_BIT_* 位定义
  ymu762_driver.c:49-58    165/245/164245 全部由 595 输出位驱动 ← 读回机制的核心
  ymu762_driver.c:105-110  IRQ ISR 只置 gpin（GPIO_INTR_NEGEDGE）
  ymu762_driver.c:121-145  SetClk_GPIO：把 PIN_CLK_FM 从时钟输出改成 IRQ 输入
  ymu762_driver.c:148-172  写：三次 Driver_Output
  ymu762_driver.c:168-207  读：21 次 Driver_Output
  ymu762_driver.c:350-361  主循环 while(1) 消费 gpin

  clk.c:9                  Clk_GPIOs = {PIN_CLK_FM, PIN_CLK_PSG} ← 标准板上是时钟输出
  clk.c:227,231            gpio_matrix_out 到 I2S BCLK / LEDC，任意频率
  player.c:390-456         Clk_Set(CLK_FM, ...) 按曲目改频率

  YMU762/mamachdep.c:125-216   寄存器读写四件套（写状态/读状态/写数据/读数据）
  YMU762/mamachdep.c:230-287   CheckStatus / WaitValidData（轮询）
  YMU762/madevdrv.c:279-320    MaDevDrv_IntHandler（读中断标志寄存器、按优先级派发）
  YMU762/madevdrv.c:1600-1660  StartSequencer：ControlInterrupt(0,0x7F) 全局使能
  YMU762/madevdrv.c:464-512    内部 RAM 读（每字节一次地址包 + 一次读回）
  YMU762/madefs.h:55-74        MA_INTERRUPT_FLAG_REG / MA_VALID_RX / MA_INT_SETTING 等

esp-idf-patches/spi_master.c.patch    disp_spi_transfer_data：直写 hw->data_buf

MA-3 MegaMod 0.13/BOM_..._2022-12-18.csv
  U3 XL74HC165 | U4 74ALVC164245DGGRG4 | U6 74HC245C   ← 载板只有这三颗
  X1 12.288MHz OSC-SMD_4P                              ← YMU762 自带晶振，所以 MCU 不必给时钟
```

**本仓库现状**

```
rp2350/src/spfm_bus.pio:24-48    为什么每个字都卡 PHI2
rp2350/src/spfm_bus.pio:124-146  sid_pio_write_reg：17 个字 = 17 µs
rp2350/src/sid_hw.c:44           SID_HOLD_CYCLES_DEFAULT 12
docs/写入时序调试记录.md §9       6581 实测为异步写器件
docs/接线表_SID侧_LE加片选.md     374/02/32 的现行接法（SPI 化后不变）
```
