# 模拟器自检（--autopilot）与这次修掉的三个 bug

> 2026-12-04。用户报「点 connect 直接崩溃」「切换自动演示/手动操作让画面黑屏」
> 「主程序加自动操作模式，自己发现问题，解决问题」。

---

## 1. 自检模式怎么跑

```
E:\working\zcode-projects\spfm_sid6581\nuttx-build\simimgui\bin> .\OledSimulator.exe --autopilot
```

窗口照常创建（D3D 必须有窗口），脚本自动跑完 8 个动作后退出：

| 退出码 | 含义 |
|---|---|
| 0 | 全部通过 |
| 1 | 有失败项，去看 `bin\autopilot_report.txt` |

报告写在 exe 旁边，逐条 `PASS` / `FAIL`，失败项还带诊断行。

### 动作表

| 时刻 | 动作 | 判据 |
|---|---|---|
| 2.0 s | 切到手动操作 + 转一格 | 上屏帧数必须涨 |
| 4.5 s | 手动模式转一格 | 同上 |
| 6.5 s | 切回自走演示 + 转一格 | 同上 |
| 9.0 s | Connect HID + 收帧 | 同上（并且真的收到 54 chunk/帧） |
| 12.5 s | Disconnect HID + 转一格 | 同上 + `Close()` 耗时 |
| 15.0 s | 载入 DEMO.BIN 回放 | 同上 |
| 18.0 s | 断开后重连 HID | 同上 |
| 21.5 s | 再断开 | 同上 |

### 为什么判据是「上屏帧数」不是「画面变了」

LUMEN 只刷新**脏页**（`vendor/core/lm_ui.c:582-592`）。画面停在同一个页面时
一帧都不发 —— 这是正常行为。用 hash 变化判「有没有冻结」会把合法的静止
误报成黑屏（第一版就这么误报的，自检自己先错了一次）。

所以每个动作**先戳一格旋钮**，然后要求 `host_panel_frames()` 必须涨。
这样才能把「线程死了」和「画面正好没变」分开。

`--demo` 模式下编码器整段被跳过（`oled_ui.c` 的 `if (!s_demo)`），
所以真要看「还在刷」，得在手动模式下戳。

---

## 2. 修掉的三个 bug

### bug 1：点 Connect 界面「崩溃」（实际是冻住 5 秒）

**症状**：点了按钮窗口就假死，用户看到的是「已停止工作」。

**真因**：`MirrorHid::Poll()` 直接放在 ImGui 主循环里，而
`HidD_GetInputReport` 是**同步**控制传输。设备一不回话，调用就卡到系统
超时（实测 1.5 s）。每帧卡 1.5 s ⇒ 主循环掉到 0.2 fps。

自检报告里这一行就是证据：

```
--> Connect HID + 收帧   [t=9015 ms, frames=3187]
    PASS  Connect HID + 收帧  (3516 ms, 上屏 167 帧)
```

3.5 秒里只交出 167 帧（正常是 1000+ 帧）。

**修法**：收帧搬到独立 worker 线程，主线程只读一份加锁的快照。

### bug 2：切换自动演示/手动 → 黑屏

**症状**：勾一下 Demo 勾选框，屏就再也不动了。

**真因**：`InputPanel::SetDemo()` 走 `host_oled_ui_stop()`，其中优雅退出
超时后是 `TerminateThread`。被杀线程可能正停在
`EnterCriticalSection` / `LeaveCriticalSection` 之间 ⇒ 这把锁永远没人放
⇒ oled_ui 线程（新起的那个）**第一次 `host_panel_publish` 就挂死**。
进程活着、UI 无响应、屏不动 —— 就是「黑屏」。

自检诊断行抓住了它：

```
    FAIL  Disconnect HID —— 922 ms 内 oled_ui 一次都没刷新
    diag  oled_ui 线程 在跑, running=1, frames 3440->3440
```

线程「在跑」（标志还是 1）但一帧都不出，就是这个形状。

**修法**（两道）：
1. `host_oled_ui_stop()` 强杀之后调 `host_panel_recover()` 重建锁；
2. worker 线程**绝不长时间持锁** —— `get_once()` 完全不碰锁，
   计数走 `InterlockedIncrement`。这样就算被迫强杀，也不会留死锁。

### bug 3：Disconnect 卡 1.5 秒

**症状**：断开投屏时界面顿一下。

**真因**：`Close()` 里等 worker 退出，而 worker 可能正卡在一个 1.5 s 的
`GET_REPORT` 里。

**修法试了三轮，最后只有一种对**：

