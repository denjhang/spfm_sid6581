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

窗口**最顶上有一排模式按钮**，这是唯一的模式入口：

```
 [模拟（本机）]  [投屏（连板子）]   当前：模拟 —— 屏幕和按键都在本机
```

| | 模拟模式 | 投屏模式 |
|---|---|---|
| 屏幕显示 | 本机跑的 oled_ui.c | 板子的实时画面 |
| 旋钮 / SW / 键盘 | 喂本机 | 通过 HID 发到板上 |
| 需要板子 | 不需要 | 需要 |
| 连不上时 | —— | **留在模拟模式**，按钮下面写红字原因 |

左栏只有"模式内的东西"：投屏那一块显示 frames/chunks/bad/half/fails/keys
和 Gets/poll 滑条，不再有 Connect 按钮 —— 以前同一件事有两个入口，
用户点了之后不知道自己在哪个模式。

`--hid` 启动参数等价于启动时按一下"投屏（连板子）"。

投屏模式下：
- 屏幕面板顶部横幅写 `[投屏模式 / 板子实时]`
- 右侧 StatusArea 显示 `frames / chunks / bad / half`
- `Gets/poll` 每轮向设备要几次 GET_REPORT（默认 8）

**注意**：投屏和命令通道共用同一个 GET_REPORT 配额。同时跑 `rpfm_fs` 传文件时
应该把 Gets/poll 调低或先切回模拟模式。

---

## 5. 上板实测（2026-12-04/05，v5 固件）

协议单元测试（`/tmp/hidtest.c`）：chunk_total = 54，54 chunk 拼回 2048 字节
byte-identical；只给 20/54 个正确判为不完整。

无头证据（`nuttx-build/tools/e2e_headless_pass.log`）：

```
RESULT: PASS - 35 帧（34 帧不同，5 张 PNG），bad=0，遥控 4/4 生效
    frames 35  chunks 1915  bad 0  half 0  fails 0  distinct 34
    [4000 ms] 发键 NEXT → [4203 ms] 画面已变
    [7000 ms] 发键 NEXT → [7563 ms] 画面已变
    [10000 ms] 发键 OK  → [10110 ms] 画面已变
    [14000 ms] 发键 BACK→ [14360 ms] 画面已变
```

GUI 自检（`OledSimulator.exe --autopilot`，报告
`nuttx-build/tools/autopilot_mode_pass.txt`）—— 9 步全 PASS，其中两步是
**点顶部按钮切模式**：

```
PASS  切到手动操作 (demo off)                     2.5 s
PASS  手动模式转一格旋钮                           2.0 s
PASS  切回自走演示 (demo on)                       2.5 s
PASS  按钮切到投屏 + 收帧 + 遥控 NEXT              6.0 s  ← 对应 step_03.png
PASS  按钮切回模拟 + 本机转一格                     3.0 s  ← 对应 step_04.png
PASS  按钮切到投屏 + 收帧 + 遥控 NEXT              6.0 s  ← 对应 step_05.png
PASS  按钮切回模拟 + 本机转一格                     3.0 s
PASS  手动模式转一格旋钮                           2.5 s
PASS  载入 DEMO.BIN 回放                           2.5 s
RESULT: PASS   (0 项失败)
```

每一步都从**后台缓冲回读**存一张 PNG（`step_00..08.png`，1/4 缩放）。
模式按钮的选中态可以直接从文件里读出来 —— 投屏那两张的绿色按钮像素
数为 4333，其余为 0；模拟那几张正好相反。

`nuttx-build/tools/shots/mode_sim.png` 和 `mode_mirror.png` 是同一窗口
两种模式的对照图。

### 上板踩到的六个真问题（六个都已在代码里修掉）

| 症状 | 真因 | 状态 |
|---|---|---|
| 主机收到的 chunk 永远拼不成帧（pushed 3.9 M、chunks_out 650） | `push_frame()` 逐 chunk 判满就丢最老的 → 环里全是半截帧 | 已修：整帧进或整帧不进 |
| `rpfm_fs ls` 卡 40 秒；镜像周期性断 5 秒 | `mirror` 每 500 ms 重写 `/MIRRORLOG`，xipfs 写一次擦一个 flash 块，XIP 取指停住 | 已修：日志改 `-l` 才开，默认完全不写 |
| 主机先满速拉 GET_REPORT、再另开一次 SET_REPORT | 两个控制传输并发 | 已修：按键只入队，采集线程串行发 |
| GUI 投屏只有 1.2 屏/s，像卡住 | Windows 默认 Sleep 粒度 15.6 ms，`Sleep(2)` 实睡 15.6 | 已修：Open 里 `timeBeginPeriod(1)`，配对 `timeEndPeriod` |
| **高频 GET_REPORT 打一段时间后板子 EP0 彻底不应答** | **主机侧节流条件写错**（`e10ea90`）：`if (k && (k & 15) == 0) Sleep(2)`，而一轮只取 8 次（`GetsPerPoll` 默认 8），`k` 永远到不了 16 —— **一次都没睡**，整轮 8 次背靠背打，下一轮紧接着又来。等于完全没有节流 | **已修**：改成每次取样前都 `Sleep(2)`。实测 GUI 在投屏模式连跑 5 分钟（含遥控注入）板子一直正常 |
| 设备真的楔死之后只能断电 | 见下一节，是固件侧的完成中断丢失；主机侧只能检测 | 主机侧 `Wedged()` 检测 + **远程救回工具 `hubcycle.exe`** |

