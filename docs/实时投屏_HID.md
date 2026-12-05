# 实时投屏：HID 上行（推荐）与串口（兜底）

> 2026-12-04。用户问「走 HID 数据回来速度不是更快吗？怎么非得 CDC？」
> —— 确实更快，而且这个板子上 HID **已经枚举好了**。所以现在 HID 是主路径，
> CDC 降为兜底。
>
> **2026-12-05 更新（v1.15）：HID 上行已经从 EP0 控制传输搬到中断 IN。**
> 旧版每秒几百次 `GET_REPORT` 会在 4.5k~26k 次之后把板子的 EP0 打停摆
> （用户看到的就是"只能操作 5 秒"）。现在数据走中断 IN 连续流，EP0 只
> 承担低频的 SET/GET。定性过程、改法与全部实测数字见
> [`docs/投屏卡死_自动恢复.md`](投屏卡死_自动恢复.md) §9。

---

## 0. 为什么 HID 更好（用实测数说话）

| | HID 上行 | CDC 串口 |
|---|---|---|
| 是否已存在 | **是**（VID 2E8A / PID 1090 / MI_02，已经枚举） | 否，当前配置里只有一个 CDC 且被 `CONFIG_CDCACM_CONSOLE=y` 占作控制台 |
| 要不要改内核配置 | 不要 | 要（开第二路 CDC） |
| 要不要重烧 | v1.15 起固件要带 `stream()` 回调（换一次即可） | 要重烧固件 |
| 实测吞吐 | **1000 份/s**（中断 IN，bInterval = 1 ms） | ~150 KB/s（主机侧逐块 write 是瓶颈） |
| 速度上限 | 54 份凑一帧 ⇒ **18.5 屏/s** | 5.6 屏/s（115200）/ 45 屏/s（921600） |
| 长时间稳定性 | **300 秒 0 失败、0 次自愈** | 未做长测 |

历史数据（v1.14 及之前）：`2989 次 GET_REPORT/s`，出处
`docs/NuttX_USBHID_RPFM_实测.md` §4.2。**那个吞吐是真的，但它把 EP0 打死了**
—— 数字好看不代表能用。定性实验见 §9：只发 GET 也会在 26,426 次 / 92 秒卡住。

**结论：HID 既快又不用动固件，所以它当主路径。**

---

## 1. 架构：为什么投屏是一个独立 ELF

用户要求「做成一个 elf 程序，可以打开或者关闭」。这个要求同时解决了一个技术问题：

```
 oled_ui.elf  ──写 frame[] ──┐
                              ├─→ /dev/mirrorshm（共享内存，内核注册）
 mirror.elf   ──读 frame[]──┘        ↑
     │                               │ 直接读指针
     └──切 54 个 chunk 推进 ring[] ──→ rpfm_stream()（中断 IN 完成回调）
                                              │
                                       中断 IN，1000 份/s，64 B/份
                                              ↓
                                        Windows / OledSimulator.exe
```

**关键点：`rpfm_stream()` 跑在中断 IN 的完成回调里**，同样是中断上下文，
不能 open/read、不能拿睡眠锁，所以 HID 上行这一侧**只能读内存**。

v1.14 之前这条线走的是 `rpfm_getreport()`（EP0 SETUP 中断）—— 那正是
"只能操作 5 秒"的来源。现在 EP0 只保留给命令和文件回执。

于是：

| 谁 | 干什么 | 为什么是它 |
|---|---|---|
| `oled_ui.elf` | 每帧把 2048 字节帧拷进 shm | 它本来就有帧，`port_flush` 里加一句 |
| `mirror.elf` | 读 shm 的帧，切 54 个 chunk 推进 ring | **可开关**，不跑 = 投屏关闭 |
| `rpfm_stream()` | 从 ring 弹一个 chunk 塞进报告 20..63 | 中断 IN 的节拍来源 |
| `rpfm_getreport()` | 命令 + 文件回执（不碰 chunk） | EP0，频率极低 |
| `/dev/mirrorshm` | 让两个 ELF 拿到同一个指针 | `CONFIG_BUILD_FLAT=y`，内核和 app 共用地址空间 |

