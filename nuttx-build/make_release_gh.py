"""建 nuttx-v1.4 的 GitHub release 并上传 bin/src 两个 zip。

没有 gh CLI，token 从 git credential 取。
坑：body 里的 Windows 反斜杠要写 \\，或者用 chr(92) 拼。
"""
import json
import os
import subprocess
import urllib.request

REPO = "denjhang/spfm_sid6581"
TAG = "nuttx-v1.5"
NAME = "NuttX on RP2350 v1.5：所有外设一次开全（SPI/I2C/PWM/ADC/RTC/TIMER/SD/FIFO）"

BODY = r"""这一版把所有能直接控制硬件的接口一次开完。**53 个设备节点**，之后加功能
只 `put` 一个 ELF，不再碰固件。

## 设备节点（`nsh> ls /dev` 实测）

```
adc0  console  gpio0..gpio29(27个)  i2c0  leds0  log  mmcsd0  null
pwm0..pwm7  random  rpflash  spi0  spi1  timer0  timer1  ttyACM0
watchdog0  zero
```

固件 `nuttx-usbnsh-all.uf2`，640,512 B，md5 `9bda20a6dac66afef371fa1ee440a4e8`。
text 319,740 / RAM 71,104，FLASH 占 62%（512 KB 分区），余量 200 KB。

## 一次性开全的外设

| 外设 | 节点 | 引脚 | 验证 |
|---|---|---|---|
| GPIO | `/dev/gpioN` ×27 | 全 | ✅ `gpio -o 1/0` |
| I2C0 | `/dev/i2c0` | SDA20 / SCL17 | ✅ 屏 ACK + 16 页 |
| SPI0 | `/dev/spi0` | 0/1/2/3 | 节点在 |
| SPI1 | `/dev/spi1` | RX28 CS25 SCK26 TX27 | 节点在 |
| PWM ×8 | `/dev/pwm0..7` | `-1`（不占脚） | 节点在 |
| ADC | `/dev/adc0` | 温度通道 | ✅ 有数据 |
| TRNG | `/dev/random` | — | 节点在 |
| RTC | — | — | ✅ |
| TIMER0/1 | `/dev/timer0,1` | — | ✅ |
| SD 卡 | `/dev/mmcsd0` | 走 SPI1 | 节点在（无卡） |
| WS2812 ×4 | `/dev/leds0` | GPIO16 | ✅ write=16 |
| UART0/1 | — | TX12/RX13、TX4/RX5 | 编译启用 |
| DMA | — | — | ✅ |
| FIFO + tmpfs | `/dev/scr` | — | ✅ |
| syslog | `/dev/log` | — | ✅ |
| ELF 热加载 | 任意 `.elf` | — | ✅ 8 个 app |
| nsh 工具 | `i2c` / `spi` / `cpuload` | — | ✅ |

## 两个必须自己写的板级文件

### 1. 上游没有 GPIO 字符设备下半部

`drivers/ioexpander/gpio.c` 是上半部，下半部要板级实现，而 `boards/arm/rp23xx/`
一个都没有。新增 `rp23xx_gpio_dev.c`。

**注册不碰任何 pad**：FUNCSEL / 方向 / 上下拉只在第一次 write 时配置。所以
覆盖 27 条线也不会抢走 I2C / SPI / WS2812 / PIO 的脚。

### 2. 上游没提供 SPI 卡检测回调

`CONFIG_SPI_CALLBACK` 被 `MMCSD_SPI` 自动选中，`rp23xx_spi.c` 把这个 op 指向
`rp23xx_spi0register` / `rp23xx_spi1register`，**这两个函数上游从来没写**。
所以 SPI + SPI 卡一起开必然链接失败。

新增 `rp23xx_spicallback.c`：接受注册、永不触发（板上没接检测脚）。
返回 `-ENOSYS` 更糟 —— mmcsd 会当成探测失败，卡永远挂不上。

## 引脚冲突怎么处理的

30 个 GPIO、外设合法脚表固定，必然重叠。原则是**能挪就挪，不能挪就把输出设成
`-1`（驱动照注册、节点照存在、只是不驱脚）**：

| 冲突 | 处理 |
|---|---|
| UART0 默认 TX0/RX1 vs SPI0 RX0/CS1 | UART0 挪到 12/13 |
| ADC 通道0-3 = GPIO26-29 vs SPI1 的 28/26/27 | 只开温度通道 |
| PWM0 默认 A=0、PWM3 默认 A=6 | 8 个 slice 输出全设 -1 |
| I2C1 默认 6/7 vs SPI1 | I2C1 不开 |

## 三个上游限制（不是我漏开）

1. **I2S 开不了**：`rp23xx_i2s.c` 硬要 `SCHED_WORKQUEUE` + `AUDIO`，而板级
   `rp23xx_i2sdev.c` 调的 `audio_i2s_initialize()` 在 `AUDIO_I2S` 下才编，
   开 AUDIO 就链接失败。而且 **RP2350 没有 I2S 外设**，上游是拿 PIO 模拟的。
2. **`mkfifo` 只能建在 `/dev/` 下**：`nx_mkfifo()` 走
   `register_pipedriver()`，只往 `/dev` 命名空间注册。`mkfifo /tmp/scr`
   报 EPERM。
3. **`cat /dev/adc0` 会刷屏不停**：ADC 是流式设备，`read()` 不结束。

## 两个坑，值得单独记

### OLED 屏幕：`i2c_msg_s.frequency` 必须填

填 0 时 `rp23xx_i2c_setfrequency()` 拿 0 算垃圾分频：1 字节探测能过，
128 字节的屏页直接 `TX_ABRT` 返回 `-ENODEV`（`page 0 failed: 19`）。
**所以"探测 ACK 了"不能当作"I2C 配置正确"的证据。**

### 板载灯：`LED_STACKCREATED` 从 1 改 0

`arch/arm/src/common/arm_createstack.c:198` **每创建一个任务**都调
`board_autoled_on(LED_STACKCREATED)`，board.h 映射成 1 就是点亮。
所以任何程序关了灯，一退出、下一个任务起来就又亮。

## 包内容

- `firmware/nuttx-usbnsh-all.uf2` —— **要烧的就是它**
- `firmware/nuttx-usbnsh-all.config` —— 完整 `.config`
- `firmware/nuttx-recovery-cdc-only.uf2` —— **救砖用**
- `host/rpfm_fs.exe` —— `ls` / `put` / `get` / `rm` / `stat` / `run`
- `host/rpfm_bootsel.exe` —— 免按键进 BOOTSEL
- `apps/` —— 8 个已编好的 ELF：`hello` `gpiotest` `oled` `oled_console`
  `gpiodump` `ledoff` `ledprobe` `watch`
- `docs/` —— 七份文档，含 `NuttX_外设全开清单.md`

## 用法

```powershell
.\host\rpfm_bootsel.exe
copy firmware\nuttx-usbnsh-all.uf2 H:\nuttx.uf2

# 屏幕（折行 + 滚动 + 四向旋转，都是运行时参数）
.\host\rpfm_fs.exe put apps\oled_console /oled_console
nsh> ps > /mnt/xipfs/PSTXT
nsh> /mnt/xipfs/oled_console /mnt/xipfs/PSTXT 90
oled_console: rot=90 lines=38 shown=16 pages=16

# NSH 输出实时上屏（FIFO 必须建在 /dev 下）
nsh> mkfifo /dev/scr
nsh> cat /dev/scr &
nsh> ls / > /dev/scr
```

## 还没有的：SID 播放

**这一版仍然不能播 SID。** NuttX 线唯一的实质缺口：要把 Core 1 从内核调度里
剥出来跑硬实时域。那是独立的一件事。
"""


