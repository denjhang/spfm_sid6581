"""建 nuttx-v1.4 的 GitHub release 并上传 bin/src 两个 zip。

没有 gh CLI，token 从 git credential 取。
坑：body 里的 Windows 反斜杠要写 \\，或者用 chr(92) 拼。
"""
import json
import os
import subprocess
import urllib.request

REPO = "denjhang/spfm_sid6581"
TAG = "nuttx-v1.4"
NAME = "NuttX on RP2350 v1.4：底层一次开完 + 热加载 app + 屏幕点亮"

BODY = r"""这一版把"每改一点东西就要重烧固件"这件事彻底关掉了。底层一次开完，
之后点灯、刷屏、改颜色全走 `/dev/*` 或热加载的 ELF app。

## 一句话结论

| 能力 | 设备 / 方式 | 上机验证 |
|---|---|---|
| 任意 GPIO | `/dev/gpio0` … `/dev/gpio29`（27 个） | ✅ `gpio -o 1/0 /dev/gpio25` |
| GPIO 总览 | `cat /proc/gpio` | ✅ 27 行 |
| I2C0（SDA=20 / SCL=17） | `/dev/i2c0` | ✅ 屏 ACK |
| 4 颗 WS2812（GPIO16） | `/dev/leds0` | ✅ write=16 |
| ELF 热加载 | `nsh> /mnt/xipfs/<app>` | ✅ 7 个 app 全跑通 |
| SH1107 128x128 屏 | 热加载 ELF | ✅ 16 页点亮 |
| 板载灯永久熄灭 | `LED_STACKCREATED` 改 0 | ✅ 跨任务不复亮 |

固件 `nuttx-usbnsh-all.uf2`，573,952 B，md5 `d02fa66379916553739a656f13abc033`，
FLASH 286,772 B / RAM 70,160 B。

## 底层的三笔硬账

### 1. 上游没有 GPIO 字符设备下半部，得自己写

`drivers/ioexpander/gpio.c` 是上半部，下半部要板级实现，而
`boards/arm/rp23xx/` 里一个都没有。新增 `rp23xx_gpio_dev.c`，把 27 条线
（跳过 23/24/29 三个系统脚）注册成 `/dev/gpioN`。

**关键设计：注册不碰任何一个 pad。** FUNCSEL、方向、上下拉只在第一次
write 时才配置。所以覆盖全 30 条线也不会抢走 I2C 的 20/17、WS2812 的 16
或 PIO 占着的线。

### 2. 板载灯关不掉，是内核自己在点

`arch/arm/src/common/arm_createstack.c:198` 在**每创建一个任务**时调
`board_autoled_on(LED_STACKCREATED)`，而 board.h 把它映射成 `1`（ON）。
所以任何程序把灯关了，一退出、下一个任务起来，灯又亮。

改两行（`LED_STACKCREATED` → 0，早初始化 `put(false)`）之后彻底解决。
`gpio -o 0` 那句 "Verify: Value=0" 一直是假象——它读 `SIO_GPIO_IN`
（焊盘电平），输出驱动关掉时读到的和锁存器无关。

### 3. `i2c_msg_s.frequency` 不填，长包必挂

填 0 时 `rp23xx_i2c_setfrequency()` 拿 0 算出垃圾分频。症状是 1 字节探测
能过、128 字节的屏页直接 `TX_ABRT` 返回 `-ENODEV`。
**所以"探测 ACK 了"不能当作"I2C 配置正确"的证据。**

## 七个热加载 app（都不需要烧固件）

| app | 作用 | 大小 |
|---|---|---|
| `hello` | 最小可用 | 2,072 B |
| `gpiotest` | GPIO + WS2812 + I2C 三合一冒烟 | 2,908 B |
| `oled` | SH1107 128×128 屏，25 条初始化命令 + 5×7 字库 | 3,620 B |
| `gpiodump` | 直接读 SIO / IO_BANK0 / PADS 寄存器 | 2,516 B |
| `ledoff` | 关灯并给出寄存器级证据 | 2,292 B |
| `ledprobe` | 同任务内轮询，区分"退出后复位"与"没写进去" | 2,304 B |
| `watch` | 定时采样 SIO_OUT/SIO_OE，变化才打印 | 1,936 B |

源码全在 `nuttx-build/nuttx-patch/apps/`，一键编译：
`bash nuttx-build/tmp/mkapp.sh <name>`。

## 三个坑，都写进文档了

1. **ELF 栈只有 2 KB**（`CONFIG_ELF_STACKSIZE=2048`）。OLED 的 2 KB 帧缓冲放
   栈上一进 main 就溢出，**现象是敲完命令什么都不打印**（任务直接死了，
   不是报错）。改 `static` 或 Makefile 里 `STACKSIZE = 4096`。
2. **`MODULE = m` 不能少**，否则打出来的是静态可执行文件，put 上去跑不了。
3. **SIO 的 SET/CLR 不是相邻 +4**：`OUT 0x10` / `OUT_SET 0x18` /
   `OUT_CLR 0x20`。第一版按 +4 把 CLR 写成 0x18，于是"关灯"其实又置位一次。

## 包里有什么

- `firmware/nuttx-usbnsh-all.uf2` —— **要烧的就是它**，573,952 B，md5 `d02fa663…`
- `firmware/nuttx-usbnsh-all.config` —— 完整 `.config`，覆盖后可直接重编
- `firmware/nuttx-recovery-cdc-only.uf2` —— **救砖用**
- `firmware/prev-v1.3-heartbeat.uf2` —— 上一版，留作对照
- `host/rpfm_fs.exe` —— 文件传输客户端（ls / put / get / rm / stat / run）
- `host/rpfm_bootsel.exe` —— 免按键进 BOOTSEL
- `host/hidbench.exe` —— 帧率上限
- `apps/` —— 七个**已编好**的 ELF，直接 put 上去就能跑
- `docs/` —— 六份文档，含热加载应用开发指南

## 用法

```powershell
# 1. 烧固件（只需一次）
.\host\rpfm_bootsel.exe
copy firmware\nuttx-usbnsh-all.uf2 H:\nuttx.uf2

# 2. 传 app（以后所有改动都走这一步）
.\host\rpfm_fs.exe put apps\oled /oled

# 3. 跑（COM7，115200，记得拉 DTR/RTS）
nsh> /mnt/xipfs/oled
oled: 16 pages pushed to 0x3c
```

## 还没有的：SID 播放

**这一版仍然不能播 SID。** 这是 NuttX 线唯一的实质缺口，也是唯一还需要
做的事：把 Core 1 从内核调度里剥出来跑硬实时域。那是独立的一件事，
不该混在底层改动里。

## 构建

```bash
export MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*'
wsl -d Ubuntu-24.04 -- bash /path/to/nuttx-build/apply_hiddev.sh
wsl -d Ubuntu-24.04 -- bash /path/to/nuttx-build/tmp/rebuild.sh
```

`apply_hiddev.sh` 是幂等的，重复跑不会重复插入；板载灯的补丁
（`ledoff_patch.py`）也挂在里面。

坑：PATH 里**不能带括号**，否则 WSL 的 bash 报
`syntax error near unexpected token '('` —— 所以 PATH 必须写死在脚本里。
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