关掉投屏 = `kill` 掉 mirror.elf，或干脆不跑它。此时 `consumer_run == 0`，
`rpfm_stream()` 弹不到 chunk，只发状态头；主机看到报告 20..63 全是 0
（没有魔数）就知道没开。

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

## 3. 板端部署

前提：固件带 `CONFIG_USBHIDDEV` + `CONFIG_USBHIDDEV_COMPOSITE`。

**v1.15 起必须重烧一次固件**：`stream()` 这个回调、`bInterval=1`、以及中断
IN 的 request 分配全在 `drivers/usbdev/hiddev.c` 里，ELF 热加载够不着。
换上之后的固件 uf2 md5 是 `8deeb9077775eb5a25692770d94d7e94`。

固件换好之后，投屏的开关就完全在 ELF 层了 —— 改 `mirror.elf` 只需要 put：

```bash
# 1. 固件（v1.15 起带中断 IN 上行）+ 重烧
bash nuttx-build/apply_hiddev.sh --build

# 2. 部署 ELF（之后每次改都只走这一步）
MSYS2_ARG_CONV_EXCL="*" .\build\rpfm_fs.exe put "E:/.../oled_ui" /oled_ui
MSYS2_ARG_CONV_EXCL="*" .\build\rpfm_fs.exe put "E:/.../mirror"  /mirror

# 3. 重启板子（自动启动脚本会把这两个拉起来），或手工
nsh> run /oled_ui &
nsh> run /mirror &
```

> `rpfm_fs` 的本地路径要写 **Windows 形式**（`E:/...`）；`/e/...` 会被
> MSYS2 的路径转换吃掉。远端是 `/`（littlefs 的根），不是 `/mnt/xipfs`。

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
- 状态行里有 `INTR` 或 `EP0` 两个字样：前者表示走中断 IN（新固件），
  后者表示退回了 `HidD_GetInputReport`（老固件）
- `Gets/poll` **只在 EP0 模式下有意义**（默认 8）。中断 IN 模式下这个滑条
  不起作用 —— 节奏由设备的 `bInterval` 决定

**注意**：中断 IN 模式下投屏和命令通道已经彻底分开（数据走 IN 端点，
命令走 EP0），所以同时跑 `rpfm_fs` 传文件不再需要把 Gets/poll 调低 ——
实测 `intrsoak` 里每秒一次 EP0 GET 与 1000 份/s 的中断流并行 300 秒无冲突。
EP0 模式下仍然要小心。

---

## 5. 上板实测

### v1.15（2026-12-05，中断 IN 上行）

| 工具 | 场景 | 结果 |
|---|---|---|
| `intrprobe 20` | 纯中断 IN | 1000 份/s，369 帧 / 20 s = **18.5 屏/s**，0 错误 |
| `intrsoak 300` | 中断 IN + 每 600 ms 一对 SET + 每秒一次 GET | **300 秒不楔**：4,204 帧、885 SET 全成功、300 GET 全成功、最长等待 16 ms |
| `libsoak 300` | GUI 真实的 `mirror_hid.cpp` | 1,809 帧、bad=0、fails=0、**recoveries=0**、最大停顿 704 ms |
| `cyclefile 12` | 反复切模式 | 12 轮全 OK，每轮 frames≥2，`close=0 ms` |
| `swprobe` | 长按进度条 | 基线 0 → 按住 64 → 松开 0 |
| `keylat` | 按键→画面 | 20/20 有变化，中位 0 ms，最大 63 ms |
| `autopilot` | 全流程 | PASS ×3 |

对照 v1.14（同一台机器、同样节奏）：约 5 秒就停摆。

### v1.14 及之前（2026-12-04/05，v5 固件）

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

### EP0 楔死：v1.15 已根治

上面那张表最后两行说的是 v1.14 的状态。**v1.15 把上行搬到了中断 IN，
问题不存在了**：EP0 只承载低频的 SET_REPORT（每 600 ms 一次）和偶尔的
GET_REPORT（命令/文件回执），累计量从"每秒几百次"降到"每分钟几十次"。

