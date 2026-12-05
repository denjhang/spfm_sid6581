# Core 1 归裸机：第 0 步（房子，不是家具）

> 2026-12-06。定案是「core1 按原有方案做，系统只能调度 core0」。
> 这一步**不改任何架构决定**，只把 Core 1 的住处立住：起来了、活着、
> 能在擦 flash 时停、能被看见。SID 那套（`sched.c` / `sid_hw.c`）是下一步。

---

## 1. 做了什么

| 东西 | 在哪 | 为什么必须自己做 |
|---|---|---|
| launch | `rp23xx_core1.c: rp23xx_core1_start()` | SDK 的 `multicore_launch_core1()` 把栈放 `.stack1`（SCRATCH_X），而 NuttX 链接脚本里那个段是空的、位置正是 `.time_critical`（擦写期间唯一能跑的代码），盖上去就是「擦 flash 时自己死」。这里手写 PSM 复位 + 六字 FIFO 握手（`0,0,1,VTOR,SP,PC`，逐字回显），栈指到主 RAM 的 bss |
| 向量表 | `g_core1_vectors[48]` | 继承 Core 0 的 VTOR 会把 Core 1 的每个中断都送进 NuttX 的 `arm_doirq`，而那套代码假设单核（`g_current_regs`、`this_cpu()` 在 Core 1 上越界）。这里给一张自己的表，**全部入口都是 `core1_fault`**（见 §3） |
| park | `board_flash_park_core1()` / `unpark` | NuttX 的 SMP 隔离在 `#ifdef CONFIG_SMP` 里，而我们 `NCPUS=1`。flash 驱动改成以**弱符号**调板级函数 |
| 心跳 | `/dev/core1` | 串口被 conmon 吃、LED 没有量测手段。`cat /dev/core1` 返回一行 ASCII，是 Core 1 唯一的上行见证 |
| timer1 | `CONFIG_RP23XX_TIMER1=n` | `sched.c` 的 alarm 要用它，现在别让 NuttX 注册成 `/dev/timerN` |

---

## 2. 踩到的坑：写文件就把整块板子钉死

这是第 0 步**唯一有真风险**的地方，而且第一版就撞上了。

### 现象

`dd if=/dev/zero of=/mnt/xipfs/x.bin` 或者 `rpfm_fs put`，板子立刻无响应：
串口不再回 `nsh>`，USB 端口在但 HID 全超时，**只有断 VBUS 才能救**。

### 第一版的写法（错的）

照 SDK 的思路，park 走 SIO FIFO 消息 + **FIFO 中断**握手：

```
Core 0: 推魔数 → 等 ack
Core 1: FIFO 中断 → 在中断里等 exit 魔数
```

### 真因（两个叠在一起）

1. **park 的代码全在 flash 里。** Core 0 一擦块，`rp23xx_flash_begin()` 就
   `flash_exit_xip()` —— XIP 关了。而 Core 1 那一刻正从 flash 取指执行 park
   的等待循环，下一条指令读回来是垃圾 ⇒ HardFault，而 HardFault 处理程序
   也在 flash ⇒ 自己把自己锁死。
2. **锁死之后 Core 0 还在推。** SIO FIFO 深度 8，`sio_fifo_push()` 的自旋
   永远等不到 `RDY`（没人收），于是 Core 0 也钉在那里。整板卡死。

### 现行做法（= SDK `multicore_lockout` 的原理，手写一份）

- **不用中断，不用 FIFO**，只用 RAM 里的两个标志 `g_park_req` / `g_park_ack`；
- Core 1 主循环每轮看一眼标志，要 park 就跳进 `core1_park_spin()`，而这个
  函数**整段放 `.time_critical`** —— NuttX 的链接脚本把 `*(.time_critical*)`
  放进 `.data`（RAM），擦写期间照样能取指；
- `g_park_ack` 由 RAM 里的代码写，Core 0 看到 ack 就等于「Core 1 已经搬到
  RAM 了」，此后才敢擦；
- 两边都带 50 ms 超时，任何一边挂了都不会把另一边钉死。

反汇编确认过（`objdump -h` + `.data` 起址）：

```
20000000 t core1_park_spin        <- .time_critical，在 RAM
2001255c b g_park_ack
20012560 b g_park_req
10001a00 T core1_entry            <- 这个在 flash，没问题
```

`core1_park_spin` 里只有一条 `ldr`/`cmp`/`beq` 自旋 + 两次 RAM 写，常量池
也在同一段里，**不调用任何函数**。

---

## 3. 为什么不给 Core 1 留任何中断入口

`g_core1_vectors` 里 48 个入口全是 `core1_fault`。理由是同一个：中断入口
本身在 flash 里，擦写时取不到指。第 0 步 Core 1 不需要任何中断，一个都不开
最安全。

下一步装 `sched.c` 的 alarm 时，那一个入口必须自己也放进 `.time_critical`，
否则又会回到 §2 的形状 —— 到时候漏接线会立刻显形（`core1_fault`），这是
故意的。

---

## 4. 验收数据（2026-12-06，uf2 `1fa1664f…`）

```
空闲心跳：269777 - 258470 = 11307 / 11.3 s = 1000 ticks/s

flash 擦写压测（全程 state=RUNNING，一次没死）：
  dd 512 KB × 3          ticks 50751→53189 / 53695→56206 / 56708→59233
                         parks 429→2608→4788→6968
  rpfm_fs put 64 KB × 20  29.2 s，bad=0，parks 14257
  dd 16 KB × 6           每次 0.5 s，parks 每次 +71

内存占用：FLASH 323,348 B (7.7%) / RAM 97,632 B (18.6%)
          SCRATCH_X 0 B / SCRATCH_Y 0 B        <- SDK 那版的坑没有了
```

`cat /dev/core1` 的格式：

```
state=RUNNING ticks=269777 parks=14260
```

`parks` 是「进过几次 park」，压测时应该一直涨；如果它不涨而 ticks 停了，
说明 Core 1 崩在自己的代码里，不是 park 的问题 —— 这一对数就是为了把这两种
情况分开。

---

## 5. 还欠着的

- 心跳现在**自旋**数数，1 ms 一次。`sched.c` 装进来后这里换成「有源就自旋 /
  没源就 wfe」，那时才有人负责 `sev`。
- `core1_fault` 现在是死自旋（`nop`），只写一个 `state=PARKED`。真要定位
  HardFault 得把异常帧保存到 RAM 再打出来，属于下一步的事。
- timer1 的 alarm 中断入口还没接到 Core 1 的向量表上（现在那张表里没有它）。
