# NuttX HID 文件通道：`rpfm_fs.exe` 怎么用、怎么实现的

日期：2026-12-01
固件：`nuttx-build/nuttx-usbnsh-all.uf2`，md5 **`9bda20a6dac66afef371fa1ee440a4e8`**

> **这份文件是「传文件走 HID」的权威说明。**
> 串口只发命令、看打印；拿串口灌二进制会把控制台写死，只能重烧恢复。

---

## 0. 为什么不能用串口传文件

实测事故（2026-12-01）：用 `dd if=/dev/console of=/mnt/xipfs/xxx bs=5392 count=1`
传一个 ELF，主机侧没传够字节，`dd` 就永远等不满 `bs*count`：

- `dd` 一直阻塞在 `read()`
- NSH 是在同一个 console 上读命令的，被 `dd` 抢走了
- 后续所有命令**只有本地回显**，`uname` / `ls` / `help` 全无输出
- 外观上和「板子死了」**完全一致**
- 唯一恢复办法：`rpfm_bootsel` + 重新烧 uf2

根因不是「串口慢」，而是**收发两侧没有流控、没有校验、没有超时退路**。
HID 通道有 CRC8 + seq 回显 + 延迟应答，这几个问题全都不存在。

---

## 1. 工具

`build/rpfm_fs.exe`（源码 `rp2350/tools/rpfm_fs.c` + `rpfm_link.c`）

```
usage:
  rpfm_fs ls [path]
  rpfm_fs put <local> <remote>
  rpfm_fs get <remote> <local>
  rpfm_fs rm <remote>
  rpfm_fs mkdir <remote>
  rpfm_fs stat <remote>
  rpfm_fs run <remote ELF>
```

实测速度 **35–37 KB/s**（5392 B 用 150 ms）。对几 KB 的 ELF 完全够。

---

## 2. 路径规则（最容易踩的一条）

板子上的 littlefs 卷就是 NuttX 的 `/`，等价于 `nsh>` 里的 `/mnt/xipfs`。

| 远程路径写法 | 结果 |
|---|---|
| `/oled_console` | ✅ 指向 `/mnt/xipfs/oled_console` |
| `/mnt/xipfs/oled_console` | ❌ `LFS_ERR_NOENT` |
| `oled_console`（相对） | 取决于 cwd，别用 |

本地路径在 **Git Bash** 里必须关掉 MSYS 的路径改写，否则 `/oled_console`
会被改成 `D:/Program Files/Git/oled_console`，报 `LFS_ERR_INVAL`：

```bash
export MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*'
./build/rpfm_fs.exe put nuttx-build/tmp/oled_console.elf /oled_console
```

**PowerShell 不做路径改写，不需要任何环境变量**（推荐）：

```powershell
.\build\rpfm_fs.exe put .\nuttx-build\tmp\oled_console.elf /oled_console
```

---

## 3. 典型流程

```powershell
# 1. 确认链路
.\build\rpfm_fs.exe ls /

# 2. 上传（同名会覆盖）
.\build\rpfm_fs.exe put .\nuttx-build\tmp\oled_console.elf /oled_console

# 3. 核对大小
.\build\rpfm_fs.exe stat /oled_console
#   file  5392 bytes

# 4. 运行
.\build\rpfm_fs.exe run /oled_console
```

`run` **只负责启动，不转发 stdout**。要看打印去 COM7：

```
nsh> /mnt/xipfs/oled_console
oled_console: rot=0 lines=23 shown=16
```

---

## 4. 板子看起来死了怎么办

**顺序很重要，不要一上来就重烧：**

```
1. .\build\rpfm_fs.exe ls /
   ├─ 有回应  → 板子活着，控制台被某个命令挂住了（多半是 dd）
   │             解法：Ctrl-C；不行就 rpfm_bootsel + 重烧
   └─ 没回应  → 2.
2. .\build\hidbench.exe 1
   ├─ 有帧率  → HID 通，但文件服务线程卡住
   └─ 没回应  → 3.
3. .\build\rpfm_bootsel.exe     → 进 BOOTSEL 盘，重烧 uf2
```

`hidbench.exe` 只测 RPFM 帧链路，不依赖文件服务线程，所以它能区分
「USB 挂了」和「文件线程挂了」。

---

## 5. 实现要点（改的时候看这里）

板级实现 `boards/arm/rp23xx/common/src/rp23xx_fscmd.c`（~860 行）。

### 5.1 延迟应答：挂住 EP0，不是轮询

HID 的下行全部走 **EP0 的 `SET_REPORT`**（配置里只有一个 IN 端点，见
[`NuttX_USBHID_RPFM_实测.md`](NuttX_USBHID_RPFM_实测.md) §1.1）。
所以一次 `CMD_FS_WRITE` 的控制传输可以**不立刻提交**，等工作线程处理完再提交。

这个机制是从 `drivers/usbdev/usbmsc.c` 的 `usbmsc_deferredresponse()` 抄的。

**不要改成「设备回'还没好'、主机轮询」**——第一次就是这么写的，`ls` 通、
`put` 必死。挂住 EP0 之后一次通过。

### 5.2 写盘合并：不能每条 WRITE 都落盘

QSPI flash 每写一次都慢。按 100 ms 合并一批，实测播放/其他任务不被打断。

### 5.3 为什么必须有工作线程

xipfs/littlefs 的写路径会阻塞，不能在 USB 中断上下文里做。
所有 `CMD_FS_*` 都是「投递给工作线程 → 挂住 EP0 → 工作线程做完 → 提交」。

---

## 6. 帧协议速查

| 项 | 值 |
|---|---|
| 帧头 | `0x52 0x50`（"RP"） |
| 长度/序号/CRC8 | 见 `rp2350/tools/rpfm_link.h` |
| 上行 | 事件环（`CMD_SID_EVENTS` 等） |
| 下行 | `SET_REPORT`，每帧 ≤ 64 B 有效载荷 |
| 深度 | 8191 事件（`qprobe` 实测） |
| 帧率 | 5355 帧/s（`hidbench 2`），fails=0 |

`rpfm_link.c` 用 **seq 回显** 检测「另一个进程抢了 HID 回执」。
Windows 允许几个进程同时打开同一个 HID collection，
`HidD_GetInputReport()` 只会把回执给先问的那个。
**所以不要并发跑两个 HID 工具。**

---

## 7. 主机工具源码在哪

| 工具 | 源码 | 说明 |
|---|---|---|
| `rpfm_fs.exe` | `rp2350/tools/rpfm_fs.c` | 文件传输 + 远程执行 |
| `rpfm_bootsel.exe` | `rp2350/tools/rpfm_bootsel.c` | 免按键进 BOOTSEL |
| `hidbench.exe` | `rp2350/tools/hidbench.c` | 帧率上限 |
| `qprobe.exe` | `rp2350/tools/qprobe.c` | 事件环水位/反压 |
| 共用链路层 | `rp2350/tools/rpfm_link.{c,h}` | 枚举 HID、收发帧、CRC、seq |

重编：

```bash
bash rp2350/scripts/build_host.sh      # 先编共享目标文件
bash rp2350/scripts/build_probes.sh    # 再编各工具
```

依赖 `-lsetupapi -lhid`（Windows 自带），编译器是 msys64 的 mingw64 gcc。
