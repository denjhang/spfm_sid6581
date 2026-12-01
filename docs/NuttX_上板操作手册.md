# NuttX 上板操作手册 —— 端口、串口、烧录、当前固件

> 这份文件存在的唯一理由：**每次会话压缩后，不要再用一小时重新发现这些事。**
> 所有数字都是 2026-12-01 在真板子上量到的，不是推测。
>
> 板子：RP2350A / Pico 2 / 16 MB Boya BY25Q128AS
> 当前固件：`nuttx-build/nuttx-usbnsh-all.uf2`（640,512 B，
> md5 `9bda20a6dac66afef371fa1ee440a4e8`，全外设版，53 个设备节点）
>
> **传文件只走 HID（`build\rpfm_fs.exe`），禁止用串口 `dd`。**
> 串口只发命令、看打印；拿它灌二进制会把控制台写死，只能重新烧录恢复。

---

## 1. 端口：什么固件对应什么 COM

| 固件 | VID:PID | 端口 | 说明 |
|---|---|---|---|
| NuttX 复合设备（USBNSH + HID） | `2E8A:1090` | **COM7** | CDC 控制台；HID 供 `rpfm_fs.exe` 用 |
| 裸机 v1.9（`rpfm_sid_player.uf2`） | `2E8A:1090` | **COM5** | 没有 CDC 控制台，这个口是别的用途 |

**换固件后端口号会变，永远先列一遍：**

```powershell
python -c "import serial.tools.list_ports as lp; [print(p.device, hex(p.vid), hex(p.pid), p.description) for p in lp.comports()]"
```

本机 Python 是 `C:\Python315\python.exe`（`D:\Python312` 不存在）。

---

## 2. ⚠️ 串口必须拉 DTR 和 RTS，否则看起来像死机

**这是最容易浪费一小时的坑。** NuttX 的 CDC-ACM 在没有被"打开"（DTR/RTS
置位）时，读方向不发送任何数据。表现是：发命令有本地回显，但一个字节的
输出都收不到 —— 和板子死机的症状一模一样。

```python
import serial, time
s = serial.Serial('COM7', 115200, timeout=0.3)
s.dtr = True            # ← 少了这两行，只会收到本地回显
s.rts = True            # ←
time.sleep(0.5); s.reset_input_buffer()
s.write(b'\r'); time.sleep(1.5)
print(s.read(8192).decode('utf8', 'replace'))     # → "\r\nNuttShell (NSH)\r\nnsh> "
s.write(b'ps\r'); time.sleep(3.0)
print(s.read(8192).decode('utf8', 'replace'))
```

注意 pyserial 的 `echo` 是**主机本地**产生的，不代表板子收到了任何东西。

---

## 3. 板子活着没有 —— 三条独立判据

不要看灯。**当前这版固件故意不点亮板载 LED**（见 §5），灯暗是正常的。

```powershell
# 判据 1：HID 文件通道
.\build\rpfm_fs.exe ls /
# 期望：11 个文件（rb spd bb aa h2 runme hello.elf hh t36 src.txt dst.txt）

# 判据 2：NSH 进程表（要拉 DTR/RTS）
ps
# 心跳线程在时是：usbguard / fscmd / heartbeat / nsh_main（TID 4 是 heartbeat）
# 当前这版：      usbguard / fscmd / nsh_main（TID 4 是 nsh）

# 判据 3：编译时间戳
uname -a
# → NuttX 0.0.0 eb20f8d5-dirty Dec  1 2026 01:31:54 arm raspberrypi-pico-2
```

`df` 也应正常：

```
  Block    Number
  Size     Blocks       Used   Available Mounted on
  4096       3962         18        3944 /mnt/xipfs
```

---

## 4. 烧录：BOOTSEL → 复制 → 盘符消失 = 成功

盘符靠 `INFO_UF2.TXT` 认，不看卷标：

```bash
for d in d e f g h i j k l m n o p q r s t u v w x y z; do
    [ -f "/$d/INFO_UF2.TXT" ] && echo "$d" && cat "/$d/INFO_UF2.TXT"
done
```

进 BOOTSEL 不用按按钮（固件处理 `CMD_BOOTSEL` 0x20）：

```powershell
.\rp2350\tools\rpfm_bootsel.exe
```

**两个必须记住的现象：**

1. **`cp x.uf2 /h/` 之后盘符立刻消失，`ls /h/*.uf2` 报"找不到文件" ——
   那是烧录成功的标志，不是失败。** 板子收到完整 uf2 就重启了。
2. **WSL 往 `/mnt/h` 写会失败**（`cp: cannot create regular file
   '/mnt/h/xxx.uf2': No such file or directory`）。必须从 Windows 侧
   （Git Bash 或 PowerShell）`cp`。先 `cp` 到 `nuttx-build/` 再发出去。

---

## 5. 当前固件为什么灯不闪

2026-12-01 按要求把心跳线程停掉了（刺眼）。改动只有一处，在
`boards/arm/rp23xx/common/src/rp23xx_common_bringup.c`：

```c
#ifdef BOARD_GPIO_LED_PIN
  /* Heartbeat thread not started: the LED is distracting.  The thread
   * itself remains built and callable from NSH if it is wanted again.
   */
#endif
```

`rp23xx_heartbeat.c` 仍然编进固件、`rp23xx_heartbeat_start()` 仍然存在，
只是没人调。

### 5.1 为什么 `kill` 杀不掉它（如果哪天又开起来了）

`rp23xx_heartbeat_thread()` 是 `for (;;) { ... usleep(500000); }`，
不检查任何退出条件、没注册信号处理。NuttX 的 `kill 4` / `kill -9 4`
只投递信号，线程忽略掉，于是它继续跑。

