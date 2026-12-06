# 板载灯为什么一直亮，以及怎么关掉

> **v1.16（2026-12-06）起 §3 和 §5 关于 `/dev/leds0` 的部分作废。**
> 固件关掉了 `CONFIG_WS2812`，`/dev/leds0` 已经不存在；GPIO16 那 4 颗灯改由
> `rp23xx_led.c` 自己装 PIO2 驱动，规则对齐 v1.9 —— 见
> [WS2812状态灯_对齐v1.9.md](WS2812状态灯_对齐v1.9.md)。
> §0-§2 讲的单色心跳灯（GPIO25）仍然有效。

日期：2026-12-01
适用固件：`nuttx-build/nuttx-usbnsh-all.uf2`（md5 `d02fa663…`）

---

## 0. 结论

**灯不是我们点的。** 两处上游代码在点亮 GPIO25，而且都和"任务"有关：

| 位置 | 行为 | 后果 |
|---|---|---|
| `boards/arm/rp23xx/raspberrypi-pico-2/src/rp23xx_boardinitialize.c` | `rp23xx_boardearlyinitialize()` 里 `rp23xx_gpio_put(BOARD_GPIO_LED_PIN, true)` | 上电就一直亮，直到第一个任务起来 |
| `arch/arm/src/common/arm_createstack.c:198` | **每创建一个任务**都调 `board_autoled_on(LED_STACKCREATED)` | 每跑一个 app / 每个内核线程，灯重新亮一次 |

第二处是真凶。`raspberrypi-pico-2/include/board.h` 把状态映射成：

```c
#define LED_STACKCREATED  1  /* Idle stack created      ON */
```

`1` 就是"点亮"。所以任何程序把电平拉低，**只要它退出、下一个任务创建，灯立刻又亮**——
这就是为什么 `gpio -o 0 /dev/gpio25` 看起来生效了、几百毫秒后又亮。

---

## 1. 为什么 `gpio -o 0` 的 "Verify: Value=0" 是假象

`apps/examples/gpio` 写完再读回来，读的路径是 `rp23xx_gpio_get()`，也就是
`SIO_GPIO_IN`。**那是焊盘电平，不是输出锁存器。** 当 `SIO_GPIO_OE` 的对应位是 0
（输出驱动关闭）时，引脚悬空，`GPIO_IN` 读到的东西和锁存器无关。

要判断"到底有没有把灯关掉"，只能看这两个寄存器：

| 寄存器 | 偏移 | 含义 |
|---|---|---|
| `SIO_GPIO_OUT` | `0xd0000000 + 0x10` | 输出锁存器的值 |
| `SIO_GPIO_OE` | `0xd0000000 + 0x30` | 输出驱动使能 |
| `SIO_GPIO_OUT_SET` | `+0x18` | **写 1 置位** |
| `SIO_GPIO_OUT_CLR` | `+0x20` | **写 1 清零** |
| `SIO_GPIO_OE_SET` | `+0x38` | 写 1 使能 |
| `SIO_GPIO_OE_CLR` | `+0x40` | 写 1 关闭 |

⚠️ **SET/CLR 的偏移不是"相邻+4"**：OUT `0x10` / OUT_SET `0x18` / OUT_CLR `0x20`，
中间跳过了 `HI_OUT`。我第一版把 CLR 写成 `0x18`，于是"关灯"其实是**又置位一次**。

---

## 2. 正确做法（已落地）

在 board 定义里改两处，一次解决：

```c
/* boards/arm/rp23xx/raspberrypi-pico-2/include/board.h */
#define LED_STACKCREATED  0  /* was 1 */
```

```c
/* boards/arm/rp23xx/raspberrypi-pico-2/src/rp23xx_boardinitialize.c */
rp23xx_gpio_put(BOARD_GPIO_LED_PIN, false);   /* was true */
```

补丁脚本：`nuttx-build/nuttx-patch/boards/arm/rp23xx/ledoff_patch.py`
（幂等，已挂在 `apply_hiddev.sh` 里）。

### 2.1 上机验证

重烧后：

```
nsh> /mnt/xipfs/gpiodump
SIO_OUT = 0x00000000      ← bit25 = 0
SIO_OE  = 0x02000000      ← bit25 = 1（仍是输出，只是驱动低）
gpio25 OUT=0 OE=1 funcsel=5(SIO) pad=0x00000

nsh> /mnt/xipfs/ledoff
  before   OUT=0x00000000 OE=0x02000000  led25: out=0 oe=1
  oe=0     OUT=0x00000000 OE=0x00000000  led25: out=0 oe=0
  leds0 write 16 bytes, errno 0

nsh> /mnt/xipfs/gpiodump
SIO_OUT = 0x00000000
SIO_OE  = 0x00000000      ← 连输出驱动都关了
gpio25 OUT=0 OE=0
```

**跨任务不再复位**：`ledoff` 退出后再跑 `gpiodump`，`OUT` 仍是 `0x00000000`。
这就是改 `LED_STACKCREATED` 的效果——之前同样两步，第二次 `gpiodump` 会看到
`OUT=0x02000000`。

---

## 3. WS2812 怎么关

`/dev/leds0` 写 **16 个 0 字节**（4 颗 × 4 字节，`WWRRGGBB` 打包进 32 位）就是全黑：

```
nsh> dd if=/dev/zero of=/dev/leds0 bs=16 count=1
```

`ledoff` 里就是这么做的，`write` 返回 16、`errno 0`。

**注意分辨率**：单色心跳灯是 GPIO25 那颗；4 颗 WS2812 在 GPIO16，是另一条链。
你看到的"刺眼"如果只是 1 颗，那是 GPIO25。

---

## 4. 相关工具（都是热加载 ELF，不再烧固件）

| app | 作用 |
|---|---|
| `/mnt/xipfs/gpiodump` | 打印 GPIO16/17/20/25 的 `OUT`/`OE`/`funcsel`/`pad` |
| `/mnt/xipfs/ledoff` | 把 GPIO25 拉低并关闭驱动 + WS2812 写全黑 |
| `/mnt/xipfs/ledprobe` | 清灯后在同一任务里轮询 3 秒，用来区分"退出后被复位"和"根本没写进去" |
| `/mnt/xipfs/watch` | 每 500 ms 采样一次 `SIO_OUT`/`SIO_OE`，变化才打印 |

编译：`bash nuttx-build/tmp/mkapp.sh <name>`，源码在 `nuttx-build/nuttx-patch/apps/<name>/`。

---

## 5. 顺带发现：GPIO16 的 funcsel 会变

重烧后第一次 `gpiodump` 读到 `gpio16 funcsel=31(?)`，第二次是 `6(PIO0)`。
说明 WS2812 的 PIO 程序是**打开 `/dev/leds0` 时才装载**的（`my_open` 里
`rp23xx_pio_add_program`），不是开机就装。所以开机后、第一次写灯之前，
GPIO16 处于未配置状态（funcsel 31 = NULL，高阻）。

这不是缺陷，但意味着**不能假设 `/dev/leds0` 在开机时就已经接管了引脚**。

---

## 6. 相关文档

- `docs/NuttX_底层一次性基线.md` —— 一次性开好的底层与设备节点
- `docs/NuttX_上板操作手册.md` —— COM7 + DTR/RTS、烧录、判活
