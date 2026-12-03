# 旋转编码器排查：为什么"转了完全没用"

> 状态：**两个软件 bug 已修并上板验证；引脚电气状态现在是健康的；
> 剩下的就等有人真的转一下旋钮**。

## 0. 一句话结论

编码器不好使有**两个真 bug，都在软件这边**，跟接线无关：

1. NuttX 的 `/dev/gpioN` 用 `read()` **只能读到一次**电平，之后永远 EOF；
2. `GPIOC_SETPINTYPE` **不设 FUNCSEL**，输入脚压根没接到 SIO，读到的永远是 0。

两个都修掉之后，三根线第一次读到真实电平：

```
enc: CLK=1 DT=1 SW=1
oled_ui: encoder ready
```

空闲三根全高（内部上拉生效），线检 `drive high -> read back 1 (line free)`。
也就是说**从 MCU 这一侧看，18/19/22 是干净的、可用的输入脚**。

剩下要确认的只有一件事：转旋钮的时候这三根线的电平有没有跟着动。
这必须有人在场转，我这边看不到。

```powershell
# 起扫描，然后在 25 秒内转旋钮、按一下开关
```

```
nsh> /mnt/xipfs/encscan 25
encscan: 20 pins armed (pull-up input), sampling 25 s
TURN THE KNOB AND PRESS THE SWITCH NOW
idle levels: 0=1 1=1 ... 18=1 19=1 21=1 22=1 26=1 27=1 28=1
[  4213 ms] gpio18 1 -> 0        ← 这样就是通了
-- summary --
pins that moved: gpio18(6) gpio19(6)
verdict: found live lines -- the knob is on the pins listed above
```

如果 25 秒里全程 `NOTHING MOVED`（我无人值守跑的时候就是这样），
那就是**电气层没通**：编码器 VCC 没接 3V3、GND 没共地、
或者 CLK/DT/SW 根本没到排针上（只在模块焊盘上）。

## 1. 软件真 bug 一：`/dev/gpioN` 的 `read()` 只能读一次

`drivers/ioexpander/gpio.c:612`：

```c
if (filep->f_pos > 0)
  {
    return 0;   /* End-of-File */
  }
```

同一个 fd 第一次 `read()` 成功返回 `'0'`/`'1'` 之后，`f_pos` 变成 1，
**之后永远返回 0 字节**。原来的 `read_pin()` 把失败当高电平处理
（`return 1`），于是旋钮永远看到 `CLK=1 DT=1`，一个边沿都不会产生。

修法：改用 `GPIOC_READ` ioctl，它直接调 `go_read`，不看文件位置。

```c
static int read_pin(int fd)
{
  bool v = true;

  if (fd < 0) return 1;
  if (ioctl(fd, GPIOC_READ, (unsigned long)(uintptr_t)&v) < 0) return 1;
  return v ? 1 : 0;
}
```

## 2. 软件真 bug 二：`GPIOC_SETPINTYPE` 不设 FUNCSEL

`boards/arm/rp23xx/common/src/rp23xx_gpio_dev.c` 的 `rp23xx_gpio_dev_apply()`
只改 PADS 的上拉位和 SIO 的方向位：

```c
case GPIO_INPUT_PIN_PULLUP:
  rp23xx_gpio_set_pulls(priv->pin, 1, 0);
  rp23xx_gpio_setdir(priv->pin, false);
  break;
```

真正决定 pad 接不接到 SIO 的是 `IO_BANK0_GPIOx_CTRL.FUNCSEL`，复位值
`0x1f`(**NULL**)。输出脚没这个问题——`gpio_write` 会调
`rp23xx_gpio_init()` 顺手把 FUNCSEL 设成 SIO——**输入脚没有任何路径去设**，
所以 `GPIOC_READ` 读 `SIO_GPIO_IN` 永远是 0。

实测对照（同一份固件，`gpio -o 1` 之后回读）：

```
gpio21 (输出脚，走 gpio_write): Writing: Value=1 / Verify: Value=1   ✓
gpio15 (输出脚，走 gpio_write): Writing: Value=1 / Verify: Value=1   ✓
gpio18 (当输入用):              Writing: Value=1 / Verify: Value=0   ✗
```

修法：应用自己补寄存器（`enc.c` / `encprobe.c` / `encscan.c` 都有一份）：

