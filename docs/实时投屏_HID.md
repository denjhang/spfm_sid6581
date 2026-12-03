# 实时投屏：HID 上行（推荐）与串口（兜底）

> 2026-12-04。用户问「走 HID 数据回来速度不是更快吗？怎么非得 CDC？」
> —— 确实更快，而且这个板子上 HID **已经枚举好了**。所以现在 HID 是主路径，
> CDC 降为兜底。

---

## 0. 为什么 HID 更好（用实测数说话）

| | HID 上行 | CDC 串口 |
|---|---|---|
| 是否已存在 | **是**（VID 2E8A / PID 1090 / MI_02，已经枚举） | 否，当前配置里只有一个 CDC 且被 `CONFIG_CDCACM_CONSOLE=y` 占作控制台 |
| 要不要改内核配置 | 不要 | 要（开第二路 CDC） |
| 要不要重烧 | 只要部署两个 ELF | 要重烧固件 |
| 实测吞吐 | **2989 次 GET_REPORT/s**（每次 64 B） | ~150 KB/s（主机侧逐块 write 是瓶颈） |
| 速度上限 | 54 次凑一帧 ⇒ **55 屏/s** | 5.6 屏/s（115200）/ 45 屏/s（921600） |

实测出处：`docs/NuttX_USBHID_RPFM_实测.md` §4.2 ——
`with GetInputReport on every frame: 2989 frames/s`。

**结论：HID 既快又不用动固件，所以它当主路径。**

---

## 1. 架构：为什么投屏是一个独立 ELF

用户要求「做成一个 elf 程序，可以打开或者关闭」。这个要求同时解决了一个技术问题：

```
 oled_ui.elf  ──写 frame[] ──┐
                              ├─→ /dev/mirrorshm（共享内存，内核注册）
 mirror.elf   ──读 frame[]──┘        ↑
     │                               │ 直接读指针
     └──切 54 个 chunk 推进 ring[] ──→ rpfm_getreport()（EP0 中断）
                                              │
                                        GET_REPORT(Input) 64 B
                                              ↓
                                        Windows / OledSimulator.exe
```

**关键点：`rpfm_getreport()` 跑在 EP0 SETUP 中断里**（见 `drivers/usbdev/hiddev.h`
的注释），中断里不能 open/read、不能拿睡眠锁。所以 HID 上行这一侧**只能读内存**。

于是：

| 谁 | 干什么 | 为什么是它 |
|---|---|---|
| `oled_ui.elf` | 每帧把 2048 字节帧拷进 shm | 它本来就有帧，`port_flush` 里加一句 |
| `mirror.elf` | 读 shm 的帧，切 54 个 chunk 推进 ring | **可开关**，不跑 = 投屏关闭 |
| `rpfm_getreport()` | 从 ring 弹一个 chunk 塞进报告 20..63 | 只有它能回答 GET_REPORT |
| `/dev/mirrorshm` | 让两个 ELF 拿到同一个指针 | `CONFIG_BUILD_FLAT=y`，内核和 app 共用地址空间 |

关掉投屏 = `kill` 掉 mirror.elf，或干脆不跑它。此时 `consumer_run == 0`，
getreport 不往外弹任何 chunk，主机看到报告 20..63 全是 0（没有魔数）就知道没开。

---

## 2. 报告字节分布

RPFM 的每帧报告 64 字节，前 20 个已经被占满：

```
 0      ack_seq
 1      status
 2..3   buf_level
 4..7   tick
 8..11  文件传输回执 magic（空闲时必须清零）
 12..15 writes 计数
 16..19 dropped 计数
 20..63 ← 投屏用这 44 字节
```

投屏 chunk 布局（`mirror_hid_proto.h`）：

```
20  'M'
21  'R'
22  frame_seq     帧号低 8 位
23  chunk_idx     0..53
24  chunk_total   54
25  chunk_len     1..38（最后一包 34）
26..63 data
```

一帧 2048 字节 ⇒ **54 个 chunk**（53×38 + 34）。

