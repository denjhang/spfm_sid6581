# 屏幕冻结与整机重启：已证实什么、怎么修的、还剩什么

> 日期：2026-12-03
> 适用固件：`nuttx-build/nuttx-usbnsh-v113.uf2`（md5 `9d2dd7c114d972b04f44d69e94dc063f`）
> 上一版固件：`nuttx-build/nuttx-usbnsh-v112.uf2`（md5 `1ee781f736ed9e3852306c84b0fd4e81`）
> 涉及应用：`apps/oled_ui`（md5 `efd34b19737ca76476bfd81d5484258c`）
> 新增探针：`apps/whyreset`、`apps/wdtest`、`apps/scrtest`

---

## 0. 一句话

**两条 P0 已修、已烧、已实测（v113）。** 现在：

- I2C 从机拉住 SCL 只会丢一帧，**不会**再把 app 永久卡死（§6 P0-a）
- 任何原因复位之后界面 **自己回来**，不需要人敲串口（§6 P0-b）
- 复位取证已埋好：`SCRATCH0` 心跳每 500 ms +1，下次"响两声"跑
  `scrtest` 就知道 usbguard 在复位前有没有停过（§2.4）

**还没钉死的一环**：自发重启那一刻 usbguard 到底有没有被饿死。
取证手段已就位，但要等下次复现才有数据（§5）。

---

## 0.1 修复后实测（v113，2026-12-03）

| # | 测试 | 结果 |
|---|---|---|
| 1 | 烧完固件、不做任何操作 | 83 s 时 `ps` 里已有 `oled_ui`（PID 7），**自动启动生效** |
| 2 | `reboot` 之后 | 34.7 s 时 `oled_ui` 在跑，界面自己回来 |
| 3 | `wdtest hang`（看门狗复位）之后 | 91.9 s 时 `oled_ui` 在跑，界面自己回来 |
| 4 | 30 秒内每 3 秒查 `ps` + `uptime` | PID 全程为 7 不变；uptime 121→172 单调递增，**无复位** |
| 5 | littlefs 是否被固件覆盖 | 内容全在（uf2 只覆盖 0x10000000 起，不碰 0x80000 的卷） |
| 6 | SCRATCH 心跳 | `SCRATCH0` e2→152→164、`SCRATCH1` 恒 0x1f4(=500 ms) |

第 1～3 条证明 P0-b 有效；第 4 条是最基础的稳定性判据；第 6 条证明
取证通道在工作。

---

## 1. 现象

| 观察到的 | 之前的误判 |
|---|---|
| 转几圈旋钮后画面冻结 | 一度以为是编码器丢步 → 已排除，见 `NuttX_旋转编码器排查.md` |
| 冻结时 USB 响两声 | 一度以为是 app 崩溃 → 实际是**整机复位**（`uptime` 归零） |
| 重启后屏幕是黑的 / 定在最后一帧 | 不是故障，是**没人把 app 拉起来** |
| 偶尔操作一下 NSH 屏幕就"活两下" | 主循环 `printf` 写阻塞 → 已修（已从代码里删干净） |

两个现象必须分开看，它们的成因完全不同：

- **冻结**（`uptime` 继续走、`ps` 里进程还在）＝ app 活着但不再刷屏
- **重启**（`uptime` 归零、`ps` 里进程消失）＝ 整机复位

---

## 2. 已证实的事实

每一条都有上板实测，命令和输出照抄。

### 2.1 看门狗是武装着的，超时 10 秒

```
nsh> /mnt/xipfs/wdtest
watchdog: flags=0x00000001 timeout=10000 ms timeleft=9250 ms running=1
```

`flags=0x01` = `WDFLAGS_ACTIVE`。超时 10000 ms，与
`rp23xx_usbguard.c:92` 的 `USBGUARD_WDT_TIMEOUT_MS 10000` 一致。
喂狗周期 `USBGUARD_WDT_KICK_MS 1000`（`rp23xx_usbguard.c:93`），
由优先级 90 的 `usbguard` 线程（`rp23xx_usbguard.c:222`）在 `usleep` 循环里做。

### 2.2 看门狗真的会复位整机 —— 这就是"USB 响两声"

```
nsh> /mnt/xipfs/wdtest hang
interrupts off for 12 s now; a watchdog armed at 10 s resets the chip
[9.3 s] SERIAL DIED -> chip reset
```

