# NuttX 一次性底层基线：GPIO / I2C / WS2812 / ELF 全部对应用开放

日期：2026-12-01
固件：`nuttx-build/nuttx-usbnsh-all.uf2`
大小 **573,952 B**，md5 **`d02fa66379916553739a656f13abc033`**
配置：`nuttx-build/nuttx-usbnsh-all.config`（md5 `b5072a42a09ef54a553524848d51f7e5`）
内存：text 286,772 + data 272 + bss 15,104
（FLASH 上限 512 KB，分区起点 `0x10080000`；镜像末端 `0x10046034`，余量 232 KB）

> **这一版的意义：底层只烧这一次。** 之后点灯、刷屏、改 WS2812 颜色、
> 往 /dev 里加新的用法，全部走 `/dev/*` 或者热加载的 ELF app，不再动固件。

---

## 0. 这一版到底加了什么

| 能力 | 设备节点 | 用起来是这样的 | 上机验证 |
|---|---|---|---|
| 任意 GPIO 输出/输入 | `/dev/gpio0` … `/dev/gpio29`（27 个） | `gpio -o 1 /dev/gpio25` | ✅ |
| GPIO 状态一览 | `/proc/gpio` | `cat /proc/gpio` | ✅ 27 行 |
| I2C0（SDA=GPIO20 / SCL=GPIO17） | `/dev/i2c0` | ELF app 里 `open` + `I2CIOC_TRANSFER` | ✅ 屏 ACK |
| 4 颗 WS2812（GPIO16） | `/dev/leds0` | 写 16 字节（每颗 4 字节） | ✅ write=16 |
| ELF 热加载 app | 任意 `.elf` 文件 | `nsh> /mnt/xipfs/hello` | ✅ 7 个 app |
| 硬件看门狗 | `/dev/watchdog0` | 已有 | ✅ |
| assert/panic 自愈 | — | `CONFIG_BOARD_RESET_ON_ASSERT=1` | ✅ |
| 板载灯拉黑 | — | `LED_STACKCREATED` 改 0 | ✅ 跨任务不复亮 |

---

## 1. GPIO：这才是"灯能关掉"的根本

### 1.1 之前为什么关不掉

两层原因，都不是"没写对电平"：

1. **心跳灯是一个 `for(;;){ put; usleep; }` 的内核线程**，没有退出条件、
   没注册信号处理，`kill` 送进去的信号被直接忽略。
2. **即使关掉了电平，内核还会再点它** —— `arch/arm/src/common/arm_createstack.c:198`
   在**每创建一个任务**时调 `board_autoled_on(LED_STACKCREATED)`，而
   `raspberrypi-pico-2/include/board.h` 把它映射成 `1`（ON）。

第 2 条是根本，详见 [`NuttX_板载灯与WS2812关闭.md`](NuttX_板载灯与WS2812关闭.md)。

### 1.2 现在

上游 NuttX 的 rp23xx 只有 arch 层的 `rp23xx_gpio_put/get/setdir` 原语，
**没有 GPIO 的字符设备下半部**（`drivers/ioexpander/gpio.c` 是上半部，
下半部要板级自己写；`boards/arm/rp23xx/` 里一个都没有）。所以新增了
`boards/arm/rp23xx/common/src/rp23xx_gpio_dev.c`。

```c
int rp23xx_gpio_dev_initialize(void);   /* 把每条线注册成 /dev/gpioN */
```

**关键设计：注册不碰任何一个 pad。**

引脚的 `FUNCSEL`、方向、上下拉，只在**第一次 write** 或**改 pintype**时
才配置。所以覆盖全部 30 条线也不会抢走：

- I2C0 的 GPIO20 / GPIO17
- WS2812 的 GPIO16
- PIO 状态机占着的任何线

跳过 3 条系统脚：**23**（`PICO_SMPS_MODE_PIN`，上电采样决定稳压器模式）、
**24**（`PICO_VBUS_PIN`）、**29**（`PICO_VSYS_PIN` / ADC3）。30 - 3 = **27 个**。

另外板级 `src/rp23xx_gpio.c` 自己先注册了 25（输出）/ 6（输入）/ 14（中断），
所以我的循环必须容忍 `-EEXIST`：