```c
#define IO_BANK0_BASE     0x40028000ul
#define IO_BANK0_CTRL(n)  (IO_BANK0_BASE + 0x004ul + (n) * 8ul)
#define PADS_BANK0_BASE   0x40038000ul
#define PADS_BANK0_PAD(n) (PADS_BANK0_BASE + 0x004ul + (n) * 4ul)

#define PAD_IE      (1u << 6)
#define PAD_PUE     (1u << 3)
#define PAD_SCHMITT (1u << 1)
#define FUNCSEL_SIO 5

wr32(PADS_BANK0_PAD(pin), PAD_IE | PAD_PUE | PAD_SCHMITT);
wr32(IO_BANK0_CTRL(pin), (rd32(IO_BANK0_CTRL(pin)) & ~0x1ful) | FUNCSEL_SIO);
```

## 3. 曾经的错误结论（记下来避免重犯）

中途有一轮 `encprobe` 报 `CLK: drive high -> read back 0 (HELD LOW externally)`，
我当时判成"接线把线硬拉低了"。那是错的：那次之前我用
`gpio -o 1 /dev/gpio18` 把脚留在了 OUTPUT 且 FUNCSEL=NULL 的半残状态，
下一次进 `line_test` 时 `GPIOC_SETPINTYPE` 又是空操作，所以回读当然是 0。

**教训**：判"外部拉低"之前必须先确认这条线的 FUNCSEL 是 SIO、方向是输出。
修好 FUNCSEL 之后同一段代码回读是 1，接线的嫌疑就洗清了。

## 4. 引脚与接线

| 编码器 | GPIO | 说明 |
|---|---|---|
| CLK (A相) | GPIO18 | 内部上拉，低有效 |
| DT (B相) | GPIO19 | 内部上拉，低有效 |
| SW (按键) | GPIO22 | 内部上拉，按下接 GND |
| VCC | 3V3 | **不要接 5 V**（RP2350 pad 不耐 5 V） |
| GND | GND | 必须共地 |

机械编码器每格走 2 个合法边沿（`ENC_STEPS_PER_DETENT 2`），
`enc_poll()` 返回 ±2 表示一格。

## 5. 两个诊断工具

### 5.1 `encprobe` —— 判指定的三根线通不通

```
nsh> /mnt/xipfs/encprobe 15
encprobe: CLK=18 DT=19 SW=22, sampling 15 s
-- line test --
  CLK: drive high -> read back 1  (line free)
  DT: drive high -> read back 1  (line free)
-- sampling (turn the knob now) --
[     0 ms] CLK=1 DT=1 SW=1  (raw 0x7)
[   842 ms] CLK=0 DT=1 SW=1  (raw 0x3)
-- summary --
  CLK: low=48 high=352
  DT: low=48 high=352
  SW: low=0 high=400
  width changes: 16
  verdict: line is alive
```

判读：

- `drive high -> read back 1` = 线自由可用；回读 0 = 确实被外部按住；
- `width changes: 0` = 采样期间一个电平都没变；
- `verdict: line is alive` = 通了。

### 5.2 `encscan` —— 不知道接错到哪时用

把所有能安全当输入的 GPIO（20 根）全开成带上拉输入，3 ms 扫一遍，
谁变了就打印谁。

**必须跳过的脚**（这份名单是踩过坑换来的）：

| 脚 | 为什么不能碰 |
|---|---|
| 6 / 14 / 25 | **板级 `src/rp23xx_gpio.c` 注册的**，它的 `go_setpintype` 是 NULL，改 pintype 会命中 `DEBUGASSERT` → panic → USB 掉线 |
| 12 / 13 | UART0 TX/RX，控制台 |
| 17 / 20 | I2C0 SCL/SDA，屏幕 |
| 23 / 24 | SMPS 模式 / VBUS 检测，复位时采样 |

怎么认谁归谁：`/proc/gpio` 的**最前面三行**（gpio25 / gpio6 / gpio14）就是板级
那份注册的，剩下的才是功能完整的 `rp23xx_gpio_dev.c`。

```
nsh> /mnt/xipfs/encscan 30
encscan: 20 pins armed (pull-up input), sampling 30 s
TURN THE KNOB AND PRESS THE SWITCH NOW
idle levels: 0=1 1=1 2=1 3=1 4=1 5=1 7=1 8=1 9=1 10=1 11=1 15=1 16=1
             18=1 19=1 21=1 22=1 26=1 27=1 28=1
[  4213 ms] gpio21 1 -> 0        ← 例如这样就是接在 21 上
-- summary --
pins that moved: gpio21(6)
verdict: found live lines -- the knob is on the pins listed above
```

