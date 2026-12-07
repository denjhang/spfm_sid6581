# NuttX 应用开发全流程：写、编、传、跑、调、打包

日期：2026-12-01
固件：`nuttx-build/nuttx-usbnsh-all.uf2`，md5 **`9bda20a6dac66afef371fa1ee440a4e8`**

> 这份文件回答四个问题：**怎么开一个新 app、怎么编译、怎么送到板子上、
> 出问题了怎么查。** 全部命令都是本机实测过的，不是推测。

---

## 0. 全景：哪些东西在哪一层

```
┌─────────────────────────────────────────────────────────────┐
│ 硬件：RP2350A / 16MB flash / SID 总线 / SH1107 / WS2812      │
├─────────────────────────────────────────────────────────────┤
│ 固件（烧一次，之后不再动）                                    │
│   nuttx-usbnsh-all.uf2  640,512 B                            │
│   ├─ 53 个 /dev 节点（GPIO / I2C / SPI / PWM / ADC / SD …）  │
│   ├─ USB 复合设备：CDC 控制台(COM7) + 自写 HID 类(HID 通道)   │
│   ├─ littlefs 卷（上电自动挂 /mnt/xipfs）                     │
│   └─ ELF 加载器 + 799 个内核符号                             │
├─────────────────────────────────────────────────────────────┤
│ app 层（改这里永远不用烧固件）                                │
│   oled_console / hello / gpiotest / … 每个 2–6 KB 的 ELF     │
│   源码在 nuttx-build/nuttx-patch/apps/<name>/                 │
│   传上去：build\rpfm_fs.exe put <本地> /<远程名>              │
│   跑起来：build\rpfm_fs.exe run /<远程名>                     │
├─────────────────────────────────────────────────────────────┤
│ 上位机（Windows 上跑的 .exe）                                 │
│   rpfm_fs.exe  —— 文件传输 + 远程执行（HID）                  │
│   rpfm_bootsel.exe —— 免按键进 BOOTSEL（HID）                 │
│   hidbench.exe / qprobe.exe —— 链路帧率与水压（HID）          │
└─────────────────────────────────────────────────────────────┘
```

**判断标准很简单**：如果动的是 `/dev/*` 的用法、排版、业务逻辑 —— 编 app；
如果动的是「某个外设根本没有设备节点」—— 才需要碰固件。

---

## 1. 开出哪些接口了（`nsh> ls /dev` 实测 53 项）

| 外设 | 设备节点 | 引脚 | 怎么用 |
|---|---|---|---|
| GPIO | `/dev/gpio0` … `/dev/gpio29`（27 条，跳过 23/24/29） | 全部 | `open` + `ioctl(GPIOC_WRITE/READ)` |
| GPIO 状态 | `/proc/gpio` | — | `cat /proc/gpio` |
| I2C0 | `/dev/i2c0` | **SDA=GPIO20 / SCL=GPIO17** | `ioctl(I2CIOC_TRANSFER)` |
| SPI0 | `/dev/spi0` | RX0/CS1/SCK2/TX3 | `ioctl(SPI_IOC_MESSAGE)` |
| SPI1 | `/dev/spi1` | **RX28/CS25/SCK26/TX27** | 同上 |
| PWM | `/dev/pwm0` … `/dev/pwm7` | 不占脚（全设 `-1`） | `ioctl(PWMIOC_*)` |
| ADC | `/dev/adc0` | 温度通道 | `read()` 会一直刷，别 `cat` |
| TRNG | `/dev/random` | — | `read()` |
| RTC | — | — | 内核 RTC 接口 |
| TIMER0/1 | `/dev/timer0` `/dev/timer1` | — | 1 µs 分辨率 |
| SD 卡 | `/dev/mmcsd0` | 走 SPI1 | 插卡才挂得上 |
| WS2812 ×4 | `/dev/leds0` | **GPIO16** | `write()` 16 字节 |
| UART0/1 | — | TX12/RX13、TX4/RX5 | 串口设备 |
| DMA | — | — | SPI/WS2812 在用 |
| FIFO/tmpfs | `/dev/scr`、`/tmp` | — | `mkfifo /dev/xxx`（只能在 `/dev` 下） |
| syslog | `/dev/log` | — | `dmesg` 读 |
| 控制台 | `/dev/ttyACM0` / `/dev/console` | USB | **COM7** |
| 看门狗 | `/dev/watchdog0` | — | 10 s 超时，usbguard 在喂 |
| 控制台镜像 | `/dev/conmon` | — | 只读；控制台 TX 字节流，4096 B 环形 |