```c
ret = gpio_pin_register(&g_rp23xx_gpio[i].gpio, i);
if (ret == -EEXIST)
  {
    continue;   /* 板级已经注册过，这条线是覆盖到的 */
  }
```

**第一版这里写的是 `return ret`，结果只有 9 个引脚注册成功**（撞到 gpio0 就
整个放弃了）。这是第二次烧录的原因。

### 1.3 用法

```
nsh> ls /dev                  # 27 个 gpioN + i2c0 + leds0 + watchdog0 ...
nsh> gpio -o 1 /dev/gpio25    # 板载 LED 亮
nsh> gpio -o 0 /dev/gpio25    # 灭
nsh> cat /proc/gpio           # 每条线的类型、当前值、中断计数
```

`gpio` 这个命令来自 `CONFIG_EXAMPLES_GPIO`（`apps/examples/gpio`），
走标准 `GPIOC_WRITE` ioctl，任何 app 都能用同一套接口：

```c
int fd = open("/dev/gpio25", O_RDWR);
bool v = true;
ioctl(fd, GPIOC_WRITE, (unsigned long)&v);
```

### 1.4 ⚠️ `gpio` 命令的 "Verify: Value=N" 不可信

它写完用 `rp23xx_gpio_get()` 读回，读的是 `SIO_GPIO_IN`（**焊盘电平**），
不是输出锁存器。`SIO_GPIO_OE` 的对应位是 0 时引脚悬空，读回和锁存器无关。

要判断"到底关掉没有"，只能看这两个寄存器 —— 用热加载的 `gpiodump`：

| 寄存器 | 偏移 | 含义 |
|---|---|---|
| `SIO_GPIO_OUT` | `0xd0000000 + 0x10` | 输出锁存器 |
| `SIO_GPIO_OE` | `+0x30` | 输出驱动使能 |
| `SIO_GPIO_OUT_SET` | `+0x18` | 写 1 **置位** |
| `SIO_GPIO_OUT_CLR` | `+0x20` | 写 1 **清零** |
| `SIO_GPIO_OE_SET` | `+0x38` | 写 1 使能 |
| `SIO_GPIO_OE_CLR` | `+0x40` | 写 1 关闭 |

**SET/CLR 不是相邻 +4**：`OUT 0x10` / `OUT_SET 0x18` / `OUT_CLR 0x20`，
中间跳过了 `HI_OUT`。我第一版按 +4 把 CLR 写成 `0x18`，
于是"关灯"其实**又置位了一次**。这个坑是 `gpiodump` 的寄存器快照当场抓出来的。

---

## 2. I2C0：屏幕的地基

```
CONFIG_I2C=y
CONFIG_I2C_DRIVER=y
CONFIG_RP23XX_I2C=y
CONFIG_RP23XX_I2C0=y
CONFIG_RP23XX_I2C_DRIVER=y
CONFIG_RP23XX_I2C0_SDA_GPIO=20
CONFIG_RP23XX_I2C0_SCL_GPIO=17
```

- 板级 Kconfig 写死的合法引脚表：SDA ∈ {0,4,8,12,16,20,24,28}、
  SCL ∈ {1,5,9,13,17,21,25,29}。**20 和 17 都在表内。**
- 驱动自己会 `rp23xx_gpio_set_pulls(sda, up)` + `set_function(I2C)`，
  不需要外部再配引脚。
- 设备节点：**`/dev/i2c0`**，走 `I2CIOC_TRANSFER` + `struct i2c_transfer_s`。

### 2.1 ⚠️ `struct i2c_msg_s.frequency` 必须填

```c
struct i2c_msg_s msg;
memset(&msg, 0, sizeof(msg));
msg.addr      = 0x3c;
msg.frequency = 400000;   /* ← 不填就是 0，驱动算出垃圾分频 */
```

`frequency = 0` 时 `rp23xx_i2c_setfrequency()` 拿到 0 去算 lcnt/hcnt，
短包（1 字节）居然还能成功，**长包直接 `TX_ABRT`，返回 `-ENODEV`**。

症状：`oled: page 0 failed: 19`（19 = ENODEV）。

**所以"探测 ACK 了"不能当作"I2C 配置正确"的证据** —— 1 字节探测在
`frequency=0` 下也会过。

---

## 3. WS2812：4 颗灯