定性实验（决定性的一条）：把 `mirror.elf` 删掉、让 chunk 环恒空，
**纯 GET_REPORT 照样在 26,426 次 / 92 秒楔住**；反过来 20 次/s 能跑满
300 秒。所以那不是"数据太多"，是控制传输本身的量。完整过程见
[`docs/投屏卡死_自动恢复.md`](投屏卡死_自动恢复.md) §9。

实测：`intrsoak 300` 里 885 个 SET + 300 个 GET 全部成功，0 失败；
`libsoak 300` 的 `recoveries=0` —— 端口复位那条兜底路径一次都没用上。
兜底机制本身保留着（设备真的抽风时仍会自动恢复），只是不再需要它
来兜这个特定的 bug。

**远程救回（不用按复位键）的办法仍见 [`docs/板子卡死_远程复位办法.md`](板子卡死_远程复位办法.md)。**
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

投屏是上行，按键是反向。

v1.15 起两者已经不在同一个端点上：数据走**中断 IN**，按键走 **EP0 的
SET_REPORT**。但按键**仍然只入队、由采集线程串行发**，原因不是投屏，
而是 EP0 上两个控制传输（SET + GET）并发本身就会把端点打停摆 ——
`rpfm_fs` 恰好也在用 EP0。

所以路径是这样：

```
 OledSimulator 左栏 Prev/Next/SW、或者键盘 ↑↓[] Enter
        │  MirrorHid::SendKey(key, kind)   ← 只入队，不碰设备
        ▼
 采集线程（同一个线程在收中断 IN）
        │  两次读之间把队列里的键写出去（SET_REPORT，EP0）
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

- 万一 HID 这条路在实机上出问题，串口是验证过的协议（回环测试通过：
  前置 37 字节垃圾仍能重同步）；
- 串口那条发的是**旋转前的原始帧**，HID 那条发的是**旋转后的逻辑帧**——
  两条路互为交叉验证。

---

## 8. v1.15 的实现要点（下次改这里先看）

### 三处必须一起改

1. `hiddev_desc.c` 的 `HIDDEV_BINTERVAL` **和** `hiddev.c` 里
   `hiddev_epconfigure()` 硬编码的 `epdesc.interval = 5`。只改一处不生效
   —— 端点描述符是 `epconfigure()` 现场拼的，它会盖掉宏。
2. `ops` 表新增 `stream()`，并且**不要复用 `getreport()`**：后者顺带处理
   文件传输回执，1000 次/s 调它会把回执卷进连续流里，`rpfm_fs` 丢命令。
3. `rpfm_stream()` **永远返回 64**（空拍也发只有状态头的报告）。返回 0
   会让端点空一拍，而节拍来自完成回调 —— 没有人再来续，上行永久停住。

### 主机侧那个 65 字节

```
ReadFile(hr, buf, 65, ...)      // 正确
ReadFile(hr, buf, 64, ...)      // ERROR_INVALID_USER_BUFFER (1784)
```

HID 的 `InputReportByteLength` 含 1 字节 report ID，请求长度必须正好等于它。
现象是"固件明明在推，GUI 一帧都不显示"，非常容易误判成固件问题。

### 老固件自动退回

`fetch_report()` 先试中断 IN；连续 8 拍（8×200 ms）一个字节都没有，就判定
这块板子的端点没被武装，切到 `HidD_GetInputReport`。状态栏会显示当前走
`INTR` 还是 `EP0`，`oled_sim.log` 里也有一行 `uplink:` 记录切换时刻。

### 验收工具

```bash
# 只测中断 IN 本身
nuttx-build/tools/intrprobe.exe 20

# 中断 IN + 遥控 SET + 低频 GET，判据是 0 失败
nuttx-build/tools/intrsoak.exe 300

# GUI 真实代码的长时间压测（看 recoveries 是否为 0）
nuttx-build/tools/libsoak.exe 300 60
```

前两个直接 `gcc -O1 -o xxx.exe xxx.c -lhid -lsetupapi -lwinmm`；`libsoak`
走 `bash nuttx-build/tools/build_probe.sh`。