`/dev/conmon` 是给屏幕上做终端用的：任何任务把控制台输出抽干就能自己画。
注意它是**流**，读过就没了 —— 想保留历史必须自己边读边存（见
[`NuttX_控制台镜像_conmon与屏幕终端.md`](NuttX_控制台镜像_conmon与屏幕终端.md)）。

`/dev/watchdog0` 默认就被 `usbguard` 线程武装着（10 s 超时、每 1 s 喂一次），
它**真的会复位整机**。区分"画面冻结"和"整机重启"、以及复位原因怎么取证
（`CHIP_RESET` 分不出复位类型，只能用 `POWMAN_SCRATCH`）见
[`NuttX_整机重启排查.md`](NuttX_整机重启排查.md)。

**完整清单与引脚冲突处理见** [`NuttX_外设全开清单.md`](NuttX_外设全开清单.md)。

### 1.1 主机侧端口

| 用途 | 端口/标识 | 备注 |
|---|---|---|
| NuttX CDC 控制台 | **COM7**，`2E8A:1090` MI_00 | **必须拉 DTR+RTS**，否则一个字节都没输出 |
| HID 通道（传文件） | `2E8A:1090` MI_02 | 不符合标准 HID，Windows 不会抢 |
| 裸机 v1.9 固件 | **COM5** | 没有 CDC 控制台 |

换固件后端口号会变，永远先列一遍：

```powershell
python -c "import serial.tools.list_ports as lp; [print(p.device, hex(p.vid), hex(p.pid)) for p in lp.comports()]"
```

---

## 2. 开一个新 app：从零到上板

### 2.1 建目录

```
nuttx-build/nuttx-patch/apps/<name>/
├── Makefile
├── <name>.c
└── Kconfig            # ← mkapp.sh 会自动补，手写也行（内容可以只有注释）
```

### 2.2 最小源码

```c
#include <stdio.h>

int main(int argc, char **argv)
{
  printf("hello from %s\n", argv[0]);
  return 0;
}
```

### 2.3 Makefile（照抄，只改前三行）

```makefile
include $(APPDIR)/Make.defs

PROGNAME  = hello          # 产物名
PRIORITY  = 100
STACKSIZE = 4096           # ← 必须 4096，见 §5.1
MODULE    = m              # ← 必须，否则打出来不是可重定位 ELF
MAINSRC   = hello.c
# CSRCS   = 额外的 .c 文件

include $(APPDIR)/Application.mk
```

### 2.4 编译

一条命令：

```bash
export MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*'
wsl -d Ubuntu-24.04 -- bash /mnt/e/working/zcode-projects/spfm_sid6581/nuttx-build/tmp/mkapp.sh hello
```

`mkapp.sh` 做四件事，全部自动：

1. 把 `nuttx-patch/apps/<name>/` 拷到 WSL 的 `apps/examples/elf/tests/<name>/`
2. 补一个 stub `Kconfig`（缺了会报 `No rule to make target 'depend'`）
3. 往 `apps/examples/elf/tests/Make.defs` 注册一行（已注册则跳过）
4. `make -j8`，把 `apps/bin/<name>` 拷回 `nuttx-build/tmp/<name>.elf`

产物落地验证：

```bash
ls -l nuttx-build/tmp/hello.elf          # 约 2 KB
arm-none-eabi-readelf -h nuttx-build/tmp/hello.elf | grep Type
# 必须看到：Type: REL (Relocatable file)
```

**全量重编耗时约 60–90 s**（增量几秒）。固件本身也会跟着重链，但**不用烧**。

### 2.5 传上板子

```powershell
.\build\rpfm_fs.exe put .\nuttx-build\tmp\hello.elf /hello
.\build\rpfm_fs.exe stat /hello
```

Git Bash 里必须关路径转换（PowerShell 不用）：

```bash
export MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*'
./build/rpfm_fs.exe put nuttx-build/tmp/hello.elf /hello
```

**禁止用串口 `dd` 传文件** —— 见 §6.1。

### 2.6 跑

```powershell
.\build\rpfm_fs.exe run /hello
```