```
CONFIG_DMA=y                       # 驱动用 DMA 推位流
CONFIG_WS2812=y
CONFIG_WS2812_NON_SPI_DRIVER=y     # 不用 SPI 模拟时序，走 PIO
CONFIG_WS2812_LED_COUNT=4
CONFIG_WS2812_FREQUENCY=800000
CONFIG_RP23XX_BOARD_HAS_WS2812=y
CONFIG_RP23XX_WS2812_GPIO_PIN=16
CONFIG_RP23XX_WS2812_PWR_GPIO=-1   # 这块板没有 WS2812 电源控制脚
```

- 驱动在 `arch/arm/src/rp23xx/rp23xx_ws2812.c`，**自己带 PIO 程序**
  （`ws2812_program_instructions`）。
- 时钟分频按 `BOARD_SYS_FREQ`（150 MHz）算：`divisor = 150e6<<8 / (9*800000)`。
- 设备节点：**`/dev/leds0`**。**每颗灯 4 字节**（`WS2812_RW_PIXEL_SIZE 4`，
  24 位值按 32 位打包，`WWRRGGBB` 会被驱动换成 `GGRRBBWW`），
  4 颗 = **16 字节，长度必须是 4 的倍数**，否则 `-EINVAL`。

### 3.1 关灯的写法

```
nsh> dd if=/dev/zero of=/dev/leds0 bs=16 count=1
```

16 个 0 字节 = 4 颗全黑。实测 `write` 返回 16、`errno 0`。

### 3.2 PIO 程序是"打开时才装"的

`my_open()` 里才调 `rp23xx_pio_add_program()`。所以开机后、第一次写灯之前，
GPIO16 的 `funcsel` 是 31（NULL，高阻），不是 `6`（PIO0）。
**不能假设 `/dev/leds0` 在开机时就已经接管了引脚。**

### 3.3 和裸机 v1.9 的差别

裸机用的是 pico-sdk 的 `ws2812.pio`（`rp2350/src/ws2812.pio`），
NuttX 用的是上游自带的另一份 PIO 程序。两份不同的代码，行为应当一致，
但**没有在这块板上做过"灯真的按颜色亮"的目视确认** ——
只确认了 `write()` 被驱动接受、返回 16。

---

## 4. ELF 热加载：这才是操作系统的价值

```
CONFIG_ELF=y
CONFIG_BINFMT_ELF_RELOCATABLE=y
CONFIG_LIBC_ELF_SYSTEM_SYMTAB=y
CONFIG_NSH_FILE_APPS=y
CONFIG_LIBC_ENVPATH=y
CONFIG_ELF_STACKSIZE=2048        # 见 4.3：默认太小
```

- `libs/libc/elf_sys_symtab.c` 由 `tools/mksymtab` 从三张 csv
  （`libc.csv` / `libm.csv` / `syscall.csv`）自动生成，共 **799 个符号**。
- 已确认导出：`open` `close` `read` `write` `ioctl` `usleep` `poll`
  `mmap` `_exit` `pthread_create` `task_create` `sigaction` `sched_yield`。
  **没有** arch/board 的内部函数 —— app 要用硬件就走 `/dev/*`，不直接碰寄存器。

### 4.1 用法

```
nsh> /mnt/xipfs/hello      # 直接跑，USB 不掉线
```

APP 跑在独立 task 里，`tud_task()` 继续被调用，所以 HID/CDC 都不会停。
**这一点比裸机 v1.9 的 `app_loader` 强**：那边 `CMD_APP_RUN` 是阻塞的，
APP 不返回 USB 就停摆，连个会刷新屏幕的 app 都跑不了。

### 4.2 写一个 app

在 `apps/` 下加一个目录，`Makefile` 里 `MODULE = m`，产物是 relocatable ELF。

本仓库的 app 源码放在 `nuttx-build/nuttx-patch/apps/<name>/`，
一键编译：

```bash
bash nuttx-build/tmp/mkapp.sh <name>
# 产物：nuttx-build/tmp/<name>.elf
```

上传：`.\build\rpfm_fs.exe put nuttx-build\tmp\<name>.elf /<name>`

### 4.3 ⚠️ 栈只有 2 KB（`CONFIG_ELF_STACKSIZE=2048`）

