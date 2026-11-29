"""建 v1.9 的 GitHub release 并上传两个 zip。

没有 gh CLI，token 从 git credential 取（沿用 v1.3/v1.4 的做法）。
坑：body 里的 Windows 反斜杠要写 \\，或者用 chr(92) 拼。
"""
import json
import subprocess
import urllib.request

REPO = "denjhang/spfm_sid6581"
TAG = "rp2350-v1.9"
NAME = "RP2350A 直驱 SID 6581 v1.9：总定时器 + 位置无关 ELF 热加载"

BODY = r"""Core 1 的 1 µs 级定时不再归 SID 独占，它升级成**总定时器**：
一个事件列表 + 一个精确等待器。SID 只是注册上去的第一个"源"。

## 分层

| 文件 | 行数 | 职责 |
|---|---|---|
| `sched.c/h` | 258 | 选最早到期的源、精确等到那一刻、让源执行。不知道 SID，不知道总线 |
| `sid_source.c/h` | 285 | SID 的队列、增量 dt 时间线、start/stop/reset |
| `sid_hw.c/h` | 194 | 唯一知道 11 根总线、74LVC245 方向、/CS 窗口、PHI2、IC# 的地方 |
| `main.c` | 710（原 845） | HID 协议、命令分发、LED、APP 加载 |

新增一个芯片 = 写一个源 + `sched_register()`，调度器一行都不用改。
总线是共享资源，所以由调度器天然串行化：同一时刻只有一个源在 `fire()`。

## 等待策略（本版唯一和精度有关的部分）

| 剩余时间 | 做法 |
|---|---|
| 没有待办 | `__wfe()`，等 `sched_wake()` 或 alarm |
| > 500 µs | 挂 timer1 alarm，`__wfe()` 睡到 `due - 30 µs` |
| ≤ 500 µs | 纯自旋（先撤掉 alarm，避免它中途响） |

**500 µs 不是"多少以下自旋划算"，是由 digi 鼓点定的**：一场 digi 是每
137~181 µs 一条 `$D418` 写得连着几秒。阈值必须盖住整段鼓点，否则每条事件
都要付一次 2~4 µs 的中断进出 —— 那正是最要紧的抖动量。

旧代码是 `while (time_us_64() < deadline) tight_loop_contents();`，而
`tight_loop_contents()` 在 RP2350 上是**空内联函数**，真正的全速空转。

## 顺手修好的三个真 bug

1. **丢唤醒**：`sched_wake()` 只在"队列空→非空"时发是错的。Core 0 读到的是
   Core 1 消费前的快照，两边都以为对方负责，Core 1 就睡到下一条事件。
2. **alarm 重新装表无效**：`ARMED` 已置位时写 `alarm[]` 被硬件忽略。
3. **边播边写文件会快一段**：littlefs 每次擦写会用 `flash_safe_execute()`
   挂起 Core 1 几十毫秒；现在事件迟到超 20 ms 就重锚时间线。

## ELF 热加载改成位置无关

APP 基址 0 链接（`src/app.ld`）+ `-Wl,--emit-relocs`，装载器逐条应用
`R_ARM_ABS32`（`*(uint32_t*)(base + r_offset) += base`）。

原来的固定地址方案理由是"Cortex-M33 的 BL 跨度 ±16 MB，整个 SRAM 都在范围内"
—— 那只说明**代码跳转**不用修，不说明**数据指针**不用修。固定地址的代价是
APP 区一挪动（内核 bss 长了、给屏幕让路）所有 APP 都要重编译。

实测故意写复杂的 APP（指针表、`.data` 里的初始化指针、`.bss` 数组、字面量池）
**只产生 `R_ARM_ABS32`**；引用 APP 外部符号在链接期就失败，所以不会有
`THM_CALL`/`JUMP24` 需要编码。这 30 行就是全部。

验证 APP 的返回值专门设计成能分辨"套了重定位"和"没套"：取绝对指针的**高 16 位**
（`0x2004` = 成功 / `0x0000` = 一条都没套）。低 16 位不受基址影响，用它做判据
是瞎的。

```
$ .uild
pfm_fs.exe run /APPS/DEMO.ELF
run /APPS/DEMO.ELF
  entry    : 0x20040005
  segments : 1
  copied   : 112 bytes
  app_main : 0xA5A5045A
  OK
```

## 回归

- `.sid`：`sid\games\A_Pig_Quest.sid` 8 s 正常
- RSID digi：`sid\Great_Giana_Sisters-rsid.sid` 25 s 正常
- 位置无关加载器：`run /APPS/DEMO.ELF` → `0xA5A5045A`
- 文件系统：`put` 5120 B / 105 ms，重启后 `/APPS/DEMO.ELF` 仍在

## 必须重烧固件

uf2 md5 `f827954fc6f90c64910db330465c7705`。

## PIO 热加载还没做

技术上可行但没实现。三件事决定了它比 APP 热加载麻烦：

1. `pio_add_program()` 有配对的 `pio_remove_program()`，但移除要求该程序
   占用的指令槽没人用；SM 还在跑就必须先 disable。
2. **SDK 会自动重定位 JMP**（`pio.c:174`：所有 JMP 指令都加上 offset），
   所以"装到任意位置"本身没问题；但裸二进制从 littlefs 读进来时没有
   `pio_program_t`，得自己重建这个结构（指令 + length + origin）。
3. **只能在总线空闲时换**：播放中换会让 PHI2 停一拍。

当前所有 PIO 程序都是**启动时一次性装好、永不卸载**（共 12 条指令，四块
PIO 各 32 条，占用率极低），所以这件事不急。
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
        ("spfm_sid6581-rp2350-v1.9-bin.zip", "application/zip"),
        ("spfm_sid6581-rp2350-v1.9-src.zip", "application/zip"),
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
