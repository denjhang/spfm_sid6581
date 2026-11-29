"""建 v1.8 的 GitHub release 并上传两个 zip。

没有 gh CLI，token 从 git credential 取（沿用 v1.3/v1.4 的做法）。
坑：body 里的 Windows 反斜杠要写 \\，或者用 chr(92) 拼。
"""
import json
import subprocess
import urllib.request

REPO = "denjhang/spfm_sid6581"
TAG = "rp2350-v1.8"
NAME = "RP2350A 直驱 SID 6581 v1.8：16 MB flash 变成设备文件系统"

BODY = """板载 QSPI flash 实测 **Boya BY25Q128AS**（JEDEC `68 40 18`），
16 MB 全址可用。分区只有两段：`0x000000` +512 KB 固件、`0x080000` +15.5 MB
littlefs。

## 为什么 Windows 看不见这块 flash

littlefs 不是 Windows 认识的文件系统。要让它"看见"，只能在 SRAM 里维护一份
假的 FAT 目录 —— 既费 RAM 又只能放一小部分内容，收益只有"能拖拽"。所以
文件操作全走 HID。

## 用法

```powershell
.\\build\\rpfm_fs.exe ls /
.\\build\\rpfm_fs.exe put .\\app.bin /APPS/APP.BIN
.\\build\\rpfm_fs.exe get /APPS/APP.BIN .\\back.bin
.\\build\\rpfm_fs.exe mkdir /LOGS
.\\build\\rpfm_fs.exe rm /LOGS/OLD.TXT
.\\build\\rpfm_fs.exe stat /APPS/APP.BIN
```

> Git Bash 里要加 `export MSYS2_ARG_CONV_EXCL='*'`，否则 `/APPS/APP.BIN`
> 会被 MSYS 路径转换成 `D:/Program Files/Git/APPS/APP.BIN`。PowerShell 没这问题。

## 实测

| 项目 | 结果 |
|---|---|
| 8 KB 随机二进制往返 | put 169 ms / get 61 ms，md5 一致 |
| 6.7 MB sidvgm | put 94 KB/s / get 138 KB/s，md5 一致 |
| 播放中传文件 | 不中断，USB 不重新枚举 |
| 重启后持久化 | 目录和文件全在 |
| stat 不存在的文件 | 报 `LFS_ERR_NOENT` |

## 播放功能回归（本版重点确认）

- 单曲 `.sid`：A_Pig_Quest 12 s 正常
- RSID 中断驱动：Great_Giana_Sisters-rsid 12 s 正常
- `.sidvgm` 离线回放：Golden_Axe_s01 正常
- `hidbench`：6,230 frames/s（v1.7 是 5,830，**没有退化**）

## 必须重烧固件

uf2 md5 `2a9b29ae3a247d57e3a8bbf1ba96c0a9`。

旧的 MSC 方案（`msc_flash.c`，463 行）整套删掉 —— 它解决的是"FAT 写 NOR 的
磨损和一致性问题"，而新架构根本不做这件事。设备枚举回到 CDC + HID，
插上电脑不会再出现任何"需要格式化"的盘符。

## 包内容

`bin.zip`：5 个固件（player / led_test / flashprobe / lfstest）+ 5 个上位机工具
`src.zip`：115 个文件，含 littlefs v2.11.3 源码与 LICENSE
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
        ("spfm_sid6581-rp2350-v1.8-bin.zip", "application/zip"),
        ("spfm_sid6581-rp2350-v1.8-src.zip", "application/zip"),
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