---

## 3. 板端部署（不用重烧固件，只要换 ELF）

前提：当前固件已经带 `CONFIG_USBHIDDEV` + `CONFIG_USBHIDDEV_COMPOSITE`
（`nuttx-usbnsh-fs.config` / v113 / v114 都有）。

但 `mirror_shm.c`（/dev/mirrorshm 驱动）和 `rp23xx_hidrpfm.c` 的投屏分支
**是内核侧的**，需要重烧**一次**。这一步之后，投屏的开关就完全在 ELF 层了。

```bash
# 1. 打内核补丁（一次）+ 重烧
bash nuttx-build/apply_hiddev.sh --build

# 2. 部署两个 ELF（之后每次改都只走这一步）
.\build\rpfm_fs.exe put nuttx-build\tmp\oled_ui.elf /APPS/OLED_UI.ELF
.\build\rpfm_fs.exe put nuttx-build\tmp\mirror.elf  /APPS/MIRROR.ELF

# 3. 跑
nsh> run /APPS/OLED_UI.ELF &
nsh> run /APPS/MIRROR.ELF &
```

关掉投屏：

```
nsh> kill <mirror 的 pid>          # 或者根本不起它
```

---

## 4. PC 端

左栏 **Live Mirror** 卡片，第一个按钮就是 **Connect HID (2E8A:1090)**。

连上之后：
- 屏幕面板显示板子实时画面（点对点整数倍放大）
- 右侧 StatusArea 显示 `frames / chunks / bad / half`
- `Gets/poll` 滑条：每帧向设备要几次 GET_REPORT
  - 8 次/帧(60fps) ⇒ 约 9 屏/s
  - 16 次 ⇒ 约 18 屏/s
  - 54 次 ⇒ 约 55 屏/s，但会挤占 `rpfm_fs` / `rpfm_sid` 的命令通道

**注意**：投屏和命令通道共用同一个 GET_REPORT 配额。同时跑 `rpfm_fs` 传文件时
应该把 Gets/poll 调低或先断开。

---

## 5. 已验证 / 未验证

### 已验证

```
协议单元测试（/tmp/hidtest.c）：
  chunk_total = 54
  板上切 54 个 chunk → PC 端拼回 2048 字节 → **byte-identical**
  只给 20/54 个 chunk → 正确判定为不完整（不拿半帧去显示）

板端编译检查（arm-none-eabi-gcc -fsyntax-only，在 WSL 里跑）：
  mirror_shm.c        通过
  rp23xx_hidrpfm.c    通过（含投屏分支）
  apps/mirror/mirror.c 通过
  apps/oled_ui/oled_ui.c 通过（含 mirror_publish）

PC 端全量构建 23.7 秒，exe 2.2 MB
```

### 未验证（需要板子）

- **没烧过、没实机跑过**。`mirror_shm.c` 的注册、`MIRRORIOC_GETBUF` 的指针传递、
  `mirror.elf` 的 launch，都只做了编译检查和逻辑单测。
- 第一次上板最可能的问题是 `_IOC` 的编号撞车。当前用的是
  `_IOC(0x4D << 8, 1)`，magic 0x4D。如果撞了，换个 magic 即可。
- `mirror.elf` 轮询间隔 10 ms，真实面板帧率取决于 `lm_ui_tick` 的刷新频率；
  如果发现同一帧被重复推多次，可以在 `push_frame` 前面加个 hash 比较。

---

## 6. 串口那条路还留着

`mirror_client.cpp` + `mirror_proto.h`（2060 字节整帧包）没有删，仍然是左栏的
第二个区块。留着的原因是：

- 万一 HID 这条路在实机上出问题（比如 GET_REPORT 被 Windows 的 HID 栈限流），
  串口是验证过的协议（回环测试通过：前置 37 字节垃圾仍能重同步）；
- 串口那条发的是**旋转前的原始帧**，HID 那条发的是**旋转后的逻辑帧**——
  两条路互为交叉验证。
