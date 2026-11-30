# NuttX 一次性底层基线：GPIO / I2C / WS2812 / ELF 全部对应用开放

日期：2026-12-01
固件：`nuttx-build/nuttx-usbnsh-all.uf2`
大小 **573,952 B**，md5 **`7be8ed4c2e11c2f629334bcda1ba9a1d`**
配置：`nuttx-build/nuttx-usbnsh-all.config`
内存：text 286,500 + data 272 + bss 15,104 = 301,876 B
（FLASH 上限 512 KB，分区起点 `0x10080000`；镜像末端 `0x10046034`，余量充足）

> **这一版的意义：底层只烧这一次。** 之后点灯、刷屏、改 WS2812 颜色、
> 加新的 PIO 用法，全部走 `/dev/*` 或者热加载的 ELF app，不再动固件。

---

## 0. 这一版到底加了什么

| 能力 | 设备节点 | 用起来是这样的 |
|---|---|---|
| 任意 GPIO 输出/输入 | `/dev/gpio0` … `/dev/gpio29` | `gpio -o 1 /dev/gpio25`（关灯同理 `-o 0`） |
| GPIO 状态一览 | `/proc/gpio` | `cat /proc/gpio` |
| I2C0（SDA=GPIO20 / SCL=GPIO17） | `/dev/i2c0` | ELF app 里 `open` + `I2CIOC_TRANSFER` |
| 4 颗 WS2812（GPIO16） | `/dev/leds0` | `echo` 12 字节 RGB 数据进这个设备 |
| ELF 热加载 app | 任意 `.elf` 文件 | `nsh> /mnt/xipfs/hello` |
| 硬件看门狗 | `/dev/watchdog0` | 已有 |
| assert/panic 自愈 | — | `CONFIG_BOARD_RESET_ON_ASSERT=1` |

---

## 1. GPIO：这才是"灯能关掉"的根本

### 1.1 之前为什么关不掉

心跳灯被写成一个 `for(;;){ put; usleep; }` 的内核线程，没有退出条件、
没注册信号处理，`kill` 送进去的信号被直接忽略。**它从设计上就没有开关。**

### 1.2 现在

上游 NuttX 的 rp23xx 只有 arch 层的 `rp23xx_gpio_put/get/setdir` 原语，
**没有 GPIO 的字符设备下半部**（`drivers/ioexpander/gpio.c` 是上半部，
下半部要板级自己写；`boards/arm/rp23xx/` 里一个都没有）。所以新增了
`boards/arm/rp23xx/common/src/rp23xx_gpio_dev.c`。

```c
/* 把每条线注册成 /dev/gpioN */
int rp23xx_gpio_dev_initialize(void);
```

**关键设计：注册不碰任何一个 pad。**

引脚的 `FUNCSEL`、方向、上下拉，只在**第一次 write** 或**改 pintype**时
才配置。所以覆盖全部 30 条线也不会抢走：

- I2C0 的 GPIO20 / GPIO17
- WS2812 的 GPIO16
- PIO 状态机占着的任何线

跳过 3 条系统脚：**23**（`PICO_SMPS_MODE_PIN`，上电采样决定稳压器模式）、
**24**（`PICO_VBUS_PIN`）、**29**（`PICO_VSYS_PIN` / ADC3）。

### 1.3 用法

```
nsh> ls /dev | grep gpio        # gpio0 gpio1 ... gpio29（27 个）
nsh> gpio -o 1 /dev/gpio25      # 板载 LED 亮
nsh> gpio -o 0 /dev/gpio25      # 灭
nsh> cat /proc/gpio             # 每条线的类型、当前值、中断计数
```

`gpio` 这个命令来自 `CONFIG_EXAMPLES_GPIO`（`apps/examples/gpio`），
它走标准 `GPIOC_WRITE` ioctl，所以**任何 app 都能用同一套接口**：

```c
int fd = open("/dev/gpio25", O_RDWR);
bool v = true;
ioctl(fd, GPIOC_WRITE, (unsigned long)&v);
```

### 1.4 心跳灯

`rp23xx_heartbeat.c` 仍然编进来、`rp23xx_heartbeat_start()` 仍然存在，
但 **bringup 里不再调用它**（这一版就是你要的"灯不亮"）。
要恢复闪烁：`gpio -t 3 -o 1 /dev/gpio25` 这类手动操作，或者以后写一个
ELF app 自己定时翻转 —— 都不需要重新烧固件。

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

### 2.1 冒烟测试（不动固件）

```
nsh> ls /dev | grep i2c        # 期望看到 i2c0
```

进一步探测屏在不在，用 ELF app 发一个 1 字节写（SH1107 地址 7 位 `0x3C`）：

```c
struct i2c_msg_s msg = { .addr = 0x3C, .flags = 0, .buffer = &cmd, .length = 1 };
struct i2c_transfer_s xfer = { .msgv = &msg, .msgc = 1 };
ioctl(fd, I2CIOC_TRANSFER, (unsigned long)&xfer);
```

返回 0 说明屏 ACK 了。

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
  （`ws2812_program_instructions`），开机在 `rp23xx_common_bringup()` 里
  注册成 `/dev/leds0`。
- 时钟分频按 `BOARD_SYS_FREQ`（150 MHz）算：`divisor = 150e6<<8 / (9*800000)`。
- 设备节点：**`/dev/leds0`**。**每颗灯 4 字节**（`WS2812_RW_PIXEL_SIZE 4`，
  24 位值按 32 位打包，`WWRRGGBB` 会被驱动换成 `GGRRBBWW` 的 WS2812 顺序），
  4 颗 = **16 字节，长度必须是 4 的倍数**，否则 `-EINVAL`。