## 6. 日志怎么取回来

两个工具都写 `/mnt/xipfs/ENCLOG`（覆盖写）。串口只用来显示，
**不要用串口传文件**。

```powershell
.\build\rpfm_fs.exe get /ENCLOG E:\tmp\ENCLOG
```

## 7. 接线通了之后的验收清单

1. `encprobe` 转轴时 `width changes` 大于 0；
2. `/oled_ui --enc &` 转一格打印 `enc: step ±2`；
3. 手感：顺时针 = 下一项（`step > 0` → `LM_KEY_DOWN`）。
   反了就把 `oled_ui.c` 的 `port_keys()` 里 `LM_KEY_DOWN` / `LM_KEY_UP` 对调；
   如果一格跳两项或漏格，调 `enc.c` 的 `ENC_STEPS_PER_DETENT`（现在是 2）。

## 8. 复现构建

```bash
# WSL 里
export MSYS_NO_PATHCONV=1
bash nuttx-build/tmp/mkapp.sh oled_ui
bash nuttx-build/tmp/mkapp.sh encprobe
bash nuttx-build/tmp/mkapp.sh encscan
```

```powershell
# PowerShell 上传（HID，不走串口）；注意远端路径要以 / 开头
.\build\rpfm_fs.exe put nuttx-build\tmp\oled_ui.elf  /oled_ui
.\build\rpfm_fs.exe put nuttx-build\tmp\encprobe.elf /encprobe
.\build\rpfm_fs.exe put nuttx-build\tmp\encscan.elf  /encscan
```

`rpfm_fs put` 的远端路径写成 `oled_ui`（不带 `/`）会返回 `LFS_ERR_INVAL`，
必须写 `/oled_ui`。

---

## 9. 第二轮：有反应之后的"灵敏度低"和"动几次就卡死"

第一轮修完之后旋钮能用了，但用户报了两个新症状。两个都不是编码器本身的问题。

### 9.1 "要转得很快才有反应"

三个原因叠在一起：

**a. 采样点太少。** 主循环 `usleep(5*1000)` 想跑 200 Hz，但刷一页屏要 2 ms、
一帧全刷要 30 ms，真实循环只有十几到几十赫兹。一格机械定位的边沿只持续
几百微秒，10 ms 一次轮询中间三四个边沿整个丢掉。

**b. 想用线程补采样，但补不了。** `CONFIG_USEC_PER_TICK=10000`，
`nxsched_usleep()` 实际是 `nxsched_ticksleep(USEC2TICK(usec))`，而
`USEC2TICK` 是**向上取整**：

```c
#define USEC2TICK(usec)  div_const_roundup(usec, USEC_PER_TICK)
```

所以 `usleep(500)` = 1 tick = **10 ms**。起一个"500 µs 采样线程"在单核上
就是纯空转，只是偷 UI 的时间。

**c. 12 ms 去抖窗口。** 事件走 `read_keys` 掩码时，LUMEN 的 FSM 要求掩码
保持超过 `LM_KEY_DEBOUNCE_MS`(12 ms) 才认一次。一圈 40 格至少 480 ms。

修法：

- 采样点塞进刷屏路径 —— `sh1107_page.c` 每发一段 I2C 之前调 `enc_pump_hw()`。
  一页 16 段 → **~5 kHz** 采样，而且不占额外 CPU（CPU 本来就在等 I2C）。
- 画面静止时没有 I2C，用 `enc_burst_us(500)` 忙采样补上。
  **循环里不能放 `usleep`**，理由同上：`usleep(50)` 也是 10 ms。
- 编码器事件直接 `lm_ui_post(&s_ui, LM_KEY_NEXT/PREV, LM_PRESS)`，
  绕开掩码那条 12 ms 去抖。四状态表本身就只认合法的一步、累计两格才算一格，
  已经够稳，没必要再套一层时间窗。

### 9.2 "操作几次之后卡死"

真凶在 `rp23xx_i2c_send()`：

