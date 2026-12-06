# Core 1 归裸机：第 1 步（家具搬进来）

> 2026-12-06。第 0 步（房子：启动 / park / 心跳）见
> [Core1归裸机_第0步.md](Core1归裸机_第0步.md)。
> 这一步把 `rp2350/src` 里那套裸机播放器整体挂上 Core 1：
> `sched.c` + `sid_source.c` + `sid_hw.c`，三个文件**语义一条没改**。

---

## 1. 搬了什么

| 原文件（`rp2350/src/`） | 新文件（板级） | 改了什么 |
|---|---|---|
| `sched.c` / `sched.h` | `rp23xx_sched.c` / `.h` | timer1 寄存器直接读写（不打 SDK）；alarm 中断接到 Core 1 自己的向量表 `[16+4]`；`multicore_lockout_victim_init()` 不需要了（park 是自己的机制） |
| `sid_source.c` / `.h` | `rp23xx_sid_source.c` / `.h` | 只改 include 和代码风格；8192 深无锁队列、增量 dt 时间线、start/stop/reset 全部原样 |
| `sid_hw.c` / `.h` | `rp23xx_sid_hw.c` / `.h` | SDK 的 `pio_*` 换成 NuttX 的 `rp23xx_pio_*`；**PIO 程序的四个指令字原样照抄**（那是 pioasm 的输出，不是手写的时序） |
| `spfm_bus.pio` / `phi2.pio` / `pio_cs.pio` | 三个程序的指令字写进 `rp23xx_sid_hw.c` | NuttX 里没有 `hardware/pio.h`，生成的头文件 include 不了。抄进来反而让时序常量集中在一个文件 |

`rp23xx_hidrpfm.c`（Core 0 侧）现在真干活：

| 命令 | 以前 | 现在 |
|---|---|---|
| `CMD_SID_EVENTS` (0x30) | 推进本地环 `g_events` | `sid_source_push(dt, addr, data)` |
| `CMD_SID_WRITE` (0x32) | 同上 | `sid_source_push(0, ...)` |
| `CMD_SID_START` (0x34) | 只改状态位 | `sid_source_start()` —— 开闸门并重开时间线 |
| `CMD_SID_STOP` (0x35) | 只改状态位 | `sid_source_stop()` —— 关门、丢积压、忘时间线 |
| `CMD_SID_STEP` (0x33) | 空操作 | `sid_hw_set_hold()` —— /CS 窗口，1..32 个 PHI2 周期 |
| `CMD_PHI2` (0x31) | 只记一个变量 | `sid_hw_set_ntsc()` —— PAL 985248 / NTSC 1022727 |
| `CMD_RESET` (0x03) | 只清本地计数 | 加上 `sid_source_reset()`（IC# 脉冲 + 清寄存器，在 Core 1 上做） |

状态帧里的 `buf[2..3]`（队列占用）现在问的是 sid 源，不是本地那个已经
没人读的环 —— 那个环连同 `rpfm_push()` 一起删了（`b70e3e7`）。

---

## 2. 上板才发现的两个死锁

第 0 步验收时说"这一层的失败模式全是静默打死板子"。第 1 步又来了一次，
而且两次都在 **park 的漏检**上：

### 2.1 `sched_wait` 从 wfe 醒来后没看 park

`board_flash_park_core1()` 置位 + `sev`。Core 1 在 `__wfe()` 里被叫醒，回来
走的是"重选最早源"那条分支 —— **那里没检查 park 标志**，于是它接着从 flash
取指。而此时 Core 0 已经 `flash_exit_xip()`，下一条指令读回来是垃圾：
HardFault，HardFault 处理程序也在 flash，整板复位。

现象：播放中 `dd`/`rpfm_fs put` 写 flash，板子直接重启（表现为串口重新打出
`NuttShell (NSH)`，HID 句柄失效）。

**修法**：`sched_wait()` 每轮**先看 park、再看时间**。

### 2.2 `ic_reset` 的 100 ms 是 Core 1 上最长的非调度窗口

`sid_hw_ic_reset()` 是 IC# 低 50 ms + 高 50 ms。Core 0 若在这段时间里擦 flash，
而 park 的超时只有 50 ms，就会"放弃 park、继续擦" —— 带着还在 flash 里跑的
Core 1 去擦，结果同上。

**修法**（两处）：
- `ic_reset` 改成分片等待，每 1 ms 看一次 park（进 park 期间 IC# 保持低，
  对 SID 就是继续复位，正好不吵）；
- park 超时 50 ms → 200 ms（盖住 100 ms 脉冲 + 一倍余量）。

---

## 3. 验收数据（2026-12-06，uf2 `4bdee6e0…`）