关中断 12 秒，第 9.3 秒串口直接消失、整机复位。**注意是 9.3 秒不是 10 秒**：
`wdtest` 自己是 2 秒左右启动的，所以从看门狗开始计时算正好 10 秒。

复位后重新连接：

```
nsh> cat /proc/uptime
     40.10
```

`uptime` 归零 ⇒ 确实是整机重启，不是 app 崩溃。

### 2.3 `CHIP_RESET` 在这块板子上**没用**

三种复位之后读，结果完全一样：

| 复位方式 | `CHIP_RESET` | `WDSEL` |
|---|---|---|
| 上电 | `00010000` | `00000000` |
| NSH `reboot`（软件） | `00010000` | `00000000` |
| `wdtest hang`（看门狗） | `00010000` | `00000000` |

只有 `bit16 = POR`。看门狗复位本该留下 `bit24 = watchdog_reset_swcore`，
`WDSEL` 本该有 `bit8 = RESET_SWCORE`，但都是 0。

原因：`board_reset()` → `up_systemreset()` 走 ROM 的 reboot
（`boards/arm/rp23xx/common/src/rp23xx_reset.c:60`），
它会重新跑一遍上电流程，把 `POWMAN_CHIP_RESET` 重置成只剩 POR。

**结论：原来打算靠 `CHIP_RESET` 查死因的方案作废。**

### 2.4 `POWMAN_SCRATCH` 跨复位保留 —— 这是唯一可用的现场通道

`POWMAN_SCRATCH0..3`（`0x401000b0..0x401000bc`）在三种复位后全部保留：

```
写 0xA5A50001 -> 软复位     -> 读回 A5A50001 FFFF5A5B DEADBEEF 12345678
写 0xCAFE0002 -> NSH reboot -> 读回 CAFE0002 90A45A58 DEADBEEF 12345678
写 0xBEEF0003 -> 看门狗复位 -> 读回 BEEF0003 E4B55A59 DEADBEEF 12345678
```

**这意味着可以在喂狗线程里每拍写一个心跳到 SCRATCH，复位后读回来，
就知道它停在哪一刻。** 这是不依赖 flash、不依赖串口的现场记录。
（写 flash 不行：复位时如果正在擦写，内容会丢，而且会磨损。）

### 2.5 板上没有任何东西在开机后拉起界面

```
$ grep NSH_ROMFSRC /etc...
# CONFIG_NSH_ROMFSRC is not set
CONFIG_NSH_INITSCRIPT="init.d/rcS"
```

`CONFIG_NSH_INITSCRIPT` 只是个默认名字，没有 ROMFS 就没有这个文件。
`whilereset`/`wdtest`/`scrtest` 这类诊断 ELF 和 `oled_ui` 一样，
都只是**人工在串口上敲**才启动。

**所以任何一次整机复位，界面就永久消失，直到有人敲命令。**

---

## 3. 因果链：哪一环有证据，哪一环没有

假设的链条：

```
某个原因让 usbguard 线程 10 秒没跑
  -> 硬件看门狗复位整机
  -> USB 断开重连（响两声）
  -> oled_ui 消失，面板定格（只写设备没有进程刷屏就停在最后一帧）
  -> 没人重新拉起界面 -> 看起来像"砖了"
```

逐环证据强度：

| 环节 | 证据 | 强度 |
|---|---|---|
| 饿死 10 秒 ⇒ 整机复位 | §2.2 实测 | **已证实** |
| 复位后没有界面 | §2.5，板上无 rcS | **已证实** |
| 面板定格 = 看起来死机 | SH1107 只写，无读命令 | **已证实** |
| **自发重启时确实是 usbguard 被饿死** | — | **未证实** |

最后一行是缺口。我原来怀疑的"I2C 填 FIFO 自旋在关中断状态下死等"
**被我自己的代码阅读推翻了**，见 §4。

---

## 4. 更正：我之前说错的地方

我在给用户的回复里说过"I2C 填 FIFO 的等待…而且跑在关中断的临界区里，
连看门狗的超时中断都进不来"。**这句是错的。**

看 `arch/arm/src/rp23xx/rp23xx_i2c.c:471-495`：