def get_token():
    out = subprocess.run(
        ["git", "credential", "fill"],
        input=b"protocol=https\nhost=github.com\n\n",
        capture_output=True, check=True,
    ).stdout.decode()
    for line in out.splitlines():
        if line.startswith("password="):
            return line[len("password="):]
    raise SystemExit("no token in git credential")


def main():
    tok = get_token()
    hdr = {
        "Authorization": f"Bearer {tok}",
        "Accept": "application/vnd.github+json",
        "X-GitHub-Api-Version": "2022-11-28",
    }

    payload = json.dumps({
        "tag_name": TAG,
        "name": NAME,
        "body": BODY,
        "draft": False,
        "prerelease": False,
    }).encode()

    req = urllib.request.Request(
        f"https://api.github.com/repos/{REPO}/releases",
        data=payload, headers=hdr, method="POST")
    with urllib.request.urlopen(req) as r:
        rel = json.load(r)
    print("release:", rel["html_url"])

    upload_base = rel["upload_url"].split("{")[0]
    for path in [
        f"spfm_sid6581-{TAG}-bin.zip",
        f"spfm_sid6581-{TAG}-src.zip",
    ]:
        size = os.path.getsize(path)
        h2 = dict(hdr)
        h2["Content-Type"] = "application/zip"
        h2["Content-Length"] = str(size)
        with open(path, "rb") as f:
            req = urllib.request.Request(
                f"{upload_base}?name={path}", data=f.read(),
                headers=h2, method="POST")
            with urllib.request.urlopen(req) as r:
                asset = json.load(r)
        print("asset:", asset["name"], asset["size"], "B")


if __name__ == "__main__":
    main()
