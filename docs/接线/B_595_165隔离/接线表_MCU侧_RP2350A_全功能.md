# 接线表 · MCU 侧（RP2350A，全功能版）

> 2026-12-12。配套 [接线表_SPI隔离_ISO7762_595_165.md](接线表_SPI隔离_ISO7762_595_165.md)。
> **本表只写 MCU 侧**：MCU 到各外设、隔离器、固定脚。总线侧（595/165/SID）见上表。

---

## 0. GPIO 总表（照此布线）

| GPIO | 功能 | 网络 | 方向 | 备注 |
|---|---|---|---|---|
| 0 | SPI0 RX | `MISO` | 入 | ← 165 `QH`（经 ISO7762 通道 E） |
| 1 | SPI0 CSn | `LOAD` | 出 | → ISO7762 通道 C → `SHSTO` |
| 2 | SPI0 SCK | `SCK` | 出 | → 通道 A → `SHCLK` |
| 3 | SPI0 TX | `MOSI` | 出 | → 通道 B → `SHDATA` |
| 4 | EC11 | `ENC_A` | 入 | 上拉，双边沿中断 |
| 5 | EC11 | `ENC_B` | 入 | 上拉，双边沿中断 |
| 6 | EC11 | `ENC_SW` | 入 | 上拉，按下为低 |
| 7 | 预留 | — | — | 见 §7 |
| 8 | I2C0 SDA | `LCD_SDA` | 双向 | 4.7 kΩ 上拉到 3V3 |
| 9 | I2C0 SCL | `LCD_SCL` | 出 | 4.7 kΩ 上拉到 3V3 |
| 10 | SPI1 SCK | `SD_SCK` | 出 | TF 卡 |
| 11 | SPI1 TX | `SD_MOSI` | 出 | TF 卡 |
| 12 | SPI1 RX | `SD_MISO` | 入 | TF 卡 |
| 13 | SPI1 CSn | `SD_CS` | 出 | TF 卡，上拉 10 kΩ |
| 14 | PIO | `MCLK` | 出 | PHI2，1.000 MHz；→ ISO7762 通道 D（**不过 595**） |
| 15 | GPIO 中断 | `IRQ` | 入 | ← ISO7762 通道 F，上拉，下降沿 |
| 16 | WS2812 | `LED_DATA` | 出 | **板载固定脚**，不改 |
| 17 | PIO I2S | `I2S_BCK` | 出 | → 第二片 ISO7762 |
| 18 | PIO I2S | `I2S_LRCK` | 出 | → 第二片 ISO7762 |
| 19 | PIO I2S | `I2S_DIN` | 出 | → 第二片 ISO7762 |
| 20–23 | 预留 | — | — | PIO USB 主机（见 §7） |
| 24 | 预留 | — | — | — |
| 25 | 心跳灯 | `LED_HB` | 出 | **板载固定脚**，高亮，串 1 kΩ |
| 26–29 | 预留 | — | — | — |

所有 SPI/I2C 都在 RP2350 的**标准 AF 脚位**上，没有为了省脚去挤复用：

| 外设 | 用到的脚 | 是否标准 AF |
|---|---|---|
| SPI0 | 0/1/2/3 | 是（RX/CSn/SCK/TX） |
| SPI1 | 10/11/12/13 | 是（SCK/TX/RX/CSn） |
| I2C0 | 8/9 | 是（SDA/SCL） |

---

## 1. 总线适配器接口（过第一片 ISO7762）

| MCU | ISO7762 侧1 | 侧2 | 去向 |
|---|---|---|---|
| GPIO2 `SCK` | pin2 INA | pin15 OUTA | `SHCLK` → 三片 595 pin11 |
| GPIO3 `MOSI` | pin3 INB | pin14 OUTB | `SHDATA` → U1 pin14 |
| GPIO1 `LOAD` | pin4 INC | pin13 OUTC | `SHSTO` → 三片 595 pin12 |
| GPIO14 `MCLK` | pin5 IND | pin12 OUTD | 总线 MCLK |
| GPIO0 `MISO` | pin6 OUTE ← | pin11 INE | ← 165 `QH` |
| GPIO15 `IRQ` | pin7 OUTF ← | pin10 INF | ← 总线 IRQ |

- SPI0 跑 **25.000 MHz**（`clk_peri` 150 MHz ÷ 6），mode 0，MSB first，每帧 3 字节。
- `LOAD` 用硬件 CSn：事务结束自动给 `SHSTO` 一个上升沿。
- 6 根线跨隔离栅，换 MCU 只改这 6 根。

---

## 2. EC11 旋转编码器

| 编码器 | MCU | 处理 |
|---|---|---|
| A | GPIO4 | 上拉，A/B 双边沿中断，软件四倍频 |
| B | GPIO5 | 同上 |
| SW | GPIO6 | 上拉，按下为低；软件消抖 5 ms |
| 公共端 | GND | — |

- 编码器是机械触点，**必须用内部或外部上拉**，否则悬空乱跳。
- A/B 建议加 100 nF 到地（可选，硬件消抖），软件仍要消抖。
- 中断里只做计数，不进队列。

---

## 3. I2C 屏幕

| 屏幕 | MCU | 说明 |
|---|---|---|
| SDA | GPIO8 | 4.7 kΩ 上拉到 3V3 |
| SCL | GPIO9 | 4.7 kΩ 上拉到 3V3 |
| VCC / GND | 3V3 / GND | 100 nF + 10 µF 就近 |

- 走硬件 I2C0，400 kHz（屏幕 SH1107/SSD1306 都够）。
- **上拉电阻只装一处**：模块自带就不再装，避免并联成 2.35 kΩ。

---

## 4. TF 卡（SPI 模式）