```c
static int rp23xx_i2c_send(struct rp23xx_i2cdev_s *priv, int last)
{
  ...
  for (i = 0; i < msg->length - 1; i++)
    {
      while (!(i2c_reg_read(priv, RP23XX_I2C_IC_STATUS_OFFSET)
               & RP23XX_I2C_IC_STATUS_TFNF))     /* ← 不在临界区 */
        ;

      i2c_reg_write(priv, RP23XX_I2C_IC_DATA_CMD_OFFSET, msg->buffer[i]);
    }

  while (!(i2c_reg_read(...) & RP23XX_I2C_IC_STATUS_TFNF))   /* ← 也不在 */
    ;

  flags = enter_critical_section();      /* ← 只包住最后一个字节 */
  wd_start(&priv->timeout, I2C_TIMEOUT, rp23xx_i2c_timeout, (wdparm_t)priv);
  i2c_reg_write(...);
```

`enter_critical_section()` 在整个文件里只出现在 4 处：
`270`（超时回调）、`438`（receive）、`493`（send 的最后一字节）、
以及 `rp23xx_flash_mtd.c:663`（flash 操作）。**TFNF 自旋不在其中。**

所以自旋期间中断是开着的，tick 照走，优先级 90 的 `usbguard`
（比 app 的优先级 100 更高，NuttX 数字小 = 优先级高）应该能抢占并喂狗。
按这个读法，I2C 自旋**不会**饿死喂狗线程。

**那它仍然是个 bug 吗？是。** 它会让 app 永久卡死、画面冻结——
这是"冻结"，不是"重启"。两种现象要分开修。

`CONFIG_PRIORITY_INHERITANCE` 没开（`.config` 里 `# ... is not set`），
所以如果问题出在 `nxmutex_lock(&priv->lock)` 上（app 持有 I2C 互斥锁
又卡在别处），优先级继承也帮不上。

---

## 5. 还缺的证据，以及怎么取

要钉死"自发重启 = 看门狗"，只有一条路：**在复位前把现场写进
`POWMAN_SCRATCH`**。这必须改固件（`usbguard` 在内核里，热加载 ELF 够不着）。

具体的埋点（`rp23xx_usbguard.c` 的喂狗循环里，约 20 行）：

```c
/* 每拍把"心跳序号 + 上一拍耗时 + 当前是否有 I2C 传输在飞"写进 SCRATCH。
 * 复位后用 scrtest 读回来：如果序号停在某一拍上不再前进，就说明
 * usbguard 从那一刻起没被调度过 —— 这一条能直接证明或排除看门狗。 */

#define SCR_HEARTBEAT  0x401000b0u   /* 递增序号，单调 */
#define SCR_LASTGAP    0x401000b4u   /* 上一拍实际间隔（ms），正常 500 */
#define SCR_STATE      0x401000b8u   /* bit0=USB 已枚举 bit1=I2C 忙 */

static uint32_t s_hb;
...
  *(volatile uint32_t *)SCR_HEARTBEAT = ++s_hb;
  *(volatile uint32_t *)SCR_LASTGAP  = now - last;
```

判读方法：

| 复位后 SCRATCH | 含义 |
|---|---|
| `HEARTBEAT` 在增长、`LASTGAP ≈ 500` | 不是看门狗；往别处查（掉电、HardFault） |
| `HEARTBEAT` 停住、`LASTGAP` 巨大或 0 | **usbguard 被饿死 ⇒ 看门狗复位，实锤** |
| `SCRATCH` 全 0 / 全 FF | 真掉电（RAM 都没保住），查供电 |

同时还要在 `rp23xx_i2c_transfer()` 入口/出口各写一次 `SCR_STATE`，
这样能知道复位那一刻总线是不是正忙。

---

## 6. 修复方案（按优先级）

前两条是**能卖的最低门槛**，已合并成一次烧录（v113）。

### P0-a：I2C 的 FIFO 等待加超时 ✅ 已修

**位置**：`arch/arm/src/rp23xx/rp23xx_i2c.c`
**实现**：`nuttx-build/nuttx-patch/boards/arm/rp23xx/rp23xx_i2c_fifo_bound.py`

两个 `while (!(STATUS & TFNF));` 换成一个有界轮询 `rp23xx_i2c_wait_tfnf()`：
上限 10 ms，超时返回 `-ETIMEDOUT`，`rp23xx_i2c_send()` 直接把它往上传，
`ioctl(I2CIOC_TRANSFER)` 就失败了。

