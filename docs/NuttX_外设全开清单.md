# NuttX 一次开全：所有能直接控制硬件的接口

日期：2026-12-01
固件：`nuttx-build/nuttx-usbnsh-all.uf2`
大小 **640,512 B**，md5 **`9bda20a6dac66afef371fa1ee440a4e8`**
配置：`nuttx-build/nuttx-usbnsh-all.config`
text 319,740 + data 272 + bss 15,536；镜像末端 `0x1004e448`，
分区起点 `0x10080000`，余量 200 KB。

> **这一版是全量底层：所有 rp23xx 外设驱动 + 字符设备 + nsh 工具一次开完。**
> 之后加功能只 `put` 一个 ELF，不再碰固件。

---

## 0. 设备节点实测清单（`nsh> ls /dev`，共 53 项）

```
adc0            ADC，温度通道 + 4 个外部通道
console         系统控制台
gpio0..gpio29   27 个（跳过 23/24/29 系统脚）
i2c0            I2C0（SDA=20 / SCL=17）
leds0           4 颗 WS2812（GPIO16）
log             syslog 字符设备（RAMLOG）
mmcsd0          SD 卡（SPI1，SPISD）
pwm0..pwm7      8 个 PWM slice（RP2350A 只有 8 个）
random          TRNG
rpflash         QSPI flash MTD（xipfs 的底层）
spi0, spi1      两个 SPI 主控，字符设备
timer0, timer1  两个 64 位自由运行定时器
ttyACM0         USB CDC 控制台
watchdog0       硬件看门狗
```

---

## 1. 每个外设的开关与引脚

| 外设 | Kconfig | 引脚 | 说明 |
|---|---|---|---|
| **GPIO** | `DEV_GPIO` + `GPIO_PROCFS` | 全部 27 条 | 注册时不碰 pad，第一次 write 才配 |
| **I2C0** | `RP23XX_I2C0` + `RP23XX_I2C_DRIVER` | SDA 20 / SCL 17 | 屏、传感器 |
| **SPI0** | `RP23XX_SPI0` + `RP23XX_SPI_DRIVER` | 0/1/2/3 | ⚠️ 这组脚与 ADC 冲突，见 §3 |
| **SPI1** | `RP23XX_SPI1` + `RP23XX_SPI_DRIVER` | RX 28 / CS 25 / SCK 26 / TX 27 | 推荐用这个 |
| **I2S** | **关** | — | 见 §4，上游驱动缺依赖 |
| **PWM0-7** | `RP23XX_PWM0..7` | `-1`（不占脚） | 只注册 `/dev/pwmN` |
| **ADC** | `ANALOG` + `ADC` + `RP23XX_ADC` | 温度通道 | 外部通道 0-3 与 SPI1 冲突，只开温度 |
| **TRNG** | `RP23XX_RNG` | — | `/dev/random` |
| **RTC** | `RP23XX_RTC` | — | POWMAN 常开定时器 |
| **TIMER0/1** | `RP23XX_TIMER` + `TIMER0/1` | — | 1 µs 分辨率单次/周期定时 |
| **SD 卡** | `MMCSD` + `MMCSD_SPI` + `RP23XX_SPISD` | 走 SPI1 | 无卡时 `mmcsd0` 打开失败，不影响别的 |
| **UART0** | `RP23XX_UART0` | TX 12 / RX 13 | 默认 0/1 与 SPI0 冲突，挪开 |
| **UART1** | `RP23XX_UART1` | TX 4 / RX 5 | |
| **DMA** | `DMA` + `RP23XX_DMAC` | — | SPI/I2S/WS2812 用它 |
| **管道** | `PIPES` + `FS_TMPFS` | — | FIFO + 内存盘 |
| **日志** | `RAMLOG` + `SYSLOG_CHARDEV` | — | `/dev/log`，`dmesg` 读 |
| **WS2812** | `RP23XX_BOARD_HAS_WS2812` | 16（4 颗） | 打开 `/dev/leds0` 时才装 PIO 程序 |
| **ELF 热加载** | `ELF` + `LIBC_ELF_SYSTEM_SYMTAB` | — | 栈 4096（默认 2048 太小） |
| **nsh 工具** | `SYSTEM_I2CTOOL` / `SYSTEM_SPITOOL` / `SYSTEM_CPULOAD` | — | `i2c` / `spi` / `cpuload` |

### 1.1 引脚冲突处理

板子上一共 30 个 GPIO，外设的合法脚表是固定的，必然重叠。处理原则：
**能挪就挪到空闲脚，不能挪就把输出设成 `-1`（驱动照注册，节点照存在，只是不驱脚）。**

| 冲突 | 处理 |
|---|---|
| UART0 默认 TX0/RX1 vs SPI0 RX0/CS1 | UART0 挪到 **12/13** |
| ADC 通道 0-3 = GPIO26/27/28/29 vs SPI1 的 28/26/27 | 只开 **温度通道**，外部通道全关 |
| PWM0 默认 A=0、PWM3 默认 A=6 | 12 个 slice 的输出脚全设 **-1** |
| I2C1 默认 6/7 vs SPI1 | I2C1 不开（一板一套 I2C0 够用） |
| SPI0 的脚 0-3 与 UART0/PWM 等重叠 | SPI0 保留但**接线时用 SPI1** |

---

## 2. 实测过的用法

