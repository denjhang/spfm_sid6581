# NuttX on RP2350 v1.18：音乐、屏幕、投屏三者可以共存

这一版**固件变了**（`nuttx-v1.18.uf2`，md5 `4cbda93520c1e10d45e1364254608752`），
**必须重烧**。上一版 v1.17 的固件 `56ad83dc…` 不要再烧回去。

## 修了什么：投屏和播放器在抢同一份 chunk

### 现象

同时播放音乐 + 开投屏时，主机收不到一帧完整画面：`chunks` 一直在涨，
`frames` 永远是 0，每帧都差块（`half` 几百）。

### 根因

板子的 HID 只有**一个端点**（中断 IN），下行一律走 EP0 的 SET_REPORT。
而投屏的 chunk 环有**两个消费者**：

```c
rpfm_stream()      /* 中断 IN —— 正常的上行路径 */
  -> rpfm_frame_head()
  -> rpfm_frame_pop_chunk()

rpfm_getreport()   /* EP0 —— 播放器问队列水位的路径 */
  -> rpfm_frame_pop_chunk()   /* ← 也在这里弹 */
```

播放器每 20 帧问一次队列水位（`rpfm_link_queue_level()`），那就是一次
EP0 的 `GET_REPORT`。每次调用都从环里**弹走一个 chunk**，塞进自己的
回包里，然后丢掉。主机侧的投屏读取器于是永远拼不满 54 块。

实测对照：

| 场景 | 结果 |
|---|---|
| 只开投屏 | `frames=92` 正常 |
| 播放 + 投屏（修前） | `chunks=15013 / frames=0 / half=293` |
| 播放 + 投屏（修后） | `frames=112 / chunks=6056 / half=0` |

### 改法

**1. 板端 `rp23xx_hidrpfm.c`：EP0 不再碰 chunk 环**

`rpfm_getreport()` 里的 `rpfm_frame_pop_chunk()` 整段 `#if 0` 掉了。
EP0 只负责命令、回执和状态查询；**上行 chunk 全部走中断 IN**。

**2. 上位机 `rpfm_sid.c`：水位改从已经收到的报文里读**

板端 `rpfm_frame_head()` 本来就把队列深度写进了每份中断 IN 报告
（`buf[2],buf[3]`），而中断 IN 每 1 ms 就有一份 64 字节报告。所以
水位根本不需要额外要一次 EP0 传输。

新增的 `intr_queue_level()` 用一次**短命 `overlapped` 读句柄**读一份报告、
取 `buf[3] | buf[4]<<8` 就关掉。读失败按水位 0 放行 —— 宁可少一次背压，
也不要因为一次读失败把曲子卡死。

等于把播放器自己在 EP0 上的流量砍掉一大块，而 EP0 正是会累积到
4.5k~26k 次传输后丢完成中断的那条路。

## 屏幕：初始化逻辑一个字没改

v1.17 的 `sh1107_open()` / `sh1107_recover()` 原样保留（只 open + 25 条
初始化命令，没有任何 `I2CIOC_RESET`）。`oled_ui.c` 相比 v1.16 仍然只多
那 23 行「关屏后 `nanosleep(10ms)` 让出 CPU」。

## 新增：手动复位屏幕的正确姿势（不需要断电）

播放音乐时屏幕卡住（画面静止、转编码器不响应），**不用断电、不用改代码、
不会把 SID 弄坏**。在串口 NSH 里：

```
ps                               ← 拿 oled_ui 的 PID
kill <PID>
runelf /mnt/xipfs/oled_ui --rot=90 &
```

三条必须：

| 必须 | 原因 |
|---|---|
| `runelf ... &` 带 `&` | NSH 在 USB CDC 上，前台进程吃 SIGHUP；`&` 让它脱离前台进程组，可以关串口 |
| `--rot=90` | 面板横装，和 `usbguard` 自动启动用的参数一致 |
| **不要 kill mirror** | 它没有自启，杀掉就再也没有投屏了 |

原理不是"敲总线"，而是把整条显示链路重走一遍：`kill` 释放 `/dev/i2c0`
→ `sh1107_open()` 重发 25 条初始化（`0xAE` 关显示 / `0x8D 0x14` 重开电荷泵 /
`0xA8`、`0xDA`、`0xD9`、`0xDB` 重设驱动时序 / `0xAF` 开显示）
→ `sh1107_clear()` 把 `s_wire_valid` 归零 → `lm_ui_start()` 整屏重发。

实测：播放中执行，屏幕恢复、音乐不中断。

详细步骤和原理见 `docs/NuttX_面板卡死_结论与禁止项.md` §6。

## 包包里是什么

| 路径 | 内容 |
|---|---|
| `firmware/nuttx-v1.18.uf2` | **本版固件**，md5 `4cbda93520c1e10d45e1364254608752` |
| `firmware/prev-v1.17.uf2` | 上一版固件（回退用） |
| `apps/oled_ui` | 热加载应用，md5 `b2e5376b9ffe672252a37d2aa01346f2`（与 v1.17 相同） |
| `apps/mirror` | 投屏消费者，md5 `64b4bf4c2b9dc35d44e05dd864954fcc`（与 v1.17 相同） |
| `apps/oledreset` | 手动解锁工具（位敲 SCL，不碰 GPIO21），只在 `oled_ui` 重启无效时用 |
| `host/rpfm_sid.exe` | **本版播放器**（1.10），md5 `97bc64bb1b822b2e364c9a17c4716455`（版本号 1.10） |
| `host/`, `tools/`, `gui/` | 其余工具 |

## 升级步骤

```powershell
# 1) 烧固件（必须）
bash nuttx-build/flash_nuttx.sh nuttx-build/nuttx-led-v118.uf2
```

```powershell
# 2) 应用没变，可以不传；要传就这样（固件重烧后 littlefs 内容还在）
MSYS2_ARG_CONV_EXCL='*' .\build\rpfm_fs.exe rm /oled_ui
MSYS2_ARG_CONV_EXCL='*' .\build\rpfm_fs.exe put nuttx-build\tmp\oled_ui.elf /oled_ui
```

```powershell
# 3) 播放器必须换成新编的（水位改走中断 IN）
.\build\rpfm_sid.exe "sid\games\Giana Sisters.sid"
```

**上位机旧版播放器也能用**（它只是继续多发 EP0 GET_REPORT），但那样
投屏还是会缺块。要三者共存，两边都得换。

## 验证过的

| 项 | 结果 |
|---|---|
| 播放 + 投屏 | `frames=112 / chunks=6056 / half=0` ✅ |
| 播放 + 投屏 + 开屏 | 不中断 ✅ |
| 播放中手动复位屏幕（kill + runelf &） | 屏幕恢复、音乐不中断 ✅ |
| 关串口后应用继续跑 | 8 秒后 `ps` 里 PID 仍在 `Ready` ✅ |

## 已知限制

- **WS2812 状态灯跟随仍有偏差**（v1.16 遗留），下次处理。
- **遥控（HID SET_REPORT）不能高频刷**：混入 SET_REPORT 几分钟内会把
  HID 通道楔死，楔死后只能断电恢复。既有问题，与这一版无关。
- EP0 的 4.5k~26k 次累积缺陷**没有根治**，这一版只是把播放器在 EP0 上的
  流量大幅减少。长时间高频遥控仍可能触发。
