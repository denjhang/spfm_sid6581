"""建 nuttx-v1.3 的 GitHub release 并上传 bin/src 两个 zip。

没有 gh CLI，token 从 git credential 取（沿用 rp2350/scripts/make_release_gh.py 的做法）。
坑：body 里的 Windows 反斜杠要写 \\，或者用 chr(92) 拼。
"""
import json
import os
import subprocess
import urllib.request

REPO = "denjhang/spfm_sid6581"
TAG = "nuttx-v1.3"
NAME = "NuttX on RP2350 v1.3：心跳灯恢复（GPIO25，500 ms）"

BODY = r"""v1.2 把文件传输修好了，但板子"活着还是死了"只能靠插 USB 看枚举。这一版
把心跳灯加回来：**GPIO25 每 500 ms 翻转一次**，和裸机 v1.9 的节奏完全一致。

## 一句话结论

| 检查项 | 结果 |
|---|---|
| 心跳 | 目视正常，500 ms 翻转 |
| `hidbench 0.3` | 6,048 帧/s，fails=0 |
| `rpfm_fs ls /` | 正常 |
| 64 KB 往返 | md5 **一致** |
| 1 MB 往返 | md5 **一致** |

固件 `nuttx-usbnsh-hb.uf2`，551,424 B，md5 `4dc1062817dca7867f550f266773b013`，
FLASH 275,660 B / RAM 65,136 B（比 v1.2 只多 104 字节 FLASH，RAM 不变）。

## 为什么不走 /dev/gpio

`CONFIG_DEV_GPIO` 会带来一个字符设备、一次 ioexpander 注册、外加一个线程，
而实际动作只是往 SIO 写一个位。引脚本来就是我们的：`CONFIG_ARCH_LEDS` 只在
启动（`LED_STACKCREATED` -> 常亮）和 panic（`LED_PANIC` -> 快闪）时碰它，
`LED_IDLE` 在 board.h 里被 `#undef`，运行期没有别人抢。

所以 `rp23xx_heartbeat.c` 直接调 `rp23xx_gpio_put()`。这条路径不会阻塞、
不会失败、不会被调度饿死——500 ms 比 flash 驱动的任何中断关闭窗口都长四个数量级。

## 是独立线程，不是并进 usbguard

如果 usbguard 本身卡住，**心跳停下来就是信号**，不能让它一起死。
所以是 prio 90、栈 1 KB 的独立 kthread，和 usbguard 平级：

```
 4     0     0  90 RR       Kthread   - Waiting  Signal      0000968 heartbeat
 2     0     0  90 RR       Kthread   - Waiting  Signal      0001992 usbguard
 3     0     0 110 RR       Kthread   - Waiting  Semaphore 0004048 fscmd
```

心跳 + 10 s 硬件看门狗是一对：灯灭了说明软件停了，10 s 后芯片自己复位；
复位后灯又开始闪，就说明它活过来了。

## 待查：写侧速度掉了，读侧反而更快

| | v1.2 | v1.3 |
|---|---|---|
| 1 MB 上传 | 12,598 ms（81 KB/s） | 19,066-20,037 ms（**54 KB/s**） |
| 1 MB 下载 | 10,987 ms（93 KB/s） | 9,640 ms（**106 KB/s**） |
| 64 KB 上传 | 817 ms（78 KB/s） | 1,175-1,195 ms（54 KB/s） |

心跳线程 500 ms 醒一次、写一个寄存器，量级上不可能是原因。**推测**是 xipfs 的
碎片状态：这块卷现在比之前多了一堆文件（`spd` 32 KB、`rb` 2 KB，加上反复
put/rm 留下的空洞），写路径会走 `xipfs_defrag`，而读路径是纯 XIP memcpy、
不受碎片影响，所以读反而更快（缓存更热）。

**这是推测，没测过。** 要确认得在干净卷上重跑一遍。不影响本版发布——
传输的正确性没有任何变化，md5 全部一致。

## v1.2 的能力仍然全在

- **文件传输**：`rpfm_fs.exe ls/put/get/rm/stat/run`，一条命令一次往返、主机侧零轮询
- **卡死自愈**：`/dev/watchdog0`，10 s 超时、1 s 喂一次
- **免按键烧录**：`rpfm_bootsel.exe` 一发就进 BOOTSEL 盘
- **HID + CDC 同时枚举**：`2E8A:1090`，`MI_00` -> COM7，`MI_02` -> HID

## 包里有什么

- `firmware/nuttx-usbnsh-hb.uf2` —— **要烧的就是它**，551,424 B，
  md5 `4dc1062817dca7867f550f266773b013`
- `firmware/nuttx-usbnsh-hb.config` —— 完整 `.config`，覆盖后可直接重编
- `firmware/nuttx-recovery-cdc-only.uf2` —— **救砖用**
- `firmware/nuttx-usbnsh-hidproto.uf2` —— v1.1，留作对照
- `host/hidbench.exe` —— 帧率上限
- `host/qprobe.exe` —— 水位与反压链路
- `host/rpfm_fs.exe` —— 文件传输客户端
- `host/rpfm_bootsel.exe` —— 免按键进 BOOTSEL
- `docs/` —— 两份实测记录（§9 文件传输死因、§10 独创性说明、§11 心跳灯）

## 用法

```
# 免按键进 BOOTSEL，然后拷 uf2
.\host\rpfm_bootsel.exe
copy firmware\nuttx-usbnsh-hb.uf2 H:\nuttx.uf2

# 传文件（路径区分大小写，以 / 开头）
.\host\rpfm_fs.exe ls /
.\host\rpfm_fs.exe put mysong.sid /MYSONG.SID
.\host\rpfm_fs.exe get /MYSONG.SID back.sid
```

## 下一步：I2C 屏幕

屏已经接在 GPIO20（SDA）/ GPIO17（SCL）上了。要开 `CONFIG_RP23XX_I2C0`，
再烧一次固件；之后画法、旋转、字库、折行都能做成能 `put + run` 的 ELF，
不用每次动固件。

## 构建

```bash
export MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*'
wsl -d Ubuntu-24.04 -- bash /path/to/nuttx-build/apply_hiddev.sh --build
```

`apply_hiddev.sh` 是幂等的，重复跑不会重复插入 Make.defs / Kconfig。

坑：`tools/Unix.mk:584` 在没有 picotool 时是 `***` 致命错误（退出码 2），不是警告；
而且 PATH 里**不能带括号**，否则 WSL 的 bash 报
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
        "spfm_sid6581-nuttx-v1.3-bin.zip",
        "spfm_sid6581-nuttx-v1.3-src.zip",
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