```c
for (i = 0; i < msg->length - 1; i++)
  {
    while (!(i2c_reg_read(priv, RP23XX_I2C_IC_STATUS_OFFSET)
             & RP23XX_I2C_IC_STATUS_TFNF))
      ;
    ...
  }

/* 只有最后一个字节之前才启动看门狗 */
wd_start(&priv->timeout, I2C_TIMEOUT, rp23xx_i2c_timeout, ...);
```

这个 `while` **没有超时**，看门狗在它之后才启动。硬件 FIFO 深度是
`I2C_FIFO_MAX_SIZE 16`，所以：

- 消息长度 ≥ 18 → 必然要等硬件腾位置 → 一旦从机拉住 SCL（屏掉电、总线毛刺、
  某次 ACK 丢失），循环永不退出，**应用永久挂住**；
- 逐字节的 `txn2()`（消息长 2）安全但太慢：一页 130 次 ioctl。

折中：**每段 8 个数据字节**（消息长 9），永远填不满 FIFO，那条自旋一次都
不执行，每段都有独立看门狗。一页 130 次 ioctl 降到 16 次，一帧全刷从
2080 次降到 256 次。

再加一道闸：连续 3 次 I2C 失败就停发面板写入。否则"每笔都等满 20 ms
看门狗"会让一页 320 ms、整屏 5 秒，看着和死机一样，而主循环其实还在转。

### 9.3 还有一个"看着像卡死"的假象

`port_power()` 原来是个空函数。LUMEN 在长按回主页（`LM_KEY_BACK` +
`LM_LONG`）时会 `lm_sleep()` 把面板关掉，因为我们没真的发 `0xAE`，
屏幕就**停在最后一帧不动**，和卡死一模一样。现在真的发 `0xAF`/`0xAE`。

### 9.4 验收

```
nsh> /mnt/xipfs/oled_ui --enc &
enc: CLK=1 DT=0 SW=1
oled_ui: encoder ready (sampled during I2C)
oled_ui: 128x128 LUMEN, 5 carousel pages
```

- 慢转一格就动一格（不用快转）；
- 连续转几十格不卡；
- 长按回主页之后屏熄、短按能唤醒。

上一轮那个 `--enc` 打印 `enc: step ±1` 的调试输出**已经删掉**，原因见 §11.2
（它本身会把界面冻死）。

---

## 11. 第三轮：转两圈就冻结 —— printf 把主循环堵死了

用户报的症状非常具体：**"稍微转几圈整个界面就卡死"**，而且
**"每次你操作一次 NSH，它就可以好两下，过段时间转两圈又卡死了"**。

第二句就是判据。串口被读一下就活、没人读就冻 —— 这不是死机，是**写阻塞**。

### 11.1 真因

`pump_encoder()` 里有一段 `--enc` 调试打印：

```c
while ((step = enc_step_pop()) != 0)
  {
    if (s_enc_dbg) printf("enc: step %d\n", step);   /* ← 元凶 */
    lm_ui_post(...);
  }
```

`/dev/ttyACM0` 的发送缓冲有限，这颗板子的 USB 控制台**没有流控**。连转几圈
就是几十行/秒往它灌；缓冲满且对面没人读时，`write()` 直接阻塞 —— 不是丢日志，
是整个任务停在 `write()` 里。主循环一停，屏幕就冻在最后一帧。

这时敲一下 NSH，读走缓冲腾出空间，它又"活两下"，然后再次写满。循环往复。

同样的地雷还有一处：`sh1107_flush_pages()` 的熔断分支
`printf("sh1107: %d i2c errors, panel paused 1s\n")` —— 熔断每秒重新进来一次，
总线真坏了就是每秒一行。

为什么前几轮没出现：`--walk` 模式日志写文件（`/WALKLOG`），不往控制台打。
只有加了 `--enc` 的那两版才会踩到。

### 11.2 修法

- `pump_encoder()` 的 `printf` 整段删除，`--enc` 参数也一起删（留着就是留雷）。
  要观察格数请用 `encprobe`，它自己写 `/ENCLOG`，不碰控制台。
- 熔断分支只记状态不打印（`sh1107_errors()` 仍然可读，`--walk` 判据一直用它）。
- **不要试图 `setvbuf(stdout, NULL, _IOLBF, 0)` 改成行缓冲**：`setvbuf` 不在
  模块可用的符号表里，ELF 加载直接 `command not found`。试过，已撤。

### 11.3 判据（可复现）