**正确做法从一开始就不是"编一版新的"，而是：**

- 打开 `CONFIG_DEV_GPIO=y`，然后 NSH 一条命令关灯：
  `gpio -o 25 -w 0`（Pico 2 板载 LED = GPIO25）
- 或者给线程留一个停止接口

**当前 `.config` 里 `CONFIG_DEV_GPIO` 是关的**，所以现在没有这条路。
要真正实现"关灯零编译"，需要一次烧录把 `CONFIG_DEV_GPIO` 打开 ——
之后所有 GPIO 操作都不再动固件。

### 5.2 编译耗时（实测）

| 改什么 | 命令 | 耗时 |
|---|---|---|
| 板级文件（如 bringup） | `make -j8` 增量 + 链 + 转 uf2 | **≈ 45 秒** |
| 裸机 `rp2350/src/main.c` | `cmake --build build -j8` | ≈ 21 秒 |

WSL 构建要先落盘成脚本再 `bash` 调，PATH 必须写死在脚本里（
Windows 带括号的 PATH 会打断 WSL 的 bash）：

```bash
#!/bin/bash
set -e
export PATH=/home/administrator/picotool/build:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
cd /home/administrator/nuttx-ws/nuttx
make -j8 2>&1 | tail -20
ls -l nuttx.uf2 && md5sum nuttx.uf2
```

调用侧：

```bash
wsl -d Ubuntu-24.04 bash -c 'bash /mnt/e/.../nuttx-build/tmp/rebuild.sh'
```

---

## 6. 主线上还缺哪些开关（要查/要用就得先烧一次）

当前 `nuttx-build/nuttx-usbnsh-hb.config` 里的状态：

| 开关 | 状态 | 影响 |
|---|---|---|
| `CONFIG_DEV_GPIO` | **关** | 没有 `/dev/gpio`，NSH 没 `gpio` 命令，关灯/点灯必须改固件 |
| `CONFIG_SYSTEM_XIPFS` | **关** | 没有 `nuttx-xipfs` 命令，查不了卷的碎片分布 |
| `CONFIG_RP23XX_I2C` / `I2C0` | **关** | 屏幕（SH1107 @ 0x78，SDA=GPIO20 / SCL=GPIO17）用不了 |
| `CONFIG_RP23XX_SPI` | 关 | — |
| `CONFIG_RP23XX_UART0/1` | 关 | — |
| `CONFIG_RP23XX_FLASH_MTD` | **开**（offset `0x80000`，size `0xF80000`） | xipfs 的介质 |
| `CONFIG_FS_XIPFS` | **开** | 文件系统 |
| `CONFIG_SMP` / `CONFIG_NCPUS=1` | 单核 | `rp23xx_flash_run()` 的 `enter_critical_section()` 会关掉所有中断几十 ms |

**查碎片的正路（需要先打开 `CONFIG_SYSTEM_XIPFS`）：**

```
nsh> nuttx-xipfs -n /mnt/xipfs
```

`-n` 是 dry-run：只报告已用块、最大连续空闲段、空闲段个数，不搬数据。
`nuttx-xipfs`（不带 `-n`）才会真的整理，`-t <ms>` 设时间预算。

---

## 7. 文件传输速度（v1.3 实测，写侧回退未查清）

| | v1.2 | v1.3 |
|---|---|---|
| 1 MB 上传 | 12,598 ms（81 KB/s） | 19,066–20,037 ms（**54 KB/s**） |
| 1 MB 下载 | 10,987 ms（93 KB/s） | 9,640 ms（106 KB/s） |
| 64 KB 上传 | 817 ms（78 KB/s） | 1,175–1,195 ms（54 KB/s） |

写侧掉了约 1/3、读侧反而变快。**推测**是 xipfs 卷的碎片/空洞状态变化
（写要擦、读是纯 XIP memcpy 不受影响），**没测过**。要判定必须：

1. 打开 `CONFIG_SYSTEM_XIPFS`，`nuttx-xipfs -n` 看空闲块分布；
2. 在干净卷上重跑同一组 `put`。

这两步都要先烧一次固件，所以单独排期，不要混在别的改动里。

---

## 8. 相关文档

- `docs/NuttX_底层一次性基线.md` —— **现行固件 `nuttx-usbnsh-all.uf2`**：
  一次性开好 GPIO/I2C/WS2812/ELF，之后不再动底层
- `docs/NuttX_USBHID_RPFM_实测.md` —— HID 设备类实现、延迟应答、看门狗
- `docs/NuttX_ELF热加载_实测.md` —— `exec()` 走内核符号表的经过
- `docs/平台化_Flash卷与热加载.md` —— xipfs / littlefs 的分区与取舍
- `docs/外设扩展_SD_屏_触摸.md` —— 屏幕规划

---

## 9. 固件对照表（别烧错版本）

| 文件 | md5 | 有什么 |
|---|---|---|
| `nuttx-build/nuttx-usbnsh-all.uf2` | `9bda20a6…` | **现行**：53 个设备节点全开，无心跳灯 |
| `nuttx-build/nuttx-usbnsh-nohb.uf2` | `37d2c51e…` | 上一版，只有 GPIO/I2C/WS2812/ELF，12 个节点 |
| `backup/uf2/nuttx-v1.3-heartbeat.uf2` | `4dc10628…` | 有心跳灯，无 GPIO 设备 |
| `backup/uf2/rp2350-baremetal-v1.9.uf2` | — | 裸机，能播 SID，不能热加载 |