| 尝试 | 实测 |
|---|---|
| `Close()` 里 `WaitForSingleObject(2500)` | 冻 1.5 s |
| 先 `CancelSynchronousIo` 再等 | **冻 1.485 s** —— 「打断」本身比「不等」还慢 |
| `Close()` 只置标志立刻返回，worker 自己收尾 | **0 ms** |

第二轮的分阶段打点说明了原因：
`Close() 阻塞 1485 ms (flag 0 ms, cancel 1485 ms, lock 0 ms)` ——
全卡在 `CancelSynchronousIo` 上。它要等内核把挂起的厂商 HID 控制传输
收回，而那个传输收不回来。

**现在的分工**：
- UI 线程：置 `s_run=0`，立刻返回（0 ms）；
- worker：下一个超时醒来，看到标志、自己关句柄、自己退出；
- 设备句柄和线程句柄的所有权在置标志那一刻就移交给 worker，
  `Close()` 只清引用。

外加**代次守卫**（`s_gen`）：Close 后旧 worker 可能还在退出路上，
紧接着 Open 会把 `s_run` 重新置 1，旧 worker 若只看 `s_run` 就会
「复活」成第二个采集者，两边抢同一个设备、chunk 交错。每个 worker
记住自己那一代，对不上就退。

---

## 3. 顺手加固的几处

| 位置 | 问题 | 处理 |
|---|---|---|
| `mirror_hid.cpp` 拼帧 | 最后一包 `53*38 + 38 = 2052` 越界 4 字节 | `off + n` 钳到 2048 |
| `oled_ui.c` | `s_quit` 是 static，重启线程时若为 1 就立刻退出 | main 开头 `s_quit = 0` |
| `oled_panel.cpp` | 逐像素调 `Pixel()` = 每帧 16384 次抢锁 | 改成 `Snapshot()` 整帧拷一次 |
| `oled_panel.cpp` | 连上但还没收齐一帧时静默退回本机模拟，让人误判 | 显式横幅「等第一帧」+ 板上命令提示 |
| 主界面 | 三块面板原本互斥，没连 HID 时 Connect 按钮根本不渲染 | 改成三块常驻折叠标题 |
| 屏幕上方 | 分不出画面是板子还是本机 | 四条彩色横幅：板子/HID、板子/串口、本地回放、本机模拟 |

---

## 4. 崩溃取证

`src/core/crash_handler.cpp` 在 `WinMain` 第一件事装
`SetUnhandledExceptionFilter`，出事落两份东西（exe 同目录）：

- `crash_report.txt` —— 异常码、出错地址、**所在模块+偏移**、最后一件
  正在做的事（`CrashHandler::Note()` 记的），以及日志尾部 8 KB
- `crash.dmp` —— 完整 minidump，Visual Studio / windbg 直接开

故意不弹对话框：autopilot 无人值守跑的时候，进程应该直接死，
让脚本看到退出码然后去读文件。

---

## 5. 实测

```
连续 8 次 --autopilot：全部 exit=0，8/8 PASS
最后一次完整报告：
  demo off + 转一格          PASS (2500 ms, 1026 帧)
  手动转一格                 PASS (2015 ms,  329 帧)
  demo on + 转一格           PASS (2500 ms, 1007 帧)
  Connect HID + 收帧         PASS (3500 ms,  949 帧)
  Disconnect HID + 转一格    PASS (2469 ms,  275 帧)   Close() 0 ms
  DEMO.BIN 回放              PASS (3031 ms, 1411 帧)
  断开后重连 HID             PASS (3454 ms,  193 帧)
  再断开                     PASS (2500 ms, 1068 帧)
```

板子上同时跑着 `oled_ui --rot=90` 和 `mirror`，HID 是真的在收帧
（`frames` 每步都在涨，`bad=0`）。

---

## 6. 后记（2026-12-05 晚，v1.15）

这份文档里写的 "Connect HID" 按钮在 v1.14 已经改成顶部的「模拟 / 投屏」
两个模式按钮，不再是独立开关；`--autopilot` 的 9 步现在连跑 3 次全 PASS。

更重要的是**投屏那条链路换了**。上面"连续 8 次自检全 PASS"只能说明短时
可用；用户实际操作的结论是「只能操作 5 秒」。真因是 EP0 控制传输的累计
量（与传什么无关），v1.15 把上行搬到了中断 IN：

- 1000 份/s、18.5 屏/s
- `intrsoak 300`（中断 IN + 遥控 SET + 低频 GET）：300 秒 0 失败
- `libsoak 300`（GUI 真实代码）：`recoveries=0`，兜底路径一次没用上

详见 [`docs/投屏卡死_自动恢复.md`](投屏卡死_自动恢复.md) §9 与
[`docs/实时投屏_HID.md`](实时投屏_HID.md) §8。
