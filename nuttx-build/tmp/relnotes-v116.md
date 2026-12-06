# NuttX on RP2350 v1.16：Core 1 归裸机，播放器跑在自己的定时器上

这一版把整个播放内核从 `rp2350/` 那棵裸机树搬进了 NuttX 板级，Core 1 不再
由 NuttX 调度。

## 为什么这么切

NuttX 的 tick 是 10 ms，SID 的 digi 鼓点间隔是 137~181 µs —— 差 70 倍。
一旦 Core 1 进调度器，任务迁移和全局自旋锁会把那个间隔撕开。所以分工是：

```
Core 0   NuttX：USB HID / CDC、littlefs、屏幕 app、LED 线程
Core 1   裸机：自己的向量表、自己的栈、自己的 timer1 alarm
```

## 装了什么

| 文件 | 干什么 |
|---|---|
| `rp23xx_core1.c` | 启动 Core 1（PSM 复位 + 六字 FIFO 握手）、`/dev/core1`、擦 flash 时 park |
| `rp23xx_sched.c` | 总定时器：选最早到期 + timer1 alarm 远处睡 / 500 µs 以内自旋 |
| `rp23xx_sid_source.c` | 8192 深无锁队列 + 增量 dt 时间线 + start/stop/reset |
| `rp23xx_sid_hw.c` | PIO 总线 / /CS / PHI2 / IC#，指令字逐字照抄 pioasm 输出 |
| `rp23xx_led.c` | WS2812 四灯，规则对齐 v1.9 |

`CMD_SID_EVENTS` / `CMD_SID_WRITE` / `CMD_SID_START/STOP/STEP` / `CMD_PHI2` /
`CMD_RESET` 现在全部真干活（之前只计数或只改状态位）。

## 顺手加的诊断

`cat /dev/core1`：

```
state=RUNNING ticks=2223 parks=0 fault=0/00000000/00000000
```

- `ticks` 调度回合数（空闲 ~50/s，播放 1000+/s）
- `parks` 进过几次 park —— 边播边写文件时应该涨
- `fault=<ipsr>/<pc>/<lr>` Core 1 出事时的现场，`pc` 可以直接 objdump

没有这三个数，"灯不亮"和"Core 1 崩了"在串口上长得一模一样。

## 上位机

`rpfm_sid.exe` 修了一处：**曲终后闸门没关**。以前 `stream end` 之后板子还
回 `status=PLAYING` 而队列已经是空 —— 状态位在撒谎。现在会补一次
`CMD_SID_STOP`。

> 用法：`.\build\rpfm_sid.exe sid\games`
> 按键 `n`/`b` 换曲，`,`/`.` 子曲，`q` 退出。

## 已知问题

**WS2812 状态灯跟得不准。** 它不像 v1.9 那样跟着通道时序走，跟实际演奏
有偏差。声音和播放本身已经确认正常，这个下一次修。

## 升级前

这一版**必须重烧整片固件**（Core 1 的启动、向量表、timer1 归属都在固件里）：

```powershell
.\tools\hidbootsel.exe          # 板子自己进 BOOTSEL
# 然后把 firmware\nuttx-v1.16.uf2 拷到出现的 RP2350 盘
```

`apps\` 里的 `oled_ui` / `mirror` 跟上一版一样，不用换。

## 验收（上板实测）

```
Core 1   state=RUNNING，ticks 按 1000/s 涨，parks=0，fault=0/0/0
空闲     ~50 ticks/s（调度器按 20 ms 上限睡）
播放     Golden Axe 25 s：1265 次写/秒，队列稳定 1983/8191
flash    播放中 dd 512 KB ×3 全成功，parks 3273→8184，Core 1 一次没死
内存     FLASH 325,452 B (7.8%) / RAM 130,536 B (24.9%)
         SCRATCH_X 0 / SCRATCH_Y 0
```

## 历史

- v1.15：投屏上行搬到中断 IN，不再"只能操作 5 秒"
- v1.14：投屏 + 遥控（连续可用性仍受限）
- v1.13：屏幕不再"随机死机"（I2C 超时 + 自动启动 + 三级自愈）
- v1.7 ：屏幕变成终端（`/dev/conmon` + `oled_term`）