**不要在大局部变量上放帧缓冲。** OLED 的 2 KB 帧缓冲放栈上时，一进 `main`
就溢出，现象是敲完命令**什么都不打印**（不是报错，是任务直接死了）。

解法：缓冲改 `static`，或者在自己的 `Makefile` 里写 `STACKSIZE = 4096`。

---

## 5. 屏幕：SH1107 走 /dev/i2c0，做成 ELF app

源码 `nuttx-build/nuttx-patch/apps/oled/`（`oled_sh1107.c` + `oled_font.h`），
从 `wip/hotload-v1.11` 的裸机 `oled.c` 移植而来，**只换了传输层**：

| 裸机 | NuttX |
|---|---|
| `i2c_write_timeout_us(i2c, addr, buf, n, false, timeout)` | `ioctl(fd, I2CIOC_TRANSFER, &xfer)` |

其余（25 条初始化命令、页模式、列地址两条命令、一页 128 字节整段发、
字库、旋转）原样保留，因为每一条都是当年盯着全黑的屏试出来的。

### 5.1 必须照抄的四条

1. **`0x8D,0x14`（电荷泵）**：少了屏全黑且零错误反馈。
2. **列地址是两条命令**：`0x10|hi`、`0x00|lo`。SH1107 不是 SSD1306。
3. **一页必须一次发 128 字节**。第一版加了 `n > 64 return` 上限又在清屏时传
   128 ⇒ 整屏一个字节都没写过 ⇒ 上电 RAM 随机图案 = "一堆麻花"。
4. **`0xA8,0x7F`** 1/128 驱动、**`0xDA,0x12`** COM 引脚配置，改了会"只亮一半"或错行。

### 5.2 实测

```
nsh> /mnt/xipfs/oled
oled: 16 pages pushed to 0x3c
```

屏幕出画面，USB 不掉线，**不需要重新烧固件**。

---

## 6. 验证清单

```
nsh> uname -a                  # 时间戳应是 Dec  1 2026 之后
nsh> ls /dev                   # 27 个 gpioN + i2c0 + leds0 + watchdog0
nsh> cat /proc/gpio            # 27 行
nsh> gpio -o 1 /dev/gpio25     # 灯亮
nsh> gpio -o 0 /dev/gpio25     # 灯灭（但看 gpiodump 才准）
nsh> /mnt/xipfs/gpiodump       # SIO_OUT / SIO_OE 快照
nsh> /mnt/xipfs/ledoff         # 关灯 + WS2812 全黑
nsh> /mnt/xipfs/oled           # 屏幕出画面
nsh> /mnt/xipfs/gpiotest       # GPIO + WS2812 + I2C 三合一冒烟
nsh> ps                        # 不该有 heartbeat
```

---

## 7. 这一版的边界（说清楚，不夸大）

| 项 | 状态 |
|---|---|
| GPIO 字符设备 | 新增代码，**上机验证：27 条全注册、点灯关灯可用** |
| I2C0 | 用上游驱动，**上机验证：屏 ACK、16 页刷完** |
| WS2812 | 用上游驱动（另一份 PIO 程序），**写入被接受，未做颜色目视确认** |
| ELF 热加载 | 上游机制，799 符号，**7 个 app 全部跑通** |
| 屏幕 | **ELF app，已点亮**，改显示只需 put 一个文件 |
| 板载灯 | 永久熄灭（`LED_STACKCREATED=0` + 早初始化拉低） |
| **SID 播放** | **不在固件里** —— 这是 NuttX 线唯一的实质缺口，v1.9 才有 |

---

## 8. 相关文档

- [`NuttX_板载灯与WS2812关闭.md`](NuttX_板载灯与WS2812关闭.md) —— 灯为什么关不掉、SIO 寄存器坑
- [`NuttX_上板操作手册.md`](NuttX_上板操作手册.md) —— COM7 + DTR/RTS、烧录、判活、固件对照表
- [`NuttX_USBHID_RPFM_实测.md`](NuttX_USBHID_RPFM_实测.md) —— 自写 HID 设备类、延迟应答、看门狗
- [`NuttX_ELF热加载_实测.md`](NuttX_ELF热加载_实测.md) —— `exec()` 走内核符号表的经过
- [`平台化_Flash卷与热加载.md`](平台化_Flash卷与热加载.md) §0.0 —— 裸机热加载五次失败的真因
