# NuttX 热加载应用开发指南（RP2350）

日期：2026-12-01
适用固件：`nuttx-usbnsh-all.uf2`（md5 `9bda20a6dac66afef371fa1ee440a4e8`）

> **一句话**：改业务 = 编一个几 KB 的 ELF、`put` 上去、`nsh>` 里直接跑。
> 不烧固件、不掉 USB、板子不变砖。

---

## 0. 为什么可以不烧固件

| 机制 | 配置 | 作用 |
|---|---|---|
| ELF 二进制格式 | `CONFIG_ELF=y` | nsh 能直接执行文件 |
| 可重定位链接 | `CONFIG_BINFMT_ELF_RELOCATABLE=y` | 模块链接基址 0，装到哪都行 |
| 内核符号表 | `CONFIG_LIBC_ELF_SYSTEM_SYMTAB=y` | 799 个 libc/syscall 符号可解析 |
| 文件型 app | `CONFIG_NSH_FILE_APPS=y` + `CONFIG_LIBC_ENVPATH=y` | `nsh> /mnt/xipfs/xxx` |
| 文件传输 | HID 自定义设备类 | `build\rpfm_fs.exe put` |

`CONFIG_NSH_FILE_APPS` + `LIBC_ENVPATH` 这两条是关键字：只开 `CONFIG_ELF`
时只能靠 `elf` 示例程序按硬编码文件名找模块；开了这两条才能给任意路径。

---

## 1. 最小可用的 app

### 1.1 目录

```
nuttx-build/nuttx-patch/apps/hello/
├── Makefile
└── hello.c
```

### 1.2 源码

```c
#include <stdio.h>

int main(int argc, char **argv)
{
  printf("hello from a hot-loaded ELF\n");
  return 0;
}
```

### 1.3 Makefile

```makefile
include $(APPDIR)/Make.defs

PROGNAME  = hello
PRIORITY  = 100
STACKSIZE = 4096            # ← 见第 4 节，别用默认 2048
MODULE    = m               # ← 这个才产出 relocatable ELF
MAINSRC   = hello.c

include $(APPDIR)/Application.mk
```

**`MODULE = m` 是关键。** 少了它打出来的是静态链接的可执行文件，
`put` 上去跑不了。

### 1.4 编译与上传

```bash
# 1. 编译（自动拷到 WSL 的 apps/examples/elf/tests/<name>/ 并注册）
bash nuttx-build/tmp/mkapp.sh hello
#    产物：nuttx-build/tmp/hello.elf

# 2. 上传（PowerShell / Git Bash 都行，注意 MSYS 路径转换）
.\build\rpfm_fs.exe put nuttx-build\tmp\hello.elf /hello

# 3. 运行
nsh> /mnt/xipfs/hello
```

`mkapp.sh` 做四件事：拷源码到 apps 树、往 `apps/examples/elf/tests/Make.defs`
注册一行、`make -j8`、把产物拷回 `nuttx-build/tmp/`。

---

## 2. 能用什么

### 2.1 libc 与 syscall（799 个符号）

已确认可用：`open` `close` `read` `write` `ioctl` `usleep` `poll` `mmap`
`_exit` `pthread_create` `task_create` `sigaction` `sched_yield`
以及 `printf` / `sprintf` / `memset` / `memcpy` / `malloc` / `free` 等标准库。

**不可用**：arch/board 的内部函数（`rp23xx_gpio_put` 之类）。
要用硬件只能走 `/dev/*`，这是刻意设计 —— app 不应该直接碰寄存器。

### 2.2 设备节点

| 节点 | 用途 | 头文件 |
|---|---|---|
| `/dev/gpioN`（N=0..29，27 个） | GPIO 读写 | `<nuttx/ioexpander/gpio.h>` |
| `/dev/i2c0` | I2C 传输（SDA=20 / SCL=17） | `<nuttx/i2c/i2c_master.h>` |
| `/dev/leds0` | 4 颗 WS2812 | `<nuttx/leds/ws2812.h>` |
| `/dev/watchdog0` | 硬件看门狗 | `<nuttx/timers/watchdog.h>` |
| `/mnt/xipfs/*` | 文件系统（15.5 MB） | 标准 stdio |

### 2.3 GPIO 读写

```c
#include <fcntl.h>
#include <sys/ioctl.h>
#include <nuttx/ioexpander/gpio.h>

int fd = open("/dev/gpio25", O_RDWR);
bool v = true;
ioctl(fd, GPIOC_WRITE, (unsigned long)&v);   /* 写 */
v = false;
ioctl(fd, GPIOC_READ,  (unsigned long)&v);   /* 读 */
close(fd);
```

改引脚方向：`ioctl(fd, GPIOC_SETPINTYPE, GPIO_OUTPUT_PIN)`，
`GPIO_INPUT_PIN_PULLUP` 等取值见 `<nuttx/ioexpander/gpio.h>`。

### 2.4 I2C 传输

```c
#include <nuttx/i2c/i2c_master.h>

int fd = open("/dev/i2c0", O_RDWR);

struct i2c_msg_s msg;
memset(&msg, 0, sizeof(msg));
msg.addr      = 0x3c;
msg.frequency = 400000;      /* ← 必须填，0 会算出垃圾分频 */
msg.flags     = 0;            /* 0 = 写；I2C_M_READ = 读 */
msg.buffer    = buf;
msg.length    = len;

struct i2c_transfer_s xfer = { .msgv = &msg, .msgc = 1 };
int ret = ioctl(fd, I2CIOC_TRANSFER, (unsigned long)&xfer);
```