`run` 只负责启动，**不转发 stdout**。要看打印，去 COM7 控制台敲同样路径：

```
nsh> /mnt/xipfs/hello
hello from /mnt/xipfs/hello
```

带参数也在控制台敲：

```
nsh> /mnt/xipfs/oled_console /mnt/xipfs/PSTXT 90
oled_console: rot=90 lines=38 shown=16
```

---

## 3. app 里能用什么、不能用什么

### 3.1 能用（799 个内核符号）

`open` `close` `read` `write` `ioctl` `usleep` `poll` `mmap` `_exit`
`pthread_create` `task_create` `sigaction` `sched_yield`
`printf` `sprintf` `snprintf` `memset` `memcpy` `memmove` `malloc` `free`
`atoi` `strcmp` `strlen` 等全部标准 C 库。

### 3.2 不能用

**`rp23xx_gpio_put()` 这类 arch/board 内部函数不在符号表里。**
要用硬件只能走 `/dev/*`。这是刻意设计 —— app 不依赖具体芯片地址，
换板子 app 不用改。

例外：纯诊断工具（`gpiodump` / `ledoff`）会直接读 SIO 寄存器，
因为它们的目的就是看硬件真实状态。

### 3.3 设备节点用法速查

**GPIO**

```c
#include <nuttx/ioexpander/gpio.h>

int fd = open("/dev/gpio25", O_RDWR);
bool v = true;
ioctl(fd, GPIOC_WRITE, (unsigned long)&v);
v = false;
ioctl(fd, GPIOC_READ,  (unsigned long)&v);
close(fd);
```

**I2C**

```c
#include <nuttx/i2c/i2c_master.h>

int fd = open("/dev/i2c0", O_RDWR);

struct i2c_msg_s msg;
memset(&msg, 0, sizeof(msg));
msg.addr      = 0x3c;
msg.frequency = 400000;      /* ← 必须非零 */
msg.flags     = 0;            /* I2C_M_READ 表示读 */
msg.buffer    = buf;
msg.length    = len;

struct i2c_transfer_s xfer = { .msgv = &msg, .msgc = 1 };
ioctl(fd, I2CIOC_TRANSFER, (unsigned long)&xfer);
```

**WS2812**

```c
uint8_t px[16];              /* 4 颗 × 4 字节，0x00GGRRBB 打包 */
memset(px, 0, sizeof(px));
for (int i = 0; i < 4; i++) px[i*4 + 1] = 0x10;   /* 每颗绿灯低亮度 */

int fd = open("/dev/leds0", O_WRONLY);
write(fd, px, sizeof(px));   /* 长度必须是 4 的倍数 */
```

**文件**

```c
int fd = open("/mnt/xipfs/MYTXT", O_RDONLY);   /* 标准 POSIX */
```

---

## 4. 调试

### 4.1 第一手：printf

走 CDC 控制台（COM7）。**串口必须拉 DTR+RTS**，否则收不到任何字节，
看起来像板子死了 —— 这是本项目历史上浪费最多时间的一个坑。

```python
import serial
s = serial.Serial('COM7', 115200, timeout=0.3)
s.dtr = True
s.rts = True
```

### 4.2 任务还在吗

```
nsh> ps
```

看得到 `TID` / `STATE` / `STACK`。**`STACK` 接近 `STACKSIZE` 就该加栈。**

### 4.3 内存

```
nsh> free
```

### 4.4 板子到底死没死：先用 HID 试

```
.\build\rpfm_fs.exe ls /
```

- **HID 有回应** → 板子活着，只是控制台被挂住（最可能是 `dd` 没传够字节）
- **HID 也没回应** → 才考虑 `.\build\rpfm_bootsel.exe` + 重烧

**这个顺序很重要。** 历史上多次把「串口被挂住」误判成「板子死了」，
白白重新烧录。

### 4.5 程序崩了板子还在吗

**在。** app 跑在独立 task 里，崩了只是那个任务没了，nsh 照常响应。
这是和裸机 v1.9 的本质区别 —— 裸机 APP 是阻塞跳转，挂了整机跟着挂。

### 4.6 自检图案

自己写的驱动想验证寻址，最省事的办法是画几何图形：

```
nsh> /mnt/xipfs/oled_console --test
```