```powershell
# 设备清单
nsh> ls /dev

# I2C：探屏、读写寄存器
nsh> i2c bus
nsh> i2c dev 0x3c 0x3c
nsh> i2c get 0x3c 0x00 1

# SPI
nsh> spi bus
nsh> spi exch -b 1 "9f 00 00 00"

# FIFO + 重定向（这是 NSH 输出镜像的地基）
nsh> mkfifo /dev/scr
nsh> cat /dev/scr &
nsh> ls / > /dev/scr          # 屏上/串口立刻出现内容

# 内存盘
nsh> mount -t tmpfs /tmp
nsh> ls /tmp
```

⚠️ **`mkfifo` 必须建在 `/dev/` 下，不能建在 tmpfs 或 xipfs 里。**
`nx_mkfifo()` 走的是 `register_pipedriver()`（`drivers/pipes/fifo.c:110`），
它只往 `/dev` 命名空间注册，所以 `mkfifo /tmp/scr` 报 `EPERM`。

---

## 3. 已知限制（都是上游的，不是我漏开）

### 3.1 `cat /dev/adc0` 会刷屏不停

ADC 字符设备是**流式**的：`read()` 一直返回采样值，没有"读一次就结束"。
用 `cat` 会灌满串口。要看单次值得写 app，或者 `cat /dev/adc0 &` 之后 `kill`。

### 3.2 I2S 没开

上游 `rp23xx_i2s.c` 硬性要求 `CONFIG_SCHED_WORKQUEUE` **和** `CONFIG_AUDIO`，
而板级 `rp23xx_i2sdev.c` 里调用的 `audio_i2s_initialize()` 在
`CONFIG_AUDIO_I2S` 下才编，开了 AUDIO 又缺 `<nuttx/audio/audio_i2s.h>` 的
链接单元 —— 打开后**链接失败**（`undefined reference to audio_i2s_initialize`）。

而且 RP2350 **没有 I2S 外设**，`rp23xx_i2s.c` 是拿 PIO 模拟的。
要用 I2S 时用 PIO 自己写更省事。

### 3.3 `SYSTEM_SYSLOGD` 没生效

`/dev/log` 已经有了（`RAMLOG` + `SYSLOG_CHARDEV`），但 `syslogd` 这个
nsh 命令没注册成功。`dmesg` 直接读 `/dev/log` 也不行（`open failed: 13`）。
现在读日志只能 `cat /dev/log`。

### 3.4 `mmcsd0` 存在但没有卡

`board_spisd_initialize()` 注册了节点，但 SPI1 上没插卡，`open` 会失败。
插上卡之后直接 `mount -t vfat /dev/mmcsd0 /mnt/sd` 就行。

---

## 4. 两个新写的板级文件

### 4.1 `rp23xx_gpio_dev.c`

上游 rp23xx **没有 GPIO 字符设备下半部**，只有 arch 层的
`rp23xx_gpio_put/get/setdir` 原语。这个文件把 27 条线注册成 `/dev/gpioN`。

**注册不碰任何 pad** —— FUNCSEL / 方向 / 上下拉只在第一次 write 或改 pintype
时才配置。所以覆盖全部引脚也不会抢走 I2C、SPI、WS2812 或 PIO 占着的线。

板级 `src/rp23xx_gpio.c` 已经先注册了 25/6/14，所以循环必须容忍 `-EEXIST`
（第一版写的是 `return ret`，结果只注册了 9 个引脚）。

### 4.2 `rp23xx_spicallback.c`

`CONFIG_SPI_CALLBACK` 被 `MMCSD_SPI` 自动选中，而 `rp23xx_spi.c` 把这个 op
指向 `rp23xx_spi0register` / `rp23xx_spi1register` —— **上游从来没提供这两个
函数**，所以 SPI + SPI 卡一起开会链接失败。

这个板子没接卡检测脚，所以实现就是"接受注册、永不触发"。返回 `-ENOSYS`
反而更糟：mmcsd 会当成探测失败，卡永远挂不上。

---

## 5. 关灯补丁

`nuttx-build/nuttx-patch/boards/arm/rp23xx/ledoff_patch.py`：
- `board.h` 的 `LED_STACKCREATED` 从 `1` 改 `0`
  （`arm_createstack.c:198` **每建一个任务**都调 `board_autoled_on`）
- `rp23xx_boardinitialize.c` 的早初始化 `put(true)` 改 `put(false)`

详见 [`NuttX_板载灯与WS2812关闭.md`](NuttX_板载灯与WS2812关闭.md)。

---

## 6. 大小与开销

| 项 | 值 |
|---|---|
| uf2 | 640,512 B |
| text + data + bss | 319,740 + 272 + 15,536 |
| FLASH 占用 | 320,012 B / 512 KB（62%） |
| RAM（Umem） | 460,352 B 总、空闲约 430,000 B |
| 新增内核线程 | `hpwork` / `lpwork`（AUDIO 关了就没有 I2S 的） |

---

## 7. 相关文档

- [`NuttX_热加载应用开发指南.md`](NuttX_热加载应用开发指南.md) —— 写 app 的流程
- [`NuttX_底层一次性基线.md`](NuttX_底层一次性基线.md) —— v1.4 的基线（本文件是它的超集）
- [`NuttX_板载灯与WS2812关闭.md`](NuttX_板载灯与WS2812关闭.md) —— SIO 寄存器坑
- [`NuttX_上板操作手册.md`](NuttX_上板操作手册.md) —— COM7 + DTR/RTS、烧录