一次传输可以带多条 msg（`msgc > 1`），换寄存器地址不需要读-改-写两条命令。

### 2.5 WS2812

```c
uint8_t px[16];              /* 4 颗 × 4 字节，WWRRGGBB 打包进 32 位 */
memset(px, 0, sizeof(px));   /* 全黑 */
for (int i = 0; i < 4; i++) px[i*4 + 1] = 0xff;   /* 每颗红色 */

int fd = open("/dev/leds0", O_WRONLY);
write(fd, px, sizeof(px));   /* 长度必须是 4 的倍数 */
close(fd);
```

---

## 3. 五个现成范例

源码都在 `nuttx-build/nuttx-patch/apps/`：

| app | 演示什么 | 关键技巧 |
|---|---|---|
| `hello` | 最小可用 | 无 |
| `gpiotest` | GPIO + WS2812 + I2C 三合一 | 一次摸遍三种设备 |
| `oled` | SH1107 128×128 屏（基础版） | 25 条初始化命令、16 页推送、字库 |
| `oled_console` | 屏上的文本控制台 | 折行 + 滚动 + 四种旋转 + 自检图案 |
| `gpiodump` | 直接读 SIO/IO_BANK0/PADS 寄存器 | 诊断引脚状态 |
| `ledoff` | 关灯并证明关掉了 | 寄存器级证据 |

`oled_console` 是最完整的例子（5392 B）：排版、旋转、自检图案都在 app 里，
显示驱动 `sh1107.c` 是参考代码的逐行移植（**每字节一次 I2C 事务**，
这是字形不被横切的关键）。使用说明见
[`NuttX_屏幕应用_使用说明.md`](NuttX_屏幕应用_使用说明.md)。

---

## 4. 三个必踩的坑

### 4.1 栈只有 2 KB —— 大缓冲必须 static

`CONFIG_ELF_STACKSIZE=2048`。一个 2 KB 的帧缓冲放栈上，`main` 一进去就溢出，
**现象是敲完命令什么都不打印**（不是报错，任务直接死了，nsh 立刻回到提示符）。

```c
/* 错 */
uint8_t fb[2048];

/* 对 */
static uint8_t fb[2048];
```

或者在自己的 `Makefile` 里写 `STACKSIZE = 4096`。

### 4.2 `MODULE = m` 不能少

| 写法 | 产物 | 能否 `put` 上去跑 |
|---|---|---|
| `MODULE = m` | relocatable ELF（Type: REL） | ✅ |
| 不写 | 静态链接可执行文件 | ❌ |

验证：

```bash
arm-none-eabi-readelf -h nuttx-build/tmp/hello.elf | grep Type
# 期望：Type: REL (Relocatable file)
```

### 4.3 别在 app 里直接碰外设寄存器

能碰（`gpiodump` 就碰了），但那意味着 app 依赖某个具体芯片的地址。
正确做法是走 `/dev/*`：换板子/换芯片时 app 不用改。

例外是纯诊断工具（`gpiodump` / `ledoff`），它们的目的就是看硬件真实状态。

---

## 5. 调试手法

### 5.1 用 printf 看，不要猜

`printf` 走 CDC 控制台（COM7），能实时看到。注意：**串口要拉 DTR/RTS**，
否则一个字节都收不到，看起来像板子死了（详见上板操作手册）。

**串口只用来发命令和看打印，永远不要用它传文件。**
`dd if=/dev/console` 一旦字节数对不上就永久挂住，整块板子只剩回显。
传文件一律 `build\rpfm_fs.exe`（HID 通道）。

### 5.2 卡住不动怎么办

```
nsh> ps          # 看目标 app 是否还在
nsh> free        # 看内存有没有泄漏
```

`ps` 里还能看到：
- `TID`：任务号
- `STATE`：`Running` / `Waiting`
- `STACK`：已用字节数，**接近 2048 就该加栈了**

### 5.3 程序死了板子还在吗

**在。** 这是和裸机的本质区别：app 跑在独立 task 里，死了只是那个任务没了，
nsh（也走 CDC）照常响应。裸机 v1.9 的 APP 是阻塞跳转，APP 挂了整个系统跟着挂。

---

## 6. 还能做什么（不需要烧固件）

| 想做的事 | 怎么做 |
|---|---|
| 屏幕画 UI / 菜单 | 改 `oled` 的 `draw_text` / `draw_char` |
| 改字体 | 换 `oled_font.h` 的字形表 |
| 屏旋转 90° / 180° | 改 `draw_char` 里的 `(x,y) → (page,col,bit)` 映射 |
| 屏滚动日志 | 读 `/LOG/BOOT.LOG`（如果有）或自己维护环形缓冲 |
| WS2812 做电平表 | 读某个 `/dev/*`，算亮度，写 `/dev/leds0` |
| 按键轮询 | `open("/dev/gpioN", O_RDONLY)` + `ioctl(GPIOC_READ)` |
| 按键中断 | `GPIOC_SETPINTYPE` 设成 `GPIO_INTERRUPT_RISING_PIN`，
`GPIOC_REGISTER` 注册信号号，`sigaction` 收 |
| 后台常驻任务 | `task_create()` 或 `pthread_create()`（符号表里有） |

---

## 7. 相关文档

- [`NuttX_底层一次性基线.md`](NuttX_底层一次性基线.md) —— 固件里到底开了什么
- [`NuttX_板载灯与WS2812关闭.md`](NuttX_板载灯与WS2812关闭.md) —— SIO 寄存器的坑
- [`NuttX_上板操作手册.md`](NuttX_上板操作手册.md) —— COM7 + DTR/RTS、烧录