现在的实现是 16 页全亮、每页在第 `page*8` 列挖一条竖缝。
16 条亮带 + 等距缺口 = 全对；某页缺口跑偏 = 地址错；
某条带宽窄不一 = 那页数据没写完。**一眼能分出三类故障。**

---

## 5. 必踩的坑

### 5.0 主循环里一行 `printf` 都不能有

这是本项目最贵的一课，症状极具迷惑性：**界面上转几圈就冻住，而敲一下串口
它又活两下，然后再次冻住。**

原因：`/dev/ttyACM0` 的发送缓冲有限，这颗板子的 USB 控制台**没有流控**。
主循环里每转一格打一行调试信息，连转几圈就是几十行/秒；缓冲写满且对面
没人读时，`write()` 直接阻塞——不是丢日志，是**整个任务停在 write() 里**。
外部一读串口腾出空间，它又跑两帧，然后再次写满。

判定方法：串口被读一下就活、没人读就冻 ⇒ 一定是写阻塞，不是死机。

规矩：

- 主循环（含任何被主循环调用的函数）**不准 printf**。日志写文件；
- 要观察运行时行为，用专门的探针 app（如 `encprobe` 写 `/ENCLOG`）；
- 不要试图 `setvbuf(stdout, NULL, _IOLBF, 0)`：`setvbuf` 不在模块可用的
  符号表里，ELF 加载会直接 `command not found`（试过）。

### 5.0b bss 上限：超了只报 `command not found`

NuttX 的 ELF 装载器对模块的 bss 有上限，**超了一点错误信息都不给**，
NSH 只打 `nsh: /mnt/xipfs/xxx: command not found`，看起来像文件不存在。
（NSH 的 file-app 路径把加载失败的 errno 吞掉了；用 `runelf` 那个诊断 app
可以拿到真实错误。）

本项目实测（`oled_ui`，128x128 双缓冲 + 字体 + LUMEN）：

| bss | 结果 |
|---|---|
| 16,952 B | 正常 |
| 18,372 B | 正常 |
| 23,244 B | command not found |
| 29,244 B | command not found |

上限落在 18–23 KB 之间。**给 app 加静态数组之前先跑 `arm-none-eabi-size`。**
要更多空间只能 `malloc` 到堆上。

### 5.1 栈：必须 4096

`CONFIG_ELF_STACKSIZE` 默认 2048。一个 2 KB 帧缓冲放栈上，`main` 一进去就溢出，
**现象是敲完命令什么都不打印**（不报错，任务直接死了，nsh 立刻回到提示符）。

两条路：`Makefile` 里写 `STACKSIZE = 4096`，或者大缓冲一律 `static`。

### 5.2 `MODULE = m` 不能少

| 写法 | 产物 | 能 put 上去跑 |
|---|---|---|
| `MODULE = m` | REL（可重定位） | ✅ |
| 不写 | 静态链接可执行文件 | ❌ |

### 5.3 `frequency` 必须非零

`i2c_msg_s.frequency = 0` 时 `rp23xx_i2c_setfrequency()` 拿 0 算垃圾分频。
诡异的症状：**1 字节探测能成功，128 字节的页传输 `TX_ABRT` 返回 `-ENODEV`。**
所以「探测 ACK 了」不能当作「I2C 配置正确」的证据。

---

## 6. 三条硬规矩

### 6.1 传文件只走 HID，禁止串口

```powershell
.\build\rpfm_fs.exe put <本地> /<远程>      # ✅ 唯一正确姿势，35 KB/s
```

```
nsh> dd if=/dev/console of=/mnt/xipfs/xxx bs=5392 count=1    # ❌ 禁止
```

`dd` 一次没传够字节就**永久挂住**，NSH 只剩本地回显，只能重新烧录恢复。
实测发生过一次，代价是一次烧录。

### 6.2 停掉 app 之后必须立刻起回去

```bash
nsh> kill 11        # 屏幕立刻定格在最后一帧
nsh> ps             # 只有 nsh_main，oled_ui 没了
```

面板是**只写设备**，没有进程刷新就不会变。所以"kill 完现场清理"在用户眼里
就是"死机"——它和崩溃、和总线挂死长得一模一样，但 `uptime` 是连续的、
`ps` 里那个 pid 根本不存在。凡是停 app（调试、换版本、收尾），
**同一条命令里把新实例拉起来**：

