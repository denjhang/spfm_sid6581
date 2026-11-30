"""建 nuttx-v1.2 的 GitHub release 并上传 bin/src 两个 zip。

没有 gh CLI，token 从 git credential 取（沿用 rp2350/scripts/make_release_gh.py 的做法）。
坑：body 里的 Windows 反斜杠要写 \\，或者用 chr(92) 拼。
"""
import json
import os
import subprocess
import urllib.request

REPO = "denjhang/spfm_sid6581"
TAG = "nuttx-v1.2"
NAME = "NuttX on RP2350 v1.2：文件传输真正通了（3 MB 往返 md5 全对）+ 卡死自愈"

BODY = r"""上一版 HID 通了、但**传文件必死**——`put` 一发板子就整块停摆，HID 和 CDC
同时不答应，只能拔线。这一版把它修好了，并且把"卡死"这件事本身也解决了。

## 一句话结论

| 测试 | 结果 |
|---|---|
| `hidbench 0.3` | 5,619–6,245 帧/s，fails=0 |
| `rpfm_fs ls /` | 12 个文件全对，连跑 3 次 |
| 4 KB 上传 / 下载 | 75 ms / 41 ms，md5 **一致** |
| 64 KB 往返 | 817 ms（78 KB/s）/ 779 ms，md5 **一致** |
| 1 MB 往返 | 12.6 s（81 KB/s）/ 11.0 s（93 KB/s），md5 **一致** |
| 3 MB 往返 | 45.1 s（68 KB/s）/ 32.3 s（95 KB/s），md5 **一致** |
| 3 MB 之后 `free` | 19912 / 446408，和传之前完全相同 ⇒ **无泄漏** |
| CDC 控制台 | 正常；`/dev` 里出现 `watchdog0` |

固件 `nuttx-usbnsh-fs.uf2`，551,424 B，md5 `68b52c1ba568bf04766ecf23abbc5007`，
FLASH 275,556 B / RAM 65,136 B。

## 死因：主机的轮询撞上固件关中断擦 flash

xipfs 写不经过任何缓存，每个 56 字节的 `CMD_FS_WRITE` 都独立走一遍擦/写链。
`arch/arm/src/rp23xx/rp23xx_flash_mtd.c:663` 的 `rp23xx_flash_run()` 用
`enter_critical_section()` 包住整个擦写，而板子 `CONFIG_SMP` 没开 ⇒ **那段时间全中断关闭**。

上一版的主机侧有一个 2 秒轮询循环，每秒上万次 EP0 控制传输打进来。中断关着，
没人收，rp23xx 的 EP0 状态机就此永久坏掉——所以 HID 的 OUT 写入和 CDC 口打开
**同时**死掉，症状是整个设备"还能枚举、但一句话不答"。

两个对照事实把这个解释钉死了：

- `ls` 是纯读、零 flash 操作，所以**永远正常**；`put` 每个字都擦一次 flash，所以**永远死**。
- 从 NSH 直接 `echo hello > /mnt/xipfs/zzz` 完全正常、不死机。
  ⇒ xipfs、flash、VFS 全都没问题，唯一的问题就是主机在高频轮询。

## 修法：延迟应答（抄 NuttX 自己的 usbmsc）

NuttX 树内本来就有这个机制——`drivers/usbdev/usbmsc.c` 的
`usbmsc_deferredresponse()`：`SET_CONFIGURATION` / `SET_INTERFACE` /
Bulk-Only Mass Storage Reset 都是"先不提交 EP0，等工作线程做完再提交"。
同一个形状搬过来：

- `hiddev_ops_s::rxreport()` 改成返回 `int`，返回 1 = **把这次控制传输挂住**
- `hiddev_setup()` 见 1 就 `return 0`，**不调 `EP_SUBMIT`**：EP0 IN 不装填，
  控制器一直 NAK 主机的 status stage，`WriteFile()` 不返回
  ⇒ **主机物理上发不出第二条命令**
- 新增 `hiddev_deferredreply()`，临界区里清标志并提交零长度状态阶段
- `rp23xx_fscmd.c` 的 `fs_execute()` 在发布回执之后调它
- `rpfm_link.c` 的 `rpfm_fs_send()` 退回 v1.9 写法，2 秒轮询整段删掉

于是时序回到裸机 v1.9 的形状：**一条命令一次往返、主机侧零轮询**，
而 flash 擦写仍然在工作线程里、不在中断里。

## 另外：硬件看门狗，卡死能自愈

卡死的症状是"还能枚举、但一句话不答"，从线上看不出来。现在 `rp23xx_usbguard.c`
打开 `/dev/watchdog0`（超时 10 s、每 1 s 喂一次）。这个线程一旦不跑——驱动死锁、
中断卡死、工作线程死循环——芯片自己复位。

10 s 的取值依据：合法的最长中断关闭时间是单块 4 KB 扇区擦除的几十毫秒，
离 10 s 有两个数量级。

## 这套东西有多少是独创的

说实话分两半。

**上游没有的那一半是真的从零写的。** apache/nuttx 的 `drivers/usbdev/` 里今天仍然
没有 HID device 类——列目录只有 `adb.c` `cdcacm.c` `cdcecm.c` `composite.c` `dfu.c`
`mtp.c` `pl2303.c` `rndis.c` `usbmsc.c` 这些，`hiddev.c` 和 `include/nuttx/usb/hiddev.h`
在上游都是 404。2017 年 nuttx 邮件列表里就有人确认过"没有 USB HID device 实现"。
所以 `hiddev.c`（约 700 行）、`hiddev_desc.c`、`hiddev.h`、以及板级的
`rp23xx_hidrpfm.c` / `rp23xx_fscmd.c` / `rp23xx_usbguard.c` 都是这个项目自己写的。

**但机制不是发明出来的。** 延迟应答是从 `usbmsc_deferredresponse()` 原样搬的，
复合描述符的补丁是把 TinyUSB 无条件发的 CDC Union 描述符补上，
HID 描述符的形状（9+9+7=25 字节、只有 IN 端点、下行全走 `SET_REPORT`）
是照仓库里裸机 v1.9 的 `TUD_HID_DESCRIPTOR` 抄的。

**真正的判断**——也就是那四个小时该花在哪——是"上游没有 HID 类，所以只能自己写；
但一旦自己写，时序语义必须照抄它自己树内现成的延迟应答，而不是自己发明一套轮询"。
前一句是事实，后一句是这次踩出来的。

## 包里有什么

- `firmware/nuttx-usbnsh-fs.uf2` —— **要烧的就是它**，551,424 B，
  md5 `68b52c1ba568bf04766ecf23abbc5007`
- `firmware/nuttx-usbnsh-fs.config` —— 完整 `.config`，覆盖后可直接重编
- `firmware/nuttx-recovery-cdc-only.uf2` —— **救砖用**。万一新固件枚举失败又
  自动回不去，烧这个：只有 CDC，没有复合设备
- `firmware/nuttx-usbnsh-hidproto.uf2` —— 上一版，留作对照
- `host/hidbench.exe` —— 帧率上限
- `host/qprobe.exe` —— 水位与反压链路
- `host/rpfm_fs.exe` —— 文件传输客户端（`ls` / `put` / `get` / `rm` / `stat` / `run`）
- `host/rpfm_bootsel.exe` —— 免按键进 BOOTSEL
- `docs/` —— 两份实测记录

## 用法

```
# 免按键进 BOOTSEL，然后拷 uf2
.\host\rpfm_bootsel.exe
copy firmware\nuttx-usbnsh-fs.uf2 H:\nuttx.uf2

# 传文件（路径区分大小写，以 / 开头；板子上的根就是 xipfs 根）
.\host\rpfm_fs.exe ls /
.\host\rpfm_fs.exe put mysong.sid /MYSONG.SID
.\host\rpfm_fs.exe get /MYSONG.SID back.sid
```

写侧 68–81 KB/s、读侧 82–95 KB/s。写侧的上下浮动来自 xipfs 懒擦除的块边界，
不是链路瓶颈（`hidbench` 的 5000+ 帧/s 换成 56 字节数据也有 280 KB/s）。

## 已知问题

`mkdir` 在 xipfs 上会真的建出目录项，但 `rm` 报 `LFS_ERR_ISDIR`、要 `rmdir` 才能删。
这是 xipfs 自己有目录、而 `rp23xx_fscmd.c` 的注释写着 "xipfs has no directories"
的错，跟传输无关。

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
        "spfm_sid6581-nuttx-v1.2-bin.zip",
        "spfm_sid6581-nuttx-v1.2-src.zip",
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
