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