```bash
nsh> kill 11 && sleep 1 && /mnt/xipfs/oled_ui &
```

判定顺序（照 §4.4 推广）：

1. `ps` 里有没有那个 pid → 没有就是没在跑，不是死机
2. 有 pid 但 STATE 不是 Ready 很久 → 可能真挂住
3. `cat /proc/uptime` 是否连续 → 单调说明没复位；归零过一次说明崩过

**第 3 条是关键分岔。** `uptime` 归零 = 整机复位，成因和"冻结"完全不同：

| `uptime` | `ps` 有 pid | 结论 | 文档 |
|---|---|---|---|
| 连续增长 | 有 | app 活着没刷屏 | `NuttX_旋转编码器排查.md` §11 |
| 归零 | 没有 | 整机复位（看门狗/掉电） | `NuttX_整机重启排查.md` |

整机复位后**没有任何东西会把界面拉起来**（板上没有 `rcS`），所以它看起来
比冻结更严重——不是屏的问题，是缺自动启动。取证和修复方案见
[`NuttX_整机重启排查.md`](NuttX_整机重启排查.md)。

### 6.3 本地路径：Git Bash 要关转换

| 环境 | 写法 |
|---|---|
| PowerShell | `.\build\rpfm_fs.exe put .\nuttx-build\tmp\hello.elf /hello` |
| Git Bash | `export MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*'` 后再跑 |

不关转换时 `/hello` 会被改写成 `D:/Program Files/Git/hello`，报 `LFS_ERR_INVAL`。

---

## 7. 打包与发布

### 7.1 两个脚本

| 脚本 | 作用 |
|---|---|
| `nuttx-build/make_zips.py` | 打 `spfm_sid6581-nuttx-vX.Y-bin.zip` 与 `-src.zip` |
| `nuttx-build/make_release_gh.py` | 建 GitHub release 并上传两个 zip |

改版本号只改这两个文件顶部的 `TAG`。

```bash
python nuttx-build/make_zips.py
python nuttx-build/make_release_gh.py
```

`make_release_gh.py` 用 `git credential fill` 取 token（本机没有 gh CLI）。
**坑**：body 里的 Windows 反斜杠要写 `\\`，或者用 `chr(92)` 拼 ——
不处理的话 `\n` 会变成真换行、`\t` 变 tab，把用法示例打坏。

### 7.2 bin 包里有什么

| 目录 | 内容 |
|---|---|
| `firmware/` | `nuttx-usbnsh-all.uf2`（现行）、`.config`、`nuttx-recovery-cdc-only.uf2`（救砖）、`prev-v1.3-heartbeat.uf2`（对照） |
| `host/` | `rpfm_fs.exe`、`rpfm_bootsel.exe`、`hidbench.exe`、`qprobe.exe` |
| `apps/` | 已编好的 ELF：`oled_ui`（屏幕 UI，含 `--walk`/`--demo`）+ `hello` `gpiotest` `oled` `oled_console` `oled_term` `oled_music` `gpiodump` `ledoff` `ledprobe` `watch` |
| `docs/` | 全部 NuttX 文档 |

### 7.3 src 包里有什么

- `nuttx-build/nuttx-patch/` —— 板级补丁、新增的板级源文件、全部 app 源码
- `docs/` —— 全部文档
- 构建脚本：`apply_hiddev.sh`、`tmp/mkapp.sh`、`tmp/rebuild.sh`、
  `tmp/cfg_all.py`、`make_zips.py`、`make_release_gh.py`
- **上位机工具源码**：`rp2350/tools/rpfm_link.{c,h}`、`rpfm_fs.c`、
  `rpfm_bootsel.c`、`hidbench.c`、`qprobe.c`
- `rp2350/scripts/build_probes.sh` —— 一键重编所有上位机工具

**注意**：src 包里**不含 NuttX 本体**，也不含 `refs/`。
NuttX 本体在 WSL 的 `~/nuttx-ws/`，用 `apply_hiddev.sh` 把补丁打上去。

### 7.4 从源码重建上位机工具

```bash
bash rp2350/scripts/build_host.sh      # 先编共享目标文件
bash rp2350/scripts/build_probes.sh    # 再编各个工具
```

`build_host.sh` 需要 `/d/msys64/mingw64/bin` 在 PATH 最前面
（脚本里已经硬编码，因为 Windows 的 PATH 里有括号会让 WSL bash 报错）。