```
nsh> /mnt/xipfs/oled_ui &
/mnt/xipfs/oled_ui [11:100]
enc: CLK=0 DT=0 SW=1
oled_ui: encoder ready (sampled during I2C)
oled_ui: 128x128 LUMEN, 5 carousel pages
```

界面跑起来之后，每 3 秒敲一次回车，连续 30 秒：

```
t= 3s echo=OK    t=18s echo=OK
t= 6s echo=OK    t=21s echo=OK
t= 9s echo=OK    t=24s echo=OK
t=12s echo=OK    t=27s echo=OK
t=15s echo=OK    t=30s echo=OK      存活 10/10
```

UI 运行期间 `rpfm_fs ls /`（HID）也正常。用户确认：**"这一次不冻结了"**。

### 11.4 顺带修掉的另一类"冻结/撕裂"

排查过程中发现板子上同时跑过 **两个** `oled_ui` 实例（PID 7 和 9），抢同一个
`/dev/i2c0`。两个进程交替写同一块面板的页地址/列地址，画面上就是**严重撕裂**。
以后复现前先 `ps` 确认只有一个实例；`kill <pid>` 可以单独停掉。

### 11.5 另一类"冻结"：整机重启，不是 app 崩溃

本章讲的都是 **app 活着但不再刷屏**。还有一类现象长得几乎一样，
但成因完全不同 —— 那是**整机复位**（`uptime` 归零、`ps` 里进程消失）。

肉眼如何区分：先 `cat /proc/uptime`。

- 数值继续增长、`ps` 里有 `oled_ui` ⇒ 是冻结，看本章
- 数值归零、`ps` 里没有 `oled_ui` ⇒ 是整机重启，看
  [`NuttX_整机重启排查.md`](NuttX_整机重启排查.md)

后者已证实看门狗真的会复位整机（实测第 9.3 秒把串口打断），
而且复位后板上没有任何东西把界面拉起来，所以看起来像"砖了"。

---

## 12. 解码算法：换成 PaulStoffregen/Encoder 那张表

第一轮的 `g_quad` 是 4×4、只记"上一次 AB"，配合 `s_accum >= 2` 判一格。
它有两个结构性缺陷：

**a. 漏采中间态时直接丢弃。** 旧表把 `00 -> 11` 判成 0（"这一格不存在"）。
采样点挂在 I2C 段之间、间隔本来就不均匀，手慢转极容易正好跳过 `01`，
丢掉的那一格再也补不回来 —— 表现就是**"扭一下没反应，再扭一下才过去"**。

**b. 累加器硬清零。** `s_accum = 0`，一格如果只采到 3 个边沿，剩下 1 个
永久丢失；下一格只需要再攒 1 个边沿，于是产生奇偶漂移。

现在的表抄 `refs/AAL-EC11-master/EC11.hpp`（Aleh Dzenisiuk，117 行）和
PaulStoffregen/Encoder 的同一个思想（MegaMIDI 用的就是后者）：**"跳过中间态"
不是 0，而是 ±2**。

```
    新   新   旧   旧
    pin2 pin1 pin2 pin1  值
    0    0    0    0      0
    0    0    0    1     +1
    0    0    1    0     -1
    0    0    1    1     +2   ← 跳过了一个中间态
    0    1    0    0     -1
    0    1    0    1      0
    0    1    1    0     -2   ← 跳过了一个中间态
    0    1    1    1     +1
    1    0    0    0     +1
    1    0    0    1     -2
    1    0    1    0      0
    1    0    1    1     -1
    1    1    0    0     +2
    1    1    0    1     -1
    1    1    1    0     +1
    1    1    1    1      0
```

关键在于这张表是**路径积分**：一格的四次跳变加起来一定等于 ±4，与中途
有没有漏采无关。

```
顺时针一格 11→01→00→10→11：
    11→01 +1   01→00 +1   00→10 +1   10→11 +1   合计 +4

漏了 01，只看到 11→00→10→11：
    11→00 +2   00→10 +1   10→11 +1              合计 +4，仍是一格
```

位置用四分之一步整数记账：`s_pos` 是累计位置、`s_emitted` 是已上报的整数，
差值 / 4 就是要补的事件数，余数留在账上 —— 永不丢账。用 Python 把所有
采样密度都验过：

