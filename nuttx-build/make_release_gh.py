"""建 nuttx-v1.6 的 GitHub release 并上传 bin/src 两个 zip。

没有 gh CLI，token 从 git credential 取。
坑：body 里的 Windows 反斜杠要写 \\，或者用 chr(92) 拼。
"""
import json
import os
import subprocess
import urllib.request

REPO = "denjhang/spfm_sid6581"
TAG = "nuttx-v1.6"
NAME = "NuttX on RP2350 v1.6：屏幕字形残缺修好，驱动照抄参考代码"

BODY = r"""这一版只改一处，但改对了：**SH1107 的字不再被横切成两半。**

## 根因

原来每页用一个 129 字节的长 I2C 包推送。NuttX 的 rp23xx I2C 驱动给每一次传输
挂 20 ms 看门狗（`arch/arm/src/rp23xx/rp23xx_i2c.c:58`），长包一旦触发超时，
中断里发 STOP，这一页只写进前半截 —— 屏上就是"一行字被横切成两截"。

## 修法：照抄参考代码

参考目录 `refs/rp2350/模块-4针蓝板模块-SH1107/1.5寸4针参考代码/1.5GME128128-01-IIC4P`
里 C51 / STM32 / Arduino 三份的发送原语完全一致：

```c
void OLED_send_cmd(unsigned char c) { start(); write(0x00); write(c); stop(); }
void OLED_send_data(unsigned char d){ start(); write(0x40); write(d); stop(); }
void Column_set(unsigned char c)    { send_cmd(0x10|(c>>4)); send_cmd(0x00|(c&0x0f)); }
void Page_set(unsigned char p)      { send_cmd(0xb0|p); }
```

新增 `sh1107.c` / `sh1107.h` 是这四个函数加 25 条初始化命令的逐行移植，
**每字节一次 I2C 事务（2 字节），一页 128 次**。单次 45 µs，离 20 ms 差三个
数量级，从原理上不可能超时。

老板确认：**"屏幕似乎正常了，没有看见任何残缺不全的字。"**

## 新增自检图案

```
nsh> /mnt/xipfs/oled_console --test
```

先 `OLED_full()` 整屏点亮停 1 s，再 `OLED_clear()` 停 1 s，然后推 16 页全亮、
每页在第 `page*8` 列挖一条暗缝。16 条亮带 + 等距缺口 = 寻址全对；
某页缺口跑偏 = 那页地址错；某条带宽窄不一 = 那页数据没写完。

## 传文件：只走 HID，禁止串口

这一轮踩了一次大坑：用 `dd if=/dev/console` 传 ELF，字节数对不上，`dd` 永久挂住，
NSH 只剩本地回显，看起来跟板子死了一样，只能重新烧录恢复。

**所有文档都改了，硬规定：传文件一律 `build\rpfm_fs.exe`（HID 通道，35 KB/s），
串口只发命令、看打印。**

## 包内容

- `firmware/nuttx-usbnsh-all.uf2` —— 固件没变（md5 `9bda20a6…`），**这次不用重烧**
- `host/rpfm_fs.exe` —— `ls` / `put` / `get` / `rm` / `stat` / `run`
- `host/rpfm_bootsel.exe` —— 免按键进 BOOTSEL
- `host/hidbench.exe` `qprobe.exe` —— 帧率与水压
- `apps/` —— 8 个已编好的 ELF，含新版 `oled_console`（5392 B）
- `docs/` —— 九份文档，新增：
  - `NuttX_屏幕应用_使用说明.md`
  - `NuttX_屏幕驱动_字形残缺定位.md`

## 用法（PowerShell）

```powershell
# 传（不需要任何环境变量，PowerShell 不做路径改写）
.\host\rpfm_fs.exe put apps\oled_console /oled_console
.\host\rpfm_fs.exe run /oled_console

# 带参数 / 看打印，在 COM7 控制台里敲（这不是传文件）
nsh> /mnt/xipfs/oled_console /mnt/xipfs/PSTXT 90
oled_console: rot=90 lines=38 shown=16

# 自检
nsh> /mnt/xipfs/oled_console --test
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
