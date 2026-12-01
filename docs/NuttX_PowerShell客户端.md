# NuttX PowerShell 客户端 `tools\nsh.ps1`

日期：2026-12-01
固件：`nuttx-build/nuttx-usbnsh-all.uf2`，md5 **`9bda20a6dac66afef371fa1ee440a4e8`**

> 在 PowerShell 里一条命令操作板子。串口和 HID 两个通道都封进去了，
> 你不用记 `rpfm_fs.exe` 的参数、不用管 MSYS 路径转换、不用手拉 DTR/RTS。

---

## 0. 两个通道分工（记住这一条就够了）

| 通道 | 干什么 | 谁在用 |
|---|---|---|
| 串口 **COM7** | 发命令、看 `printf` 打印 | `cmd` `ls` `ps` `free` `df` `run` `screen *` |
| HID | 传文件（`put`/`get`/`rm`/`stat`） | 底层调 `build\rpfm_fs.exe` |

**串口永不传二进制，HID 永不发 nsh 命令。** 混用代价见
[`NuttX_HID文件通道.md`](NuttX_HID文件通道.md) §0。

---

## 1. 直接跑

```powershell
.\tools\nsh.ps1 help
```

如果提示"禁止运行脚本"，加一次性放行：

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\nsh.ps1 help
```

或者永久放行当前用户：

```powershell
Set-ExecutionPolicy -Scope CurrentUser RemoteSigned
```

---

## 2. 常用命令

```powershell
# 板子活着吗
.\tools\nsh.ps1 cmd "uname -a"
.\tools\nsh.ps1 ps
.\tools\nsh.ps1 free
.\tools\nsh.ps1 df

# 屏幕（调试阶段建议一直关着，白屏啸叫很吵）
.\tools\nsh.ps1 screen off
.\tools\nsh.ps1 screen on
.\tools\nsh.ps1 screen test
.\tools\nsh.ps1 screen text PSTXT 90
.\tools\nsh.ps1 screen music
.\tools\nsh.ps1 screen whistle scan

# 文件（走 HID）
.\tools\nsh.ps1 put .\nuttx-build\tmp\hello.elf /hello
.\tools\nsh.ps1 hidls
.\tools\nsh.ps1 stat /hello
.\tools\nsh.ps1 rm /hello

# 执行（走串口，能收回 printf）
.\tools\nsh.ps1 run /hello

# 其它
.\tools\nsh.ps1 ports
.\tools\nsh.ps1 bootsel
```

---

## 3. 为什么 `run` 走串口

板子上的 `CMD_APP_RUN`（HID 0x50）**没有板级实现** ——
`boards/arm/rp23xx/common/src/rp23xx_fscmd.c` 的命令分发表里没有这个 case，
发过去是 `no reply from board`。

所以 `nsh.ps1 run` 改成走串口发 `/mnt/xipfs/<名>`，效果一样，而且
**能把 app 的 `printf` 收回来** —— 调驱动时这个比 HID 有用得多。

```powershell
.\tools\nsh.ps1 run /oled_music
# oled_music: spin=60 scale 15 notes
#   262 Hz
#   ...
```

`rpfm_fs.exe run` 那个入口先留着，等哪天补上板级实现再用。

---

## 4. 屏幕：调试阶段默认关掉

```powershell
.\tools\nsh.ps1 screen off    # 0xAE，面板停止扫描，电荷泵空载
.\tools\nsh.ps1 screen on     # 0xAF，内容还在 GRAM 里，开就是关之前那屏
```

`--off` 只发一条 `0xAE`，**不会重跑那 25 条初始化命令**（`sh1107.c` 里
`oled_open()` 和 `oled_init()` 是两个函数）。所以开关屏幕不会闪、
不会丢画面、也不会重新激励电荷泵。

为什么要关：全屏白时电荷泵满负荷，那个刺耳的高频音很吵。
关显示之后电荷泵空载，啸叫一起消失。

---

## 5. 和直接调 rpfm_fs.exe 的区别

| | `nsh.ps1` | 直接调 exe |
|---|---|---|
| 路径转换 | 自动处理 | Git Bash 里要设 `MSYS_NO_PATHCONV` |
| 本地路径 | 自动取绝对路径 | 自己保证 |
| 串口 DTR/RTS | 自动拉 | 自己处理 |
| 回显/ANSI 清洗 | 自动 | 自己处理 |
| 错误信息 | 人话 | 错误码 |

要用到 `nsh.ps1` 没封的 `rpfm_fs` 功能时，还是可以直调：

```powershell
.\build\rpfm_fs.exe ls /
.\build\rpfm_fs.exe put .\x.elf /x
```

---

## 6. 实现要点（改的时候看这里）

文件：`tools/nsh.ps1`，约 320 行。

- **UTF-8 with BOM + CRLF**。PowerShell 5.1 读无 BOM 的 UTF-8 会把中文
  当乱码，读 LF 结尾的也可能出错。改完保存时必须保持这两点。
- **ANSI 转义用 `[char]27` 拼**。PS 5.1 不认 `` `e ``（那是 PS 6+ 的语法），
  写了会报 `意外的标记` 之类看不懂的解析错误。
- **提示符判定**先去 ANSI 再匹配 `nsh>\s*$`。nsh 的提示符后面跟着
  `ESC[K` 清行序列，直接匹配会永远匹配不上，最后超时才返回。
- **反斜杠转路径用 `.Replace([char]92,[char]47)`**，不要写
  `-replace '\', '/'` —— 反斜杠在正则里是转义符，`'\'` 是非法正则。
- `cmd` 的输出回显单独剥掉（`Clean-Output -Echo`），否则命令本身会出现在结果里。