### 3.1 和裸机 v1.9 的差别

裸机用的是 pico-sdk 的 `ws2812.pio`（`rp2350/src/ws2812.pio`），
NuttX 用的是上游自带的另一份 PIO 程序。**两份不同的代码，行为应当一致，
但没有在你这块板上验证过。** 如果 `/dev/leds0` 打不开，说明 PIO 认不到，
那是驱动层问题，不影响 GPIO 和 I2C。

---

## 4. ELF 热加载：这才是操作系统的价值

```
CONFIG_ELF=y
CONFIG_BINFMT_ELF_RELOCATABLE=y
CONFIG_LIBC_ELF_SYSTEM_SYMTAB=y
CONFIG_NSH_FILE_APPS=y
CONFIG_LIBC_ENVPATH=y
CONFIG_ELF_STACKSIZE=2048
```

- `libs/libc/elf_sys_symtab.c` 由 `tools/mksymtab` 从三张 csv
  （`libc.csv` / `libm.csv` / `syscall.csv`）自动生成，
  这一版共 **799 个符号**。
- 已确认导出：`open` `close` `read` `write` `ioctl` `usleep` `poll`
  `mmap` `_exit` `pthread_create` `task_create` `sigaction` `sched_yield`。
  **没有** arch/board 的内部函数 —— 这是对的：app 要用硬件就走 `/dev/*`，
  不直接碰寄存器。
- 模块产物在 `apps/bin/`，例：`hello`（2,072 B，`ELF 32-bit LSB relocatable`）。

### 4.1 用法

```
nsh> cp /mnt/xipfs/myapp /tmp/myapp     # 或直接从 xipfs 跑
nsh> /mnt/xipfs/myapp                   # 跑起来，USB 不掉线
```

APP 跑在独立 task 里，**`tud_task()` 继续被调用**，所以 HID/CDC 都不会停
—— 这一点比裸机 v1.9 的 `app_loader` 强：那边 `CMD_APP_RUN` 是阻塞的，
APP 不返回 USB 就停摆，连个会刷新屏幕的 app 都跑不了。

### 4.2 写一个 app 的最小骨架

```c
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>

int main(int argc, char **argv)
{
  for (;;) { puts("tick"); sleep(1); }
  return 0;
}
```

编译时用 NuttX 的 app 框架（`apps/` 下加一个目录，`MODULE = m`），
产物是 relocatable ELF，cp 到板子就能跑。

---

## 5. 屏幕：为什么这次没进固件

`wip/hotload-v1.11` 分支上已有的 `oled.c`（250 行）+ `oled_app.c`（197 行）
+ `oled_font.h`（128 行）是**裸机内核里的实现**，直接调 pico-sdk 的
`i2c_write_timeout_us()`。搬到 NuttX 只需要把那一层换成 `/dev/i2c0` 的
`I2CIOC_TRANSFER`，其余（25 条初始化命令、页模式、列地址两条命令、差分、
旋转、字库）原样可用。

**它必须是一个 ELF app，不能进内核。** 这正是你要的分工：

- I2C 传输这种"一次调对就不再动"的东西在系统里（`/dev/i2c0`）
- 字库、折行、旋转这种"要反复试"的东西在 app 里（put 一个文件就生效）

`docs/平台化_Flash卷与热加载.md` §0.0 记了裸机上那五次失败的真因，其中
三条直接适用于 app 写法：

1. **一页必须一次发 128 字节**（第一版加了 `n > 64 return`，整屏一字节没写）
2. **初始化里的 `0x8D,0x14` 电荷泵不能省**（少了全黑且零错误反馈）
3. **别在启动路径上做有失败可能的硬件探测**（五次里有两次是探测把 USB 搞哑）

---

## 6. 验证清单（烧录后按顺序做）

```
nsh> uname -a                  # 时间戳应是 Dec  1 2026 之后
nsh> ls /dev                   # 期望新增：gpio0..29, i2c0, leds0, watchdog0
nsh> gpio -o 1 /dev/gpio25     # 灯亮
nsh> gpio -o 0 /dev/gpio25     # 灯灭  ← 这一条就是你要的"能关掉"
nsh> cat /proc/gpio            # gpio25 有记录
nsh> /mnt/xipfs/hello          # ELF 跑起来，打印 Hello, world!
nsh> ps                        # 不该有 heartbeat
```

WS2812 和屏幕需要各自写一个小 app 才能验，不在这个清单里。

---

## 7. 这一版的边界（说清楚，不夸大）

| 项 | 状态 |
|---|---|
| GPIO 字符设备 | 新增代码，**编译通过，未上板** |
| I2C0 | 用上游驱动，配置正确，**未上板** |
| WS2812 | 用上游驱动（另一份 PIO 程序），**未上板** |
| ELF 热加载 | 上游机制，`libs/libc/elf_sys_symtab.c` 478 行 / 799 符号已生成 |
| 屏幕 | **不在固件里**，要写成 ELF app |
| SID 播放 | **不在固件里**（这是 NuttX 线最大的缺口，v1.9 才有） |
| 心跳灯 | 代码在、不启用 |

上一版 `nuttx-usbnsh-hb.uf2`（md5 `4dc10628…`）完整保留在
`backup/uf2/`，随时可以烧回去。

---

## 8. 相关文档

- `docs/NuttX_上板操作手册.md` —— COM7 + DTR/RTS、烧录、判活
- `docs/NuttX_USBHID_RPFM_实测.md` —— 自写的 HID 设备类、延迟应答、看门狗
- `docs/NuttX_ELF热加载_实测.md` —— `exec()` 走内核符号表的经过
- `docs/平台化_Flash卷与热加载.md` §0.0 —— 裸机热加载五次失败的真因
