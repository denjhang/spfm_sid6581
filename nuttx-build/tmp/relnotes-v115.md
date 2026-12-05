# NuttX on RP2350 v1.15：投屏不再"只能操作 5 秒"

v1.14 的真实边界写在发布说明里：**连续只能操作约 5 秒**，之后板子的 EP0
停摆，主机自动做一次 USB 端口复位，3~17 秒后画面自己回来。

这一版把那件事**根治了**。同样一台机器、同样的操作节奏：300 秒连续跑，
4,204 帧画面、885 次遥控下行、300 次文件通道访问，**零失败、零自愈**。

## 一、定性：卡的不是数据，是 EP0 本身

先要把"卡死"这个词拆开。把变量一个一个摘掉的结果：

| 实验 | 结果 |
|---|---|
| 只发 GET_REPORT，342 次/s | 卡在 26,426 次 / 92 秒 |
| 只发 GET_REPORT，92 次/s | 卡在 4,478 次 / 63 秒 |
| 只发 GET_REPORT，20 次/s | 5,908 次跑满 300 秒，不卡 |
| **把 `mirror` 删掉**让 chunk 环恒空，照样高速 GET | **一样卡** |

最后一条是决定性的：跟投屏数据无关、跟遥控 SET_REPORT 无关，是 **EP0
控制传输的累计量**。`rp23xx_usbdev.c` 已经逐行和上游比过，是原样代码。

## 二、改法：让那个"配了但从来没武装过"的端点干活

`drivers/usbdev/hiddev.c` 开头的注释自己就写着：

> The interrupt IN endpoint is configured but never armed: nothing is pushed,
> so the host never has to guess whether a transfer is outstanding.

现在让它自时钟地转起来：

```
SET_CONFIGURATION
    → 向 ops->stream() 要一份 64 字节报告 → EP_SUBMIT
完成回调（主机每 bInterval 取走一次）
    → 再要一份 → 再 EP_SUBMIT
```

**不加线程、不加定时器**，节拍完全由端点自己决定。

三处细节，每一处漏了都不工作：

1. **`bInterval` 5 → 1 ms**。`hiddev_desc.c` 里的宏和 `hiddev_epconfigure()`
   里硬编码的 `epdesc.interval = 5` 都要改，只改一处不生效。
   1 ms ⇒ 1000 份/s ⇒ 54 chunk 一帧 ⇒ 18 屏/s 的上限。
2. **新增 `ops->stream()`，不复用 `getreport()`**。后者顺带处理文件传输
   回执；1000 次/s 地调它，回执会被卷进连续流里，`rpfm_fs` 就会丢命令。
   现在两条路彻底分开：

   | 通道 | 端点 | 内容 | 频率 |
   |---|---|---|---|
   | `getreport()` | EP0 | 命令 + 文件回执 | 人按一下才有 |
   | `stream()` | **中断 IN** | 状态 + 投屏 chunk | 1000/s |
   | `rxreport()` | EP0 | 遥控 SET_REPORT | 每 600 ms |

3. **`rpfm_stream()` 永远返回 64 字节**，哪怕环是空的（发一帧只有状态头
   的空报告）。返回 0 会让端点空一拍，而**空一拍之后没有人再来续**（节拍
   来自完成回调），上行就永久停住了。

## 三、主机侧：overlapped ReadFile

中断 IN 的句柄必须带 `FILE_FLAG_OVERLAPPED`，否则设备没数据时 ReadFile
会把采集线程按在那里，`Close()` 等不到它退出。

**踩过的坑，值得单写**：`ReadFile` 必须请求 **65** 字节，不是 64。
HID 的 `InputReportByteLength` 含 1 字节 report ID，少一字节直接

```
GetLastError() = 1784  ERROR_INVALID_USER_BUFFER
```

一个字节都收不到 —— 表现为"固件明明 1000 份/s 在推，GUI 一帧都不显示"。

兼容老固件：连续 8 拍（8×200 ms）读不到任何东西，就判定端点没被武装，
自动退回 `HidD_GetInputReport`。状态栏会显示当前走的是 `INTR` 还是 `EP0`。

## 四、实测（同一台机器、同样的操作节奏）

| 工具 | 场景 | 结果 |
|---|---|---|
| `intrprobe 20` | 纯中断 IN | 1000 份/s，369 帧 / 20 s = **18.5 屏/s**，0 错误 |
| `intrsoak 300` | 中断 IN + 每 600 ms 一对 SET + 每秒一次 GET | **300 秒不楔**：4,204 帧、885 SET 全成功、300 GET 全成功、最长等待 16 ms |
| `libsoak 300` | GUI 真实的 `mirror_hid.cpp` | 1,809 帧、bad=0、fails=0、**recoveries=0 / 看门狗踢 0 次**、最大停顿 704 ms |
| `cyclefile 12` | 反复切模式 | 12 轮全 OK，每轮 frames≥2，`close=0 ms` |
| `swprobe` | 长按进度条 | 基线 0 → 按住 64 → 松开 0，PASS |
| `keylat` | 按键→画面 | 20/20 有变化，中位 0 ms，最大 63 ms |
| `autopilot` | 全流程（含两次投屏往返） | PASS ×3 |

`recoveries=0` 是最关键的一格：整个 300 秒里**一次自愈都没被触发过**，
说明端口复位那条兜底路径根本没用上。

## 五、升级须知

**必须重烧固件**：`firmware/nuttx-v1.15.uf2`，md5
`8deeb9077775eb5a25692770d94d7e94`。

原因：`stream()` 这个回调、`bInterval=1`、以及中断 IN 的 request 分配
全在 `drivers/usbdev/hiddev.c` 里，ELF 热加载够不着。

**`oled_ui` 不用换**（和 v1.14 二进制相同，md5 `f71a13f4…`）。
`mirror` 建议一并更新（md5 `64b4bf4c…`）。

**GUI 必须换**：`gui/OledSimulator.exe`，md5
`4324789ec7147e2419d24fd051dde94f`。旧 GUI 只会走 EP0，在新固件上照样
能看，但速度只有 6 屏/s 且照样会卡。

## 六、已知问题

1. 深色动画页（Console / Status）只有 4~6 屏/s —— 面板本身 33 ms 一帧，
   54 个 chunk 摊在 1000 份/s 的链路上是够的，瓶颈在主机的拼帧节奏。
2. `--autopilot` 首次进入投屏要等约 1 秒才有第一帧（环要先攒满 54 个）。
3. 板子重启后 `mirror` 要等 USB 枚举完成才被拉起，这段时间画面不动
   （约 2 秒），属正常。
