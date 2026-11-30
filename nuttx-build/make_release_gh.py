"""建 nuttx-v1.0 的 GitHub release 并上传 bin/src 两个 zip。

没有 gh CLI，token 从 git credential 取（沿用 rp2350/scripts/make_release_gh.py 的做法）。
坑：body 里的 Windows 反斜杠要写 \\，或者用 chr(92) 拼。
"""
import json
import os
import subprocess
import urllib.request

REPO = "denjhang/spfm_sid6581"
TAG = "nuttx-v1.0"
NAME = "NuttX on RP2350 v1.0：xipfs 15.5 MB + ELF 原地执行 + 防护网 + 免按键烧录"

BODY = r"""NuttX 在这块 RP2350A（Pico 2，16 MB QSPI flash）上跑起来了，并且**程序可以从
flash 原地执行、不再需要烧录**。这一版是第一份可用固件。

## 板子上现在有什么

```
nsh> ls /dev
 console  null  rpflash  ttyACM0  watchdog0  zero
nsh> df -h
  xipfs   15M   36K   15M   /mnt/xipfs
  procfs   0B    0B    0B   /proc
nsh> ps
   0  0  0   0 FIFO  Kthread  Ready   Idle_Task
   2  2  0 100 RR    Task   Running nsh_main
Builtin Apps: dd  elf  getprime  nsh  rz  sh  sz
```

## 四件核心能力

**1. flash 全部 15.5 MB 都能用。** MTD 起点从 1 MB 挪到 512 KB、长度从 15 MB 扩到
15.5 MB。之前只报 14 M 是两个原因叠加：`OFFSET=0x100000` 白送 1 MB 给固件（实际
只要 270 KB），以及 `memmap_default.ld:48` 的 `FLASH LENGTH = 4096k` 是**代码 XIP
窗口**不是芯片容量，所以 `make` 一直打印 "4 MB"。

**2. ELF 模块从 xipfs 原地取指。** `libelf_xipacquire()` 对文件发 `XIPFSIOC_PIN`
拿到 flash 真指针，只读段（`SHF_WRITE == 0`）不拷贝、直接在 flash 上执行。实测模块
加载后堆占用 +3328 B，跑完完整归还。

**3. 防护网。** `CONFIG_BOARD_RESET_ON_ASSERT=1` —— 任何 assert/panic 直接
`board_reset()`，不会停在死循环里等人按键。另加看门狗 `/dev/watchdog0`。
**这是后面敢写 USB HID 驱动的前提**：写崩了板子自己回来。

**4. 免按键烧录。** `nsh> reboot bootloader` →
`boardctl(BOARDIOC_RESET, 3)` → `rp23xx_reset.c:68` 走 bootrom 的 BOOTSEL 复位。
板子自己掉线、以 `RPI-RP2` 大容量盘重枚举，主机 `cp x.uf2` 过去即可。
本版两次烧录全程没碰按键。

## 传文件：CDC-ACM 裸字节

NuttX 树里**没有 USB HID device 类**（`drivers/usbdev/` 只有 cdcacm/cdcecm/cdcncm/
usbmsc/mtp/adb/dfu/pl2303/rndvi/composite；`usbhost/` 下才有 HID 键盘鼠标）。
所以这版通道是 CDC-ACM：

```
nsh> dd if=/dev/console of=/mnt/xipfs/foo bs=<字节数> count=1
（等 0.6~1.0 秒，再把文件当裸字节整块 write 进去）
```

`nuttx-build/nsh.py` 已封装：

```python
from nsh import Nsh
n = Nsh()
n.upload('hello.elf', '/mnt/xipfs/hh')
print(n.cmd('ls -l /mnt/xipfs'))
```

**速度更正（重要）**：`115200` 只是 CDC 的 line coding 参数，NuttX 收到就丢进环形
缓冲、**不按波特率限速**。实际瓶颈是 USB 全速 bulk 传输 + 主机侧 Python 逐块 write。
板端 `dd` 自报 23200 B / 1.05 s（含故意等的 0.9 s），真实量级是**百 KB/s**，
不是十几 KB/s。

`rz` / `sz` 已编进固件，但主机端还缺 `lrzsz`，暂未启用；`dd` 没有校验，
实测出现过 36 字节传成 35 字节，要可靠传输得走 `rz` 或开 `md5sum`。

## 跑 ELF 模块

```
nsh> mkdir /mnt/elf
nsh> mkdir /mnt/elf/vfat
nsh> mount -t xipfs /dev/rpflash /mnt/elf/vfat
nsh> cp /mnt/xipfs/xxx /mnt/elf/vfat/hello
nsh> elf
```

`elf` 是 NuttX 自带示例，按 `dirlist[]`（errno/hello/signal/struct/mutex/pthread/task）
逐个 `exec()`，命中 `hello` 就执行。它开头那句
`mount(/dev/mmcsd0, vfat) failed: Unknown error 15` 无害 —— 板上没有 SD 卡，
挂不上就沿用我们预挂的 xipfs。

## 还没打通的（如实写）

**nsh 里直接敲任意 ELF 路径仍然不行。** 开了 `CONFIG_NSH_FILE_APPS` +
`CONFIG_LIBC_ENVPATH` + `CONFIG_EXECFUNCS_HAVE_SYMTAB`（指向自动生成的
`g_mod_symtab`）之后，`elf` 示例的 `exec(hello)` 从成功变成 `Unknown error 8`
（-ENOMEM），直接敲路径是 `command not found`。

`free` 显示还有 454 KB Umem，**不是真没内存**。三个候选点：

| 位置 | 怀疑度 |
|---|---|
| `elf_load.c:994/1012` `lib_memalign(textsize + segpad)` | 高（XIP 段对齐请求可能过大） |
| `elf_load.c:1069/1094` data/got 分配 | 中 |
| `binfmt_execmodule.c:233` TCB 分配 | 低 |

下一轮把 `CONFIG_DEBUG_BINFMT=y` 打开就能定位到具体行号。这一步不需要烧录。

## 配置表

| 配置 | 值 | 作用 |
|---|---|---|
| `CONFIG_RP23XX_FLASH_MTD_OFFSET` | `0x80000` | xipfs 起点 512 KB |
| `CONFIG_RP23XX_FLASH_MTD_SIZE` | `0xf80000` | xipfs 15.5 MB |
| `CONFIG_BOARD_RESET_ON_ASSERT` | `1` | assert 自动复位 |
| `CONFIG_WATCHDOG` | y | `/dev/watchdog0` |
| `CONFIG_ELF` + `CONFIG_LIBC_ELF_SYSTEM_SYMTAB` | y | 自动生成 `g_mod_symtab` |
| `CONFIG_EXECFUNCS_HAVE_SYMTAB` | y | `exec()` 用内核全量表 |
| `CONFIG_NSH_FILE_APPS` + `CONFIG_LIBC_ENVPATH` | y | 文件型程序 + PATH |
| `CONFIG_SYSTEM_ZMODEM` | y | `rz` / `sz` |
| `CONFIG_DISABLE_POSIX_TIMERS` | **n** | zmodem 要 `timer_create` |

完整 `.config` 在包里：`nuttx-usbnsh-hid.config`，直接覆盖 `nuttx/.config` 重编。

## 必须重烧

uf2 md5 `37755b66e5f1dd771ec1c67d4b1f2398`，540,672 B。
FLASH 占用 270,148 B（6.44%），RAM 62,992 B（12.01%）。

## 包里有什么

- `nuttx-usbnsh-hid.uf2` —— 固件
- `nuttx-usbnsh-hid.config` —— 完整配置
- `nsh.py` —— 串口 nsh 客户端（发命令 / 传文件）
- `hello.elf` —— 测试模块（REL 可重定位，2072 B）
- `README.md` —— 完整实测文档（用法、坑、下一步）

## 关于 HID（RPFM 协议要走的那条）

需要自己写一个 class driver：`drivers/usbdev/` 里没有 HID device 类。参照
`cdcacm.c`（3722 行）的结构，但 HID 只需 1 IN + 1 OUT + `GET_DESCRIPTOR(Report)`，
估 800~1200 行，再挂到 `composite.c`（1209 行）上和 CDC 共存。控制器
`rp23xx_usbdev.c` **不用改**（已支持 16 端点、bulk/int 64 B）。

速度：HID interrupt 端点 `bInterval=1` 是 64 B/ms = 64 KB/s 上限，
`bInterval=5` 是 12.8 KB/s。RPFM 的命令流（每帧 64 B、15 个事件）用 `bInterval=1`
够用；大文件仍更适合 CDC 或 MSC。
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
        "spfm_sid6581-nuttx-pico2-v1.0-bin.zip",
        "spfm_sid6581-nuttx-pico2-v1.0-src.zip",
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