### 7.5 发版流程（2026-12-02 实测走通）

```bash
# 1. 打 tag 前先确认工作区干净
git status --short

# 2. 快照固件与应用（命名带版本号，make_zips.py 从这里取）
cp nuttx-build/tmp/oled_ui.elf nuttx-build/tmp/oled_ui-v112.elf
wsl -u administrator -- bash -lc   'cp ~/nuttx-ws/nuttx/nuttx.uf2 /mnt/e/.../nuttx-usbnsh-v112.uf2'
wsl -u administrator -- bash -lc   'cp ~/nuttx-ws/nuttx/.config /mnt/e/.../nuttx-usbnsh-v112.config'

# 3. 打 zip 并给 release 正文写文件（比在 python 里拼字符串可靠）
python nuttx-build/make_zips.py

# 4. 建/更新 release，替换资产
#    删旧资产要按 asset id，API 用 releases/<id> 而不是 releases/tags/<tag>
```

**坑（都踩过）**：

- `releases/tags/<tag>` 这个端点在 tag 指向的提交变动后可能 404；
  稳定做法是先 `releases?per_page=5` 拿到 release **id**，再用 `releases/<id>`。
- 替换资产要先 `DELETE` 再 `POST`，同名上传会被拒。
- 正文里出现 Windows 路径要转义；**更省事的做法**：把正文写成
  `nuttx-build/tmp/relnotes.md`，脚本读文件，不在代码里拼字符串。
- 移动 tag 需要 `git push --force origin <tag>`；`main` 正常推。

### 7.6 提交纪律

- **绝不 `git add -A`**：`refs/*.zip` 有 153 MB，push 必超时。逐项 `git add`。
- 提交前 `git status --short` 看一眼，确认没扫进 `nuttx-build/tmp/` 的二进制。
- push 失败（`schannel: failed to receive handshake`）走代理：
  `git -c http.proxy=http://127.0.0.1:7892 push`

---

## 8. 从零重建固件（只有在必须改底层时才需要）

```
WSL: ~/nuttx-ws/{nuttx,apps}
  1. bash nuttx-build/apply_hiddev.sh     # 打补丁 + 拷板级源文件
  2. wsl -d Ubuntu-24.04 -- bash nuttx-build/tmp/cfg_all.py   # 写 .config
  3. wsl -d Ubuntu-24.04 -- bash nuttx-build/tmp/rebuild.sh   # make → nuttx.uf2
  4. cp nuttx.uf2 /h/                     # /h 是 BOOTSEL 盘
```

**烧录判据：`cp` 之后盘符消失 = 成功**，不是失败。板子收到完整 uf2 就重启了。

完整环境搭建（源、`libnewlib-arm-none-eabi`、picotool 源码编译）见
[`NuttX_上板操作手册.md`](NuttX_上板操作手册.md)。

---

## 9. 相关文档

| 文档 | 内容 |
|---|---|
| [`NuttX_外设全开清单.md`](NuttX_外设全开清单.md) | 53 个节点、每外设开关与引脚、冲突处理 |
| [`NuttX_屏幕应用_使用说明.md`](NuttX_屏幕应用_使用说明.md) | 屏幕怎么用、传输、旋转、自检 |
| [`NuttX_面板卡死_结论与禁止项.md`](NuttX_面板卡死_结论与禁止项.md) | **屏"卡死"的正确结论、禁止项、v1.16 回退基线** |
| [`NuttX_屏幕驱动_字形残缺定位.md`](NuttX_屏幕驱动_字形残缺定位.md) | 字形被横切的根因与排查过程 |
| [`NuttX_上板操作手册.md`](NuttX_上板操作手册.md) | COM7 + DTR/RTS、烧录、环境搭建 |
| [`NuttX_底层一次性基线.md`](NuttX_底层一次性基线.md) | 固件里到底开了什么、为什么 |
| [`NuttX_HID文件通道.md`](NuttX_HID文件通道.md) | HID 类实现、延迟应答、帧协议 |
| [`NuttX_USBHID_RPFM_实测.md`](NuttX_USBHID_RPFM_实测.md) | HID 复合设备的实测记录与踩坑 |
| [`NuttX_板载灯与WS2812关闭.md`](NuttX_板载灯与WS2812关闭.md) | SIO 寄存器偏移的坑 |