```
空闲     /dev/core1 ticks 约 50/s      <- 调度器空闲时按 20 ms 上限睡
播放     1154 ticks/s（Golden Axe）     <- 每帧有事件，睡不下去
队列     播放中稳定 at 1983/8191
         writes 1265/s（HID 推入）     <- 消费速率跟上了推入速率
flash    播放中 dd 512 KB x3 全部成功
         parks 3273 → 4910 → 6547 → 8184，Core 1 一次没死
内存     FLASH 325,996 B (7.8%) / RAM 130,496 B (24.9%)
         SCRATCH_X 0 / SCRATCH_Y 0
```

`parks` 在 dd 期间涨、播放期间不涨，正好把"在擦 flash"和"在放音"分开 ——
这个位就是为这个准备的。

---

## 4. 还没验证的：声音

**板子只有一个 USB 口，`rpfm_sid.exe` 占着 HID 就没法同时开串口看心跳；
反过来占着串口就听不了。所以"能不能出声"这件事只能人来做。**

到目前为止能说明的是：

- 队列在消费（used 稳定在 1983，不是涨到溢出）；
- Core 1 在按时间线跑（ticks 1154/s 对应每帧事件）；
- PIO 总线写了 47,839 + 次寄存器（`g_writes` 计数），没有复位。

不能说明的是：**声音对不对**。可能错的几处按风险排：

1. PIO 程序的指令字抄错一位 —— 但那四个字是从 `rpfm_bus.pio.h` 逐字复制
   的，且 `pioasm` 的注释也抄了；
2. PIO0 上总线和 PHI2 两个 SM 抢引脚（PIO 一个 pin 只能由一个 SM 的 `out`
   驱动，PHI2 是 `set pins`，总线把 PHI2 也登记成 `in pins`，理论上不冲突）；
3. `.config` 里 GPIO0-3 登记成了 SPI0 的脚，bringup 顺序如果不对会被 SPI
   驱动抢回去 —— 现在 `rp23xx_sid_bringup()` 在 `spidev_setup()` 之后调用，
   但如果有人 `open("/dev/spi0")`，R-Type 之类改 SPI 配置的操作会不会重新
   切引脚，没有验证过。

---

## 5. 上位机：曲终后闸门没关（`f87fd47`）

流程测（不听声、只看状态）时发现的第二个问题，**不在固件里**：

`stream end` 之后板子回 `status=0x01`（PLAYING）而队列已经是 0。状态位在
撒谎 —— 拿它判断"还在播"会误判。

真因在 `rpfm_sid.c` 的 `hw_mute()`：它**必须以 START 结尾**，因为那 25 条
`dt==0` 的寄存器清零要靠 START 才立刻执行。于是闸门留着开着。

修法：新增 `hw_idle()` = `hw_mute()` → 睡 40 ms → 再发一次 `CMD_SID_STOP`。
三个调用点（单曲 / 单文件子曲 / 播放列表）全部换掉。

**等待用 sleep，不轮询队列水位** —— 轮询等于反复 EP0 `GET_REPORT`，而 v1.15
确认过 ~340 次/秒就能把控制端点打停摆。40 ms 一次远低于这个量级，且清零只有
一条 `dt==0` 事件、一个调度回合就完。

## 6. 流程验收（不听声）

2026-12-06，`rpfm_sid.exe` 与板子对跑，全程只看队列占用 / 状态位 / 按键：

| 场景 | 结果 |
|---|---|
| Golden Axe 30 s | `st=0 used=0` → `st=1 used=1983`（预填闸门）→ 稳定 1978~2088 → `stream end` → `st=0 used=0`。dropped=0、error 位从没置过 |
| `sid\games` 80 首连播（`--seconds 6`） | 每首边界 `used` 掉到 0 再回 ~2000（STOP 重锚 + 重新预填），连换 16 首无异常，累计 313k 次写 |
| Giana（RSID digi） | `used` 先冲到 **4068** 再被消费掉，`dropped=0` —— 反压有效 |
| `.sidvgm` 回放 | 11599 次写正常送完 |
| `.` `,` 子曲 | `[SUBSONG 1/23]` → `2/23` → `1/23` |
| `n` `b` 换曲 | `[NEXT]` `[1/80]→[2/80]→[3/80]`，`[BACK]` 回 `[2/80]` |
| `q` 中途退出 | `status=0x00`，芯片静音，闸门关 |
| 播放中 `dd` 512 KB ×3 | 全成功，`parks` 3273→8184，Core 1 一次没死 |

**声音仍然没有人验证过**（见 §4）。这一节的每一项都是"流程顺不顺"，
不是"声音对不对"。

## 7. 下一步

- **人听一次**（上面 §4）。
- 第 2 步：`bus_sink` + `bus_chip_t` —— 让 `CMD_WRITE_REG`(0x01) 真的分发
  到具体芯片，而不是像现在这样只 `g_writes++`。
- PIO SM 硬分配：现在 bus 用 `claim_unused_sm`，WS2812 也在抢。板上
  WS2812 已经占了 `/dev/leds0` 的 PIO，两边谁先谁后取决于开设备顺序 ——
  下一步改成固定编号（总线 PIO0/SM0、PHI2 PIO0/SM1、/CS PIO1/SM0）。