| TF 卡座 | MCU | 说明 |
|---|---|---|
| SCK | GPIO10 | — |
| MOSI | GPIO11 | 卡座侧串 33 Ω（可选，抑制振铃） |
| MISO | GPIO12 | 卡座侧上拉 10 kΩ 到 3V3 |
| CS | GPIO13 | 上拉 10 kΩ |
| VDD | 3V3 | 100 nF + 10 µF |
| GND | GND | 卡座的金属壳也接地 |

- 走硬件 SPI1，初始化 400 kHz，工作 25 MHz。
- TF 卡是 3.3 V 器件，**不能接 5 V**。
- 卡座插拔检测脚（CD）不接。

---

## 5. I2S 音频（第二片 ISO7762，不上总线）

| MCU | 第二片 ISO7762 | 侧2 去向 |
|---|---|---|
| GPIO17 `I2S_BCK` | INA | DAC `BCK` |
| GPIO18 `I2S_LRCK` | INB | DAC `LRCK` |
| GPIO19 `I2S_DIN` | INC | DAC `DIN` |
| 预留 | IND | 可选：`DAC_MUTE` |
| — | OUTE / OUTF | 预留：DAC 状态回读 |

- I2S 由 **PIO + DMA** 产生，不占 CPU；BCK = 采样率 × 32 × 2（44.1 kHz 时 2.8224 MHz）。
- 侧2 供电按音频域决定：与 SID 模拟输出同地，建议 `+5V_ISO` 经 3.3 V LDO。
- DAC 模拟输出**交流耦合**后与 SID 输出混音，不共直流。
- 隔离器只做数字信号，模拟侧的地和 MCU 地完全分开。

> 这条路和 SPFM 总线**没有任何电气连接**，只共用 MCU 的 3.3 V 与 SPI/PIO 资源。

---

## 6. 固定脚（板上已定，不改）

| 功能 | MCU | 说明 |
|---|---|---|
| WS2812 | GPIO16 | 板上实测脚位（不是 22）；3.3 V 数据直驱，现状已工作 |
| 心跳灯 | GPIO25 | 高电平点亮，串 1 kΩ 限流 |
| BOOTSEL | QSPI_CSn | 芯片内部，无 GPIO |

> GPIO22 是空脚（无外设），GPIO16/25 是板上固定，别在原理图里改成别的。

---

## 7. 预留：PIO USB 主机

| 信号 | 建议脚 | 说明 |
|---|---|---|
| USB D+ | GPIO20 | 需 1.5 kΩ 下拉（主机侧） |
| USB D− | GPIO21 | 需 1.5 kΩ 下拉 |
| VBUS 控制 | GPIO22 | 驱动 PMOS 或负载开关 |
| VBUS 检测 | GPIO23 | 分压后输入 |

- 用 PIO 实现 USB 1.1 全速主机（Pico 有成熟实现），占 1–2 个 SM。
- **不要现在就定死**：先留焊盘和丝印，等功能确定后再画。
- 主机模式需要给外设供电，注意 VBUS 电流预算。

---

## 8. 电源与去耦

| 网络 | 来源 | 去向 |
|---|---|---|
| 3V3 | 板载 LDO | MCU、I2C 屏、TF 卡、编码器上拉、WS2812 数据 |
| 5V | USB 或外部 | WS2812 `VDD`、第一片 ISO7762 侧2（经 IB0505S） |
| +5V_ISO | IB0505S | 595/165、第二片 ISO7762 侧2、音频 DAC |
| GND / GND_ISO | 两地平面分开 | 只在隔离器处"隔开"，不共地 |

去耦：每颗 IC 一颗 100 nF；MCU 的每个电源脚一颗 100 nF；TF 卡与 WS2812 各加 10 µF。

---

## 9. 资源与冲突检查

| 资源 | 占用 | 余量 |
|---|---|---|
| SPI0 | 总线适配器，25 MHz | 独占 |
| SPI1 | TF 卡 | 独占 |
| I2C0 | 屏 | 独占 |
| PIO SM | MCLK 1 个、I2S 1 个、（EC11 可 0 个）、USB 主机 1–2 个 | RP2350 共 12 个 SM，够 |
| DMA | I2S 2 通道、SD 1 通道 | 够 |
| 中断 | `IRQ`（总线）、EC11 A/B/SW | — |

**没有引脚冲突**：SPI0/SPI1/I2C0 全在各自的标准 AF 脚上，PIO 的三组信号
（MCLK、I2S、USB）分在不同的 GPIO 段，互不重叠。

---

## 10. 网络标签总表

| 网络 | 产生方 | 接收方 |
|---|---|---|
| `SCK` | GPIO2 | ISO7762 #1 pin2 |
| `MOSI` | GPIO3 | ISO7762 #1 pin3 |
| `LOAD` | GPIO1 | ISO7762 #1 pin4 |
| `MCLK` | GPIO14 (PIO) | ISO7762 #1 pin5 |
| `MISO` | ISO7762 #1 pin6 | GPIO0 |
| `IRQ` | ISO7762 #1 pin7 | GPIO15 |
| `ENC_A` / `ENC_B` / `ENC_SW` | EC11 | GPIO4 / 5 / 6 |
| `LCD_SDA` / `LCD_SCL` | 屏 | GPIO8 / 9 |
| `SD_SCK` / `SD_MOSI` / `SD_MISO` / `SD_CS` | TF 卡 | GPIO10 / 11 / 12 / 13 |
| `I2S_BCK` / `I2S_LRCK` / `I2S_DIN` | GPIO17 / 18 / 19 | ISO7762 #2 |
| `LED_DATA` | GPIO16 | WS2812 |
| `LED_HB` | GPIO25 | 心跳灯 |