| 一格里采到的中间态 | 结果 |
|---|---|
| 01, 00, 10（采全） | 1 格 |
| 01, 00 / 00, 10（漏一个） | 1 格 |
| 只采到 00 | 1 格 |
| 只采到 01 或只采到 10 | 0 格（账留着，下一格补齐） |
| 连扭 5 格、每格只采 00 | 正好 5 格 |

`enc_pump_hw()` 也改成一次可以入队 N 格（快转时不再把 N 压成 1）。

---

## 10. 自动走查：不再"写完界面没人跑一遍"

界面只验证"能显示"是不够的。每一条菜单路径、每一个叠层、每一次进出动画，
都得有人真的走一遍并且能"看见"走的结果。人不在的时候，让 MCU 自己走。

### 10.1 一条命令跑完

```bash
python nuttx-build/run_walk.py
```

它做的事：起串口 → 下发 `/mnt/xipfs/oled_ui --walk` → **实时转发** MCU
每一步的输出 → 等 `WALK-OK` / `WALK-FAIL` → 用 HID 把 `/WALKLOG` 和
20 张帧缓冲截图取回 `nuttx-build/walkout/` → 打印 PASS/FAIL。

```
W [256430] walkthrough complete               depth=1 page=SPFM  ov=0 tr=0 fps= 96.0 err=0
W WALK-OK shots=20 bad=0
oled_ui: exit

== verdict ==
  walk:      OK
  evidence:  .../nuttx-build/walkout (20 screenshots)
  RESULT:    PASS
```

### 10.2 MCU 侧走的是什么

脚本覆盖全部 5 个图标、Settings 的 3 个条目、Display 的 5 个条目
（含滑条叠层与四档旋转）、toast、确认对话框、About、长按休眠与唤醒，
共 94 步 / 25 张截图。

**每一步都是断言，不是打印日志**：

```c
case WK_CHECK:
  if (w->exp_depth != 0 && s_ui.depth != w->exp_depth)      → ASSERT depth
  if (w->exp_title && strcmp(title, w->exp_title) != 0)     → ASSERT page
  if (w->exp_overlay != 0xff && s_ui.nov != w->exp_overlay) → ASSERT overlays
  if (s_ui.tr.active)                                       → ASSERT settled
```

任一不符立刻计 FAIL 并打 `ASSERT ... got X want Y` + `FAIL at step N`。

### 10.3 走查自己抓到的四个问题

这一轮是**先写断言、再让它红**，四个都是真的：

1. **轮播 sel 是有状态的**，退回来停在原处不会重置成 0。脚本按"每次都从
   0 开始"写，于是第二次进 Settings 时按了几次 NEXT 就跑到 Display 上去
   了 —— 断言立刻报 `ASSERT page: got 'Display' want 'Settings'`。
2. **滑条是叠层不是压栈**：`depth` 不变、`nov` 变 1。原来断言写 depth 4，
   实际 3。
3. **reset 的 toast 要 1.8 s 才消失**，等 2.6 s 断言"叠层已清空"太早。
4. **`--walk` 跑完不退出**，前台进程永远占着 console，后续命令没人接。

另外两个是顺手修的真 bug：

- **I2C 熔断原来是永久锁死**：一次瞬时错误之后这一整次运行再也不写屏，
  屏幕定在最后一帧 —— 外面看就是"卡死"。改成暂停 1 秒后放行一次试探。
- 走查里第一个 NEXT 会打到开机页上被吞掉（`boot_key` 直接 hand_off），
  整个脚本从此错开一格。加了 `WK_HOME` 闸门：等栈顶变成 SPFM 且转场
  落定才开始。

### 10.4 截图人工核对（这一步也不能省）

20 张 ASCII 帧缓冲都在 `nuttx-build/walkout/`。核对过的几处：

| 截图 | 内容 | 结果 |
|---|---|---|
| WSHOT00 | 轮播主页（标题 SPFM、状态栏、图标框、页点） | ✅ |
| WSHOT03 | Settings 菜单（三条：Display / Toast / Reset defaults） | ✅ |
| WSHOT04 | Display 子菜单（四条 + 数值列 + 滚动条） | ✅ |
| WSHOT12 | 确认对话框 + 按下态按钮高亮 | ✅ |
| WSHOT15 | About 页（圆环图标 + 四行信息） | ✅ |
| WSHOT17 | 长按休眠后「全黑」 | ✅ 0 个亮像素 |

`WSHOT17` 的 0 像素是最硬的一条：面板真的被 `0xAE` 关掉了，不是画了黑图。