**这条值得单独记一句**：这个 bug 藏在注释里。注释写着"每 16 次让一次，
54 次里只让 3 次"，听起来很讲究，但 `GetsPerPoll` 默认是 8，`k` 最多到 7，
条件恒假。读代码时只看了数字、没看取值域，于是"这里有节流"变成了
"这里一行都没执行"。**凡是写成 `(k & 15) == 0` 这类按计数触发的节流，
必须核对循环上界**。

### 楔死之后（固件侧仍有缺陷，但不再被 GUI 触发）

EP0 一旦真的楔死，`rp23xx_update_buffer_control()` 的注释里已经记录过
同类现象（"the lost completion stops all further buffer interrupts and TX
wedges"）。带节流的长时间 soak（`soak.exe 20000 1 2`，350 次/s）仍会在
一万多次之后楔一次，所以固件侧的缺陷是真的；但 GUI 现在按 e2e 验证过的
节奏跑，5 分钟连续投屏没有再撞到。

真正的修法是给 EP0 加超时自愈（定时重写 buffer control），
那才是固件改动，需要单独一次烧录 —— **这次没动固件**。

**远程救回（不用按复位键）的办法见 [`docs/板子卡死_远程复位办法.md`](板子卡死_远程复位办法.md)。**
2026-12-05 实测有效的是 `nuttx-build/tools/hubcycle.exe` —— 对 USB 端口
发 `IOCTL_USB_HUB_CYCLE_PORT`，真断 VBUS 重上电，等价于拔插一根线。
串口 `reboot` 和 HID `CMD_BOOTSEL` 在 EP0 全死时的实测都发不出去。

### 也曾踩过一次却没生效的坑

`rp23xx_ui_autostart.py` 开头有 `MARKER` 短路：树里已经打过标记时它整块
`return`，所以后来往同一段里加的"顺手起 mirror"**从来没进过产物**——
脚本打印 `already patched`，固件里却一条 mirror 都没有。现在拆成独立脚本
`rp23xx_mirror_autostart.py`（用自己的 marker），并在 `apply_hiddev.sh` 里
单独调用。

---

## 6. 遥控按键（主机 → 板上）

投屏是上行，按键是反向。两者共用同一个控制端点，但**绝不能并发**：
主机一边满速拉 GET_REPORT、一边另开一次 SET_REPORT，会把板子的 EP0 卡死
（实测之后只能重新上电）。

所以路径是这样：

```
 OledSimulator 左栏 Prev/Next/SW、或者键盘 ↑↓[] Enter
        │  MirrorHid::SendKey(key, kind)   ← 只入队，不碰设备
        ▼
 采集线程（同一个线程在发 GET_REPORT）
        │  两次取样之间把队列里的键写出去（SET_REPORT）
        ▼
 板端 rpfm_rxreport()   ← EP0 中断，读不了 GPIO、不能睡眠
        │  CMD_UI_KEY (0x38)，payload = 1 字节事件
        │  事件 = (kind << 4) | key
        ▼
 /dev/mirrorshm 的按键环（32 格，中断里 push）
        │
 oled_ui 主循环 remote_keys_pump()  ← 任务上下文，每轮抽干
        │  lm_ui_post(key, kind)
        ▼
 LUMEN —— 和本地编码器按键**完全同一个入口**，不是第二套 UI 逻辑
```

编码（`mirror_shm.h`）：key `0 PREV / 1 NEXT / 2 OK / 3 BACK`，
kind `0 PRESS / 1 LONG`，数值直接等于 `lm_key_t` / `lm_kind_t` 的顺序。

三档 SW 的判定放在**主机侧**（`input_panel.cpp`）：按下记时刻，松开时
`< 400 ms` 发 OK、`400–1200 ms` 发 BACK、按住超过 `1200 ms` 当场发
`BACK+LONG`（板子的"回主页"是按住即触发，不能等松开）。

`mirror` 不跑的时候按键环也是空的，按了没反应——这是对的：投屏关掉就
等于遥控也关掉，因为屏幕上看不到板上状态。

---

## 7. 串口那条路还留着

`mirror_client.cpp` + `mirror_proto.h`（2060 字节整帧包）没有删，仍然是左栏的
第二个区块。留着的原因是：

- 万一 HID 这条路在实机上出问题（比如 GET_REPORT 被 Windows 的 HID 栈限流），
  串口是验证过的协议（回环测试通过：前置 37 字节垃圾仍能重同步）；
- 串口那条发的是**旋转前的原始帧**，HID 那条发的是**旋转后的逻辑帧**——
  两条路互为交叉验证。