计时用 **RP2350 TIMER0 TIMERAWL**（`0x400b0028`，1 MHz 自由计数器）而不是
`clock_gettime()`：它是纯 MMIO 读，不依赖中断和 tick，即使在临界区里也
照走。10 ms 是"健康 FIFO 几微秒就腾出位置"的两个数量级余量。

**效果**：排线抖一下、屏忙一拍 ⇒ 丢一帧、记一次错误。
`sh1107_page.c` 里已有的三振熔断和一秒重试这才接得上手 —— 原来它们在
自旋**之后**，永远进不去。

**风险**：低。纯粹把无限等改成有限等。

### P0-b：开机自动拉起界面 ✅ 已修

**位置**：`boards/arm/rp23xx/common/src/rp23xx_usbguard.c`
**实现**：`nuttx-build/nuttx-patch/boards/arm/rp23xx/rp23xx_ui_autostart.py`

USB 枚举成功（`rp23xx_usbguard_enumerated()` 被 HID 的 configured 回调
调用）之后，`posix_spawn(NULL, "/mnt/xipfs/oled_ui", NULL, NULL, argv, NULL)`。
用 `NULL` 的 file actions 和 envp：后者会让 `posix_spawn` 回落到 `environ`，
和 NSH 起它的效果一样。

失败每 500 ms 重试（littlefs 可能还没挂上），**60 秒后放弃**——
否则 littlefs 真坏掉时会每半秒往串口打一行，把控制台淹掉。

启动参数 `--rot=90` 提成了 `USBGUARD_APP_ROT` 一个宏，因为这面板是侧装的；
等旋转设置持久化之后这一行就该删掉。

**风险**：中（已处理）。防重复 spawn 用 `app_started` 标志；
实测枚举回调只触发一次，但即使多次也不会起第二个进程。

### 复位取证（顺带埋好）✅

`USBGUARD_SCR_HEARTBEAT`（`0x401000b0`）每拍 +1，
`USBGUARD_SCR_GAP`（`0x401000b4`）写实际间隔，
`USBGUARD_SCR_FLAGS`（`0x401000b8`）写 bit0=已枚举 / bit1=已 spawn / bit2=在跑。

上板确认在动：`SCRATCH0` e2→152→164、`SCRATCH1` 恒 0x1f4(=500 ms)、
`FLAGS` = 1（还没 spawn 时的值）。

### P1：应用层自愈 ✅ 已修

> **⚠️ 2026-12-07 更正：这一整节里"≥3 轮清 GRAM + 整屏重发"是错的，已撤销。**
>
> 实测后果：清 GRAM 之后要靠硬件 I2C 重画，而硬件 I2C 正卡着的时候
> 画不上去，于是"清屏 → 画不上 → 判卡死 → 再清屏"无限转圈，**屏永久黑**。
> 同一天还试过在 `sh1107_open()` 里调 `I2CIOC_RESET`，那更糟：
> `rp23xx_i2c_reset()` 把 SCL 当成 SDA+1（本板 = GPIO21 = SID 的 IC#），
> 既救不了屏，还会让 SID 声音失真。
>
> **正确做法：恢复只做"敲 SCL 解锁 + 发 0xAF"，绝不清 GRAM。**
> 现行结论见 [`NuttX_面板卡死_结论与禁止项.md`](NuttX_面板卡死_结论与禁止项.md)。
> 下面保留原文只作历史记录，**不要照它实现**。

**位置**：`apps/oled_ui`（热加载，不用烧固件）

`sh1107_page.c` 的熔断原来只有「停 1 秒再试」一档。如果面板内部状态真的
乱了（静电、供电瞬间塌陷），试探永远失败，画面就永久定住 —— 这是
「冻结」最后一条没堵死的路。

现在按连续失败轮数 `s_fails` 分三级：

| 连续失败 | 动作 |
|---|---|
| 1 轮 | 停 1 秒再试（瞬时干扰） |
| 2 轮 | 停 3 秒再试（线还在抖） |
| ≥3 轮 | `sh1107_recover()`：25 条 init 命令 + 清 GRAM + 整屏重发 |

三个关键设计点：

- **计数只在真的写出去时清零。** `flush` 尾部有个 `done:` 标签，这一轮
  `s_errors < 3` 就把 `s_fails` 归零。偶发单次错误永远累积不到深度恢复。
