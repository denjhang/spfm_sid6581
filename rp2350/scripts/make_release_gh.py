"""建 v1.10 的 GitHub release 并上传两个 zip。

没有 gh CLI，token 从 git credential 取（沿用 v1.3/v1.4 的做法）。
坑：body 里的 Windows 反斜杠要写 \\，或者用 chr(92) 拼。
另：用 urllib 而不是 curl —— 后者在本机对 GitHub 的 TLS 链不稳。
"""
import json
import subprocess
import urllib.request

REPO = "denjhang/spfm_sid6581"
TAG = "rp2350-v1.10"
NAME = "RP2350A 直驱 SID 6581 v1.10：共享总线收敛成一个写入口"

BODY = r"""共享并行总线现在只有一个写入口，而且在 Core 1。这一版修掉了一个
潜伏的跨核竞态，并把"加第三种芯片"变成加一个函数 + 一行注册。

## 修的是什么

老的 YM/AY 通路在 **Core 0** 直接往 PIO 的 TX FIFO 塞字：

```c
write_reg_ym(...) -> ym2413_pio_write_reg(sid_hw_bus_pio(), sid_hw_bus_sm(), ...)
write_reg_ay(...) -> ay8910_pio_write_reg(sid_hw_bus_pio(), s_ay_sm, ...)
```

`s_ay_sm` 从来没被 `pio_claim_unused_sm()` 过，值是 0 —— 而 `s_bus_sm` 也是 0
（第一个被 claim 的）。所以所谓"AY 专用状态机"其实和 SID 是同一个 SM、同一条
FIFO，两个核各自往里塞。

一次 SID 写要连推 **17 个字**（3 地址 + 12 hold + 2 数据 + idle）。Core 0 插进来
的 7 个 YM 字可以落在任意位置，总线上于是出现"地址相位是 SID、数据相位是 AY"
这种谁也不认的写入。

潜伏只是因为主机从来没发过 `CMD_WRITE_AY`。

## 怎么修的

新增 `src/bus_sink.c` / `bus_sink.h`：

```
HID 回调 (Core 0)
   |  bus_sink_push(chip_id, slot, addr, data)
   v
1024 深 SPSC 队列
   |  peek() 返回 due = now
   v
sched (Core 1)  ——  和 SID 源按绝对时刻一起排序
   |  fire()
   v
chip->write(slot, addr, data)   <- 芯片自己的时序
```

三个直接收益：

1. Core 0 里再也没有一行代码能碰到 PIO FIFO。一次 SID 写的那 17 个字是原子的。
2. `s_ay_sm` 这个"假独占"的槽位删掉了。**AY 和 SID 共用一个 SM 是对的**，
   因为写已经被 `sched` 串行化。
3. 加第三、第四种芯片不改架构：一个 `write_reg_*` 函数 +
   `bus_sink_register()` 一行。`CMD_WRITE_REG` / `CMD_WRITE_AY` 的线格式
   一个字都没改。

## 一个必须记住的细节

`bus_sink_push()` 一开始设计成"永远入队"，那会**死锁**：老的 `vgm_player.h`
本身就在 Core 1 里跑，它推一个写就会排在自己后面 —— 而它此刻正卡在 `fire()`
里等这条执行完。

所以实现里有一个 `get_core_num() != 0` 分支：Core 1 上下文直接调底层回调。
这是安全的，因为调度器同一时刻只让一个源 `fire()`。

## AY：只保留架构和接口，没有上板

AY 这条通路的**接口是完整的**：芯片表、排队、sched 排序、`/CS` 选择、
`ay8910_pio_write_reg()` 的时序，全在：

```c
static const bus_chip_t s_chip_ay = { .name = "ay8910", .write = write_reg_ay };
s_id_ay = bus_sink_register(&s_chip_ay);
```

这一版**没有在板子上播过 AY**，因为（a）板上没接 AY8910，（b）主机侧还没有
发 `CMD_WRITE_AY` 的代码。将来接上只需要三件事，都不涉及 `bus_sink`：

1. 主机发 `CMD_WRITE_AY`（`payload = [slot,reg,data] x N`）；
2. 确认 `s_ay_delay_100ns` 的默认值适合实际的 AY 时钟（现在 10 = 1 us）；
3. 用 `CMD_SID_STEP` 那套思路确认 /WR 窗口。

## VGM 通路的现状

`vgm_player.h` 保留，但文件头写清了它现在的状态：

- `core1_vgm_main()` **没有调用者**（Core 1 是 `sched_run()`），是死代码。
- 而且**不能**靠复活它来恢复 VGM：它直接调 `write_reg_ay()`，等于开第二个
  写者，正好把这一版修掉的竞态请回来。正确形状是 Core 0 解析 VGM 后
  `bus_sink_push()`，或者写一个 `vgm_source.c` 挂到 `sched` 上。
- 保留原因：SCC 模拟器、mixer、静音表、DAC PWM 初始化都要复用。

## 上板实测

- `sid\Golden_Axe.sid` 8 s：q 稳定在 1978~2006，stalled-on-full=0
- `sid\Great_Giana_Sisters-rsid.sid` 8 s（中断驱动 + digi）：正常
- `sid\turboutrun.sid` 8 s：正常
- `run /APPS/DEMO.ELF` -> entry `0x20040005`，`app_main 0xA5A5045A`（重定位）
- `hidbench`：6328 帧/s
- 体积：text 75,528 / bss 109,808（比 v1.9 的 75,160 只多了 368 字节）

## 必须重烧固件

uf2 md5 `27965c57f5b8354953f4cecaa200187a`。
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
    for path, ctype in [
        ("spfm_sid6581-rp2350-v1.10-bin.zip", "application/zip"),
        ("spfm_sid6581-rp2350-v1.10-src.zip", "application/zip"),
    ]:
        import os
        size = os.path.getsize(path)
        h2 = dict(hdr)
        h2["Content-Type"] = ctype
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
