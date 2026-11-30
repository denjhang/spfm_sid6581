"""建 nuttx-v1.1 的 GitHub release 并上传 bin/src 两个 zip。

没有 gh CLI，token 从 git credential 取（沿用 rp2350/scripts/make_release_gh.py 的做法）。
坑：body 里的 Windows 反斜杠要写 \\，或者用 chr(92) 拼。
"""
import json
import os
import subprocess
import urllib.request

REPO = "denjhang/spfm_sid6581"
TAG = "nuttx-v1.1"
NAME = "NuttX on RP2350 v1.1：USB HID 跑通 RPFM（6444 帧/s）+ 烧不坏"

BODY = r"""RPFM 协议已经跑在 NuttX 的 USB HID 上了，和 CDC 串口同时枚举、同时可用。
这一版最大的变化是：**USB 再也不会把板子搞成必须人手按键**。

## 一句话结论

| 检查项 | 结果 |
|---|---|
| Windows 枚举 | `USB\VID_2E8A&PID_1090`（Composite）+ `MI_00` CDC → COM7 + `MI_02` HID |
| HID 设备名 | 「符合 HID 标准的供应商定义设备」（不是键鼠，Windows 不去抢） |
| `hidbench.exe 2` | **6444 帧/s，fails=0** → 96,667 事件/s |
| 每帧读回执 | 2989 帧/s → 44,836 事件/s |
| `qprobe.exe` | 空闲 0 → 塞 2000 读到 2000 → 塞到溢出 → 8191（= 容量）→ reset 归零 |
| NSH 控制台 | `uname -a` 正常，COM7 |
| 免按键烧录 | `CMD_BOOTSEL` 一发就进 BOOTSEL 盘 |

对照裸机 v1.9 的 6230 帧/s，NuttX 这边还快 3%，而且 fails 是 0。

## v1.0 为什么炸，这一版怎么修的

上一版三个地方同时错了，症状叠在一起，看起来像"复合设备写不出来"。

**1. HID 多了一个 interrupt OUT 端点。** 仓库自己的 v1.9 用的是 TinyUSB 的
`TUD_HID_DESCRIPTOR` —— 9+9+7 = 25 字节，**只有 IN 端点**。下行一直走 EP0 的
`SET_REPORT`（`rp2350/src/main.c:399` 的 `tud_hid_set_report_cb`）。主机
`WriteFile()` 写一个没有 OUT 管道的 collection 时，Windows 自己把它转成
SET_REPORT —— 实测 6230 帧/s，控制管道从来不是瓶颈。加了 OUT 端点，
Windows 直接拒绝整块枚举（`VID_0000&PID_0002`，`CM_PROB_FAILED_POST_START`）。

**2. CDC 少了 Union functional descriptor。** NuttX 的 `cdcacm_desc.c:652` 把它藏在
`OPTIONAL_UNION_FUNCTIONAL_DESCRIPTOR` 后面，而**全树没有一处定义这个宏**；
TinyUSB 是无条件发的。缺了它 CDC 就是 `FAILED_START`。现在开
`CONFIG_COMPOSITE_IAD` 时一并补上。

**3. 描述符长度从来没算错。** 9（配置）+ 66（CDC）+ 25（HID）= 100，和 v1.9 一模一样。
上一版文档里猜的 `iif` 字符串索引 / IAD `nifs` / 端点号越界三条全错。

还有一个概念错误：**设备类是 EF/02/01 不等于每个功能都要 IAD**。IAD 只给
"一个功能占多个接口"（CDC 那种）用，HID 只占一个接口，v1.9 也没给它。

## 烧不坏：两条免按键退路

v1.0 最大的代价不是炸，是**炸了之后只能人手按按键**。现在两条路都堵死了。

**开机 20 秒没枚举就自己复位。** 新加的 `rp23xx_usbguard.c` 起一个低优先级
kthread（prio 90、栈 2 KB、500 ms 一睡），等 HID 类的 `configured(true)` 回调 ——
它只在主机读完配置描述符、发过 `SET_CONFIGURATION` 之后才被调，也就是"枚举真的
成功了"。超时就 `board_reset(3)`，走 ROM 的
`REBOOT2_FLAG_REBOOT_TYPE_BOOTSEL`。

**一帧 HID 就能进 BOOTSEL。** `CMD_BOOTSEL` 置标志，同一个线程 500 ms 后复位 ——
**不能在中断里直接复位**，那样 USB 会在回执发出前断掉，主机看到死管道。

```
$ ./rpfm_bootsel.exe
BOOTSEL command sent.
（约 1 s 后 H: 出现，卷标 RP2350）
cp nuttx-usbnsh-hidproto.uf2 /h/nuttx.uf2
```

本版两次烧录全部走这条路，一次按键都没按。

## 上行是"拉"不是"推"

HID 只声明了 Input 报表，但设备**从不主动往 IN 端点推**。上行全部由主机
`GET_REPORT(Input)` 拉 —— 就是 `rpfm_link.c` 里 `HidD_GetInputReport()` 一直在做的事。
好处是主机永远不用猜"现在有没有传输挂着"。

回执 64 字节，前 16 字节和裸机完全一致：

```
[0]     ACK seq
[1]     status
[2..3]  buf_level（LE16）
[4..7]  tick（LE32）
[8..11] 已接受的寄存器写入数（诊断）
[12..15] 丢弃事件数（诊断）
```

`qprobe.exe` 读的就是 `buf_level`：实测读到 2000、饱和在 8191、reset 后归零 ——
主机的反压链路（`wait_for_queue_room()`）在 NuttX 上是**真的起作用**，不是空转。

## 端点分配

| 端点 | 用途 |
|---|---|
| EP0 | 控制（CDC 的 line coding + **HID 的全部下行 SET_REPORT**） |
| EP3 IN | CDC 中断通知 |
| EP4 IN / EP5 OUT | CDC 批量 |
| EP9 IN | HID 中断（**配好了但从不 arm**，上行走 EP0） |

EP10 是 v1.0 给 interrupt OUT 留的，**现在空着**。别再加回去。

## 还没做的：寄存器写还没到 SID 总线

| 环节 | 状态 |
|---|---|
| HID 传输 + RPFM 帧解析 + CRC + seq 回显 | ✅ |
| 事件环 + 水位反压 + reset | ✅ |
| `CMD_SID_WRITE` / `CMD_SID_EVENTS` 解析进环 | ✅（`g_writes` / `g_dropped` 可读） |
| Core 1 定时消费事件 → PIO → 11 根总线 | ❌（NuttX 没有 PIO 驱动） |

所以现在跑 `spfmplayer`，帧能进来、能计数、能看水位，但**SID 芯片不会响**。
下一步是把 `rp2350/src/` 的 `sid_hw.c` + `bus_sink.c` + `phi2.pio` 搬成 NuttX 的
PIO 驱动。

## v1.0 的四件核心能力仍在

- **flash 全部 15.5 MB 都能用**（`CONFIG_RP23XX_FLASH_MTD_OFFSET=0x80000`）
- **ELF 模块从 xipfs 原地取指**（`libelf_xipacquire()` → `XIPFSIOC_PIN`）
- **防护网**：`CONFIG_BOARD_RESET_ON_ASSERT=1` + `/dev/watchdog0`
- **免按键烧录**：`nsh> reboot bootloader`

## 包里有什么

- `firmware/nuttx-usbnsh-hidproto.uf2` —— **要烧的就是它**，547,328 B，
  md5 `d11101f8f49f452a4ef10bb76e7beab1`
- `firmware/nuttx-usbnsh-hidproto.config` —— 完整 `.config`，覆盖后可直接重编
- `firmware/nuttx-recovery-cdc-only.uf2` —— **救砖用**。万一新固件枚举失败又
  自动回不去，烧这个：只有 CDC，没有复合设备，540,672 B
- `firmware/nuttx-usbnsh-elf.uf2` —— v1.0 的固件，留作对照
- `host/hidbench.exe` —— 帧率上限
- `host/qprobe.exe` —— 水位与反压链路
- `host/rpfm_bootsel.exe` —— 免按键进 BOOTSEL
- `docs/` —— 两份实测记录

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
        "spfm_sid6581-nuttx-v1.1-bin.zip",
        "spfm_sid6581-nuttx-v1.1-src.zip",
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