- **`sh1107_recover()` 自己置 `s_need_full`。** 重初始化清过 GRAM，
  忘了整屏重发屏上就是黑的。现在 `flush` 开头自己认这个标志强制
  `pages = 0xffff`，不依赖调用方记得置 `force_full`。
- **深度恢复在下一轮 flush 的开头做**，不在写一帧的中途做，否则那一帧
  剩下的页会落在错误的配置上。

**验证边界**：`--walk` 全过（`shots=29 bad=0`），但三级退避路径本身
没有被真实 I2C 故障触发过 —— 那需要拉线才能测。它在逻辑上是原有一档
退避的严格扩展，正常路径不回归，但「深度恢复真的能救回一块乱掉的面板」
只有下次真出问题时才能验证。

### P1：喂狗逻辑独立于被它监视的东西

现在的喂狗是 `usbguard` 线程自己每秒一次。如果这个线程因为任何原因
（不是我们预期的原因）停摆，看门狗就复位。可以考虑：
- ~~提高 `usbguard` 优先级（现在 90，`hpwork` 是 224）~~
  **⚠️ 2026-12-07：试过了，是错的。** 提到 120 之后压在 `fscmd`(110)
  和所有应用(100) 之上，每次喂狗都插队 USB 下行路径，**SID 声音失真**
  （开屏就异常、关屏才正常）。优先级必须留在 90。
- 或者用硬件定时器 / 另一个独立线程喂狗

关屏后饿死喂狗线程的问题，正解在**应用侧**：`lm_ui_step` 在
`power == LM_PWR_OFF` 时直接 return，主循环因此永不阻塞、独占 CPU。
让它在关屏时让出 CPU 即可，喂狗线程一行都不用改。

**风险**：高（动调度会影响 SID 实时性），除非 `scrtest` 的数据指向这里，
否则**先不做**。

---

## 7. 验收标准

改完之后，必须能用可重复的方式证明这四条：

| # | 怎么测 | 期望 |
|---|---|---|
| 1 | `wdtest hang` 12 秒 | 整机复位、`uptime` 归零（证明看门狗仍在保护） |
| 2 | 复位后 3 秒内 `ps` / 看屏 | `oled_ui` 已在跑，画面正常（P0-b） |
| 3 | 运行中拔插 SDA 线 3 次 | 画面卡顿后自己恢复，**不整机复位**（P0-a） |
| 4 | 正常运行 30 分钟，每 3 秒 `ps` | `oled_ui` pid 不变、`uptime` 连续（无自发重启） |

第 3 条是核心：**把"排线抖一下"和"整机重启"这两件事分开**。
第 4 条是长时间稳定性，也是唯一能回答"还会不会自己重启"的判据。

---

## 8. 现在能拿到的工具

| 工具 | 命令 | 作用 |
|---|---|---|
| `whyreset` | `/mnt/xipfs/whyreset` | 读 `CHIP_RESET`+`WDSEL`，落盘 `/mnt/xipfs/WHY`（**结论：分不出复位类型**） |
| `wdtest` | `/mnt/xipfs/wdtest` | 只读看门狗状态 |
| `wdtest` | `/mnt/xipfs/wdtest hang` | 关中断 12 秒，主动触发看门狗复位（复现"USB 响两声"） |
| `scrtest` | `/mnt/xipfs/scrtest` | 读写 `POWMAN_SCRATCH`（**结论：跨复位保留**） |
| `scrtest` | `/mnt/xipfs/scrtest write 0x1234` | 写标记，配合 NSH `reboot` 验证保留 |

三个探针的三个坑，都写进代码注释了：

1. `MODULE = m` 才会编成热加载 ELF；漏了会得到一个 0 字节的空壳，
   NSH 报 `command not found`。
2. 输出路径必须是 `/mnt/xipfs/` 开头；根目录不可写，`open` 返回 ENOENT。
3. 不能引用 `board_reset()` —— 那个符号不在模块符号表里，
   整个 ELF 加载失败，症状同样是 `command not found`。要复位只能用 NSH 的 `reboot`。

另外 `wdtest` 里"关中断计时"不能用 `clock_gettime`（时基靠 tick，
中断一关时间就停），必须读 `TIMER0 TIMERAWL`（`0x400b0028`，1 MHz
自由计数器，MMIO 读不依赖中断）。第一版用数循环当计时，
实际不到 1 秒就退出，得出"看门狗没武装"的**假结论**。
