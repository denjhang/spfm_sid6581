# NuttX 屏幕应用：SH1107 OLED 使用说明

日期：2026-12-03（v1.13）
适用固件：`nuttx-build/nuttx-usbnsh-v114.uf2`，md5 **`999c528551864056324e758ff42aada1`**
适用应用：`apps/oled_ui`，md5 **`f331e02c266199d0f447a78953e51fb3`**
硬件：1.5 寸 128x128 SH1107，4 针 I2C，接 **SDA=GPIO20 / SCL=GPIO17（I2C0）**，地址 `0x3c`

> 本文只讲怎么用。驱动为什么这么写（以及之前字形被横切的真正原因）在
> [`NuttX_屏幕驱动_字形残缺定位.md`](NuttX_屏幕驱动_字形残缺定位.md)。

---

## 0. 一句话

屏幕是**一个热加载 ELF app**，不是固件的一部分。改排版、改旋转、改字库、
换内容，全部是 `rpfm_fs put` 一个新 ELF 再 `run`，**永远不烧固件**。

---

## 1. 传文件的唯一姿势：USB HID，不是串口

**禁止用串口传文件。** 串口是 NuttX 的控制台（COM7），拿它当数据通道的后果是
把控制台写死——上一轮就发生过：`dd if=/dev/console` 收不满字节就永远挂着，
NSH 全部命令只剩本地回显，看起来像板子死了。

正确的工具是 **`build/rpfm_fs.exe`**，走 `2E8A:1090` 的 HID 接口（`MI_02`），
和 COM7 完全无关，互不干扰。

| 命令 | 说明 |
|---|---|
| `rpfm_fs ls [path]` | 列目录，默认 `/` |
| `rpfm_fs put <本地> <远程>` | 上传文件 |
| `rpfm_fs get <远程> <本地>` | 下载文件 |
| `rpfm_fs rm <远程>` | 删除 |
| `rpfm_fs mkdir <远程>` | 建目录 |
| `rpfm_fs stat <远程>` | 看大小 |
| `rpfm_fs run <远程 ELF>` | 远程执行 |

实测速度：**35–37 KB/s**，5392 字节的 `oled_console` 用时 150 ms。
对 5 KB 的 app 完全够用。

### 1.1 Git Bash 里必须关掉路径转换

`/oled_console` 这种远程路径会被 MSYS 改写成 `D:/Program Files/Git/oled_console`，
报 `LFS_ERR_INVAL`。两条路都行：

```bash
export MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*'
./build/rpfm_fs.exe put nuttx-build/tmp/oled_console.elf /oled_console
```

或者在 PowerShell 里直接跑（推荐，因为老板就是这么用的）：

```powershell
.\build\rpfm_fs.exe put .\nuttx-build\tmp\oled_console.elf /oled_console
```

PowerShell 不做路径改写，不需要任何环境变量。

### 1.2 板子上的文件都在根目录

`xipfs` 挂载点是 `/mnt/xipfs`，但 **`rpfm_fs` 的远程路径是 littlefs 卷内部路径**，
等价于板子上的 `/`。所以写 `/oled_console` 就是 `/mnt/xipfs/oled_console`。
写 `/mnt/xipfs/oled_console` 会得到 `LFS_ERR_NOENT`。

---

## 2. 跑屏幕

三件事按顺序做，每一步都有可验证的输出。

### 2.1 确认 HID 通

```powershell
.\build\rpfm_fs.exe ls
```

看到一串 `-  xxx  1234 bytes` 就对了。看不到就停下来看
[`NuttX_上板操作手册.md`](NuttX_上板操作手册.md) 的 COM7 / DTR-RTS 那节。

### 2.2 上传并运行

```powershell
.\build\rpfm_fs.exe put .\nuttx-build\tmp\oled_console.elf /oled_console
.\build\rpfm_fs.exe run /oled_console
```

`run` 的回执形如 `run /oled_console`。**app 跑完就返回**，回执不代表屏幕内容。

### 2.3 想用串口看打印的话（可选）

`run` 只负责执行，不转发 stdout。要看 `oled_console: rot=0 lines=23 shown=16`
这类打印，在 COM7 控制台里直接敲：

```
nsh> /mnt/xipfs/oled_console
oled_console: rot=0 lines=23 shown=16
```

**注意这里只是"敲命令"，不是"传文件"。** 串口用来发命令是完全安全的，
危险的是拿 `dd` 往 `/dev/console` 灌二进制。

---

## 3. 用法一览

```
oled_console                    内置示例文本，旋转 0
oled_console <file>             显示文件，旋转 0
oled_console <file> <rot>       旋转 0 / 90 / 180 / 270
oled_console --test             自检图案
```

### 3.1 显示文件

```powershell
# 先把要显示的内容放上去
.\build\rpfm_fs.exe get /PS .\ps.txt     # 或者自己写一个
.\build\rpfm_fs.exe put .\ps.txt /MYTXT
```

```powershell
# 再看
.\build\rpfm_fs.exe run /oled_console     # 没有参数 = 内置示例
```

送参数的写法是在 NSH 里（`run` 通道目前不支持带参数）：

```
nsh> /mnt/xipfs/oled_console /mnt/xipfs/MYTXT 90
oled_console: rot=90 lines=38 shown=16
```

### 3.2 旋转

旋转是**运行期参数**，不是编译期宏。装屏的时候随便换：

```
nsh> /mnt/xipfs/oled_console /mnt/xipfs/MYTXT 0
nsh> /mnt/xipfs/oled_console /mnt/xipfs/MYTXT 90
nsh> /mnt/xipfs/oled_console /mnt/xipfs/MYTXT 180
nsh> /mnt/xipfs/oled_console /mnt/xipfs/MYTXT 270
```

四种都实测通过。逻辑画布永远是 128x128、文字从左到右；旋转只改落点。

### 3.3 自检图案

```
nsh> /mnt/xipfs/oled_console --test
oled_console: selftest, 16 pages of 0xff
```

它先调参考代码的 `OLED_full()` 整屏点亮，停 1 s，再 `OLED_clear()` 清屏，
停 1 s，然后推自检图案：16 页全亮，每页在自己的第 `page*8` 列挖一条暗缝。

判据：屏上应当是 **16 条横向亮带，每条带里一道竖缺口，缺口从左到右等距排开**。
哪一页的缺口位置不对，就是那一页的列地址/页地址偏了；哪条带宽窄不一，
就是那一页的数据没写完。这三个现象能直接分辨"寻址错"和"数据不全"。

---

### 3.4 `oled_ui`：主界面（LUMEN）

这是真正在用的那个 app，`oled_console` 只是驱动验证工具。

**v1.13 起不用手动起了**：固件里的 `usbguard` 在 USB 枚举成功之后会
`posix_spawn` 一次 `/mnt/xipfs/oled_ui --rot=90`，失败每 500 ms 重试、
60 秒后放弃。所以上电、`reboot`、看门狗复位之后界面都会自己回来。
下面这些命令现在只在**换版本 / 调试**时用。

```powershell
# 上传（走 HID，禁止串口）
.\build\rpfm_fs.exe put .\nuttx-build\tmp\oled_ui.elf /oled_ui
```

换版本的正确姿势（先 kill 再起，**中间要等一下**，否则两个实例抢
`/dev/i2c0` 会撕裂成满屏乱码）：

```
nsh> kill 7 && sleep 2 && /mnt/xipfs/oled_ui --rot=90 &
```

```
nsh> /mnt/xipfs/oled_ui &            # 正常跑，旋钮可操作
nsh> /mnt/xipfs/oled_ui --walk       # 自动走查 98 步 + 29 张截图，跑完退出
nsh> /mnt/xipfs/oled_ui --demo &     # 自走模式：不碰 GPIO，无限轮播所有页面
nsh> /mnt/xipfs/oled_ui --dump &     # 每 50 帧把帧缓冲写成 /UILOG（ASCII）
nsh> /mnt/xipfs/oled_ui --rot=90 &   # 直接起在某个角度（0/90/180/270）
```

| 按键 | 动作 |
|---|---|
| 旋转 | 轮播切换 / 菜单上下移动 / Console 页历史翻页 |
| 短按（< 400 ms） | OK / 进入 |
| 中按（400 ms–1.2 s） | BACK / 上一级 |
| 长按（≥ 1.2 s） | 回主页；在主页上则休眠面板（发 `0xAE`） |

按键时序来自 `lm_config.h`：`LM_KEY3_BACK_MS 400`、`LM_KEY3_HOME_MS 1200`。
三条手势共用一个物理键，屏底部有一条进度条显示按住时长，刻度线标出
"松手会变成 BACK"的位置。

**五个轮播页**：Console / Status / Settings / Display / About。
Settings 里是 Display(子菜单) / Toast / Reset defaults，
Display 里是 Invert / Auto sleep / Motion / Brightness(滑条叠层) / **Rotation**。

轮播一次显示三颗：中间 20 px 是当前项，左右各一颗 14 px。侧边两颗
**不做 alpha 渐隐** —— 单色屏上 `lm_gfx_alpha()` 落成 4×4 Bayer 网点，
所谓"半透明"在实物上就是发脏的麻点，而且两头还会剩半个图标。现在远近
只靠尺寸差（20 / 14）表达，图标本身和 Status 页那三颗一样是实心线稿。
唯一保留 alpha 的是快速拨动时的拖影（`vel_px > 1.6`），那是有意的运动
模糊，静止后立刻回到不透明。

### 3.4b 屏幕旋转

Display 菜单最后一项 `Rotation`，四档 **0 / 90 / 180 / 270**（顺时针），
按 OK 循环切换。也可以命令行直接起手：`--rot=90`。

逻辑画布**永远是 128×128 正向**，旋转只发生在"落到面板"这一步，所以
排版、菜单、动画、脏页哈希都不用改，代码里只在 `port_flush()` 多传一个
角度。三种角度的实现和代价完全不同：

| 角度 | 做法 | 每帧 I2C 量 | 备注 |
|---|---|---|---|
| 0 | 逻辑页 = 面板页，整页 128 字节 | 脏页 × 1 页 | 原状 |
| 180 | 逻辑第 p 页整页 → 面板第 15−p 页，bit 顺序也反向 | 脏页 × 1 页 | 精确，和 0 一样便宜 |
| 90 / 270 | 逻辑的**行**变面板的**列**，一个逻辑页 = 面板 8 列 × 16 页 | 见下 | 需要真正转置 |

90 / 270 的取舍写在 `sh1107_flush_pages()` 里：连续脏页会**合并成一段列
区间**再写。整屏都脏（转场、滑条拖动）时合并成一整段 128 列，开销和 0 度
一样；只脏一行字时只发 16×(定位+8 字节)，比整屏省 15/16。

实测（同一份 `--walk` 脚本，看 `fps=` 字段）：

| 页面 | rot 0 | rot 90 |
|---|---|---|
| 主页轮播 | 95.0 | 65.0 |
| Console 翻页 | 97.6 | 95.5 |
| Status（三个跑满屏的动画） | 38.2 | 33.1 |
| Settings 菜单 | 52.1 | 42.1 |
| Display 菜单 | 72.9 | 69.8 |
| About | 52.6 | 52.6 |

差别只出现在"全屏都在动"的时候（主页的弧线飞入、菜单的抖动光标），
因为它们每一帧都整屏重发；静止或局部变化的页面几乎无差。

编码器方向：**180° 时自动取反**（整屏倒过来，不取反会觉得条目在往反方向
走）。90 / 270 保持逻辑映射 —— 那时人的视线本来就和板子成直角，两个方向
都说得通，翻不翻都有人觉得对。

旋转**不持久化**，和其它显示设置一样，重启回 0。要存得接
`lm_port_t.settings_load/save`（littlefs），目前没接。

### 3.5 停掉 app 之后必须立刻起回去

面板是只写设备，没有进程刷屏就定格在最后一帧——看起来和死机完全一样。

```bash
nsh> kill 11 && sleep 1 && /mnt/xipfs/oled_ui &
```

判定顺序：先 `ps` 看那个 pid 在不在；不在就是没在跑，不是死机。

**整机复位和"冻结"是两件事，别混。** 面板定格至少有两种成因：

| `cat /proc/uptime` | `ps` 里有 oled_ui | 结论 | 看哪 |
|---|---|---|---|
| 还在增长 | 有 | app 活着但没刷屏（冻结） | `NuttX_旋转编码器排查.md` §11 |
| 归零 | 没有 | **整机复位**，界面没了 | `NuttX_整机重启排查.md` |

已证实看门狗会真的复位整机（`/mnt/xipfs/wdtest hang` 实测第 9.3 秒
串口打断、`uptime` 归零），而且**复位后板上没有任何东西把界面拉起来** ——
没有 `rcS`，`oled_ui` 只是人工在串口上敲的一条命令。所以"重启之后恢复不了"
不是故障，是缺了自动拉起（P0-b，见 `NuttX_整机重启排查.md` §6）。

---

## 4. 排版规则

| 项 | 值 | 说明 |
|---|---|---|
| 字形 | 5x7 | 放在 6x8 的格子里，`oled_font.h` 里 95 个 ASCII 字形 |
| 列数 | **21** | `128 / 6 = 21`，第 22 列起自动折行 |
| 行数 | **16** | `128 / 8 = 16`，超过 16 行只显示最后 16 行 |
| 最长行 | 39 字符 | `LINE_LEN - 1`，超过被截断 |
| 行总数上限 | 64 | 超出的旧行直接被覆盖 |
| 表外字符 | 空白 | 绝不画实心块（画块会让整屏变麻花） |

**滚动是排版时就做好的**：`first = nlines > 16 ? nlines - 16 : 0`，
只画最后 16 行。运行期没有任何滚动逻辑，也就没有滚动的时序问题。

**不做局部刷新**：每次运行都是 `oled_clear()` 清屏 + 16 页全推。
一次全推是 16 × 128 = 2048 次两字节事务，实测整条命令 0.6 s 内返回。

---

## 5. 改什么要重编，改什么不用

| 改动 | 重编 app | 烧固件 |
|---|---|---|
| 换显示内容 | 不用，`put` 新文件即可 | 不用 |
| 换旋转角 | 不用，参数 | 不用 |
| 改列数/行数/字号 | 要重编 app | **不用** |
| 换字库（改 `oled_font.h`） | 要重编 app | **不用** |
| 加局部刷新、加图形库 | 要重编 app | **不用** |
| 改 I2C 引脚、改 I2C 驱动 | — | 要 |

只有最后一行的两件事会碰固件。前面全在 app 层，
`put` + `run` 就是全部流程。

---

## 6. 重编 app

一条命令：

```bash
export MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*'
wsl -d Ubuntu-24.04 -- bash /mnt/e/working/zcode-projects/spfm_sid6581/nuttx-build/tmp/mkapp.sh oled_console
```

产物落在 `nuttx-build/tmp/oled_console.elf`（约 5.4 KB），
再用 §1 的 `rpfm_fs put` 送上去。

源码目录 `nuttx-build/nuttx-patch/apps/oled_console/`：

| 文件 | 作用 |
|---|---|
| `sh1107.c` | 显示驱动，参考代码的逐行移植（§7） |
| `sh1107.h` | 上面那个的接口 |
| `oled_console.c` | 排版、折行、旋转、自检图案 |
| `oled_font.h` | 5x7 字库 |
| `Makefile` | `MODULE = m`、`STACKSIZE = 4096`、`CSRCS = sh1107.c` |

`STACKSIZE` 必须是 4096。2048 时帧缓冲会压爆栈，症状是**一声不响什么都不画**
（没有报错），别再从这儿绕一圈。

---

### 6.1 重编 `oled_ui`

```bash
export MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*'
wsl -u administrator -- bash /mnt/e/working/zcode-projects/spfm_sid6581/nuttx-build/tmp/mkapp.sh oled_ui
export PATH=/d/msys64/ucrt64/bin:/d/msys64/usr/bin:$PATH
arm-none-eabi-size nuttx-build/tmp/oled_ui.elf      # 必须看 bss
```

**每次改完都要看 `arm-none-eabi-size`。** bss 超过 18–23 KB 之间某个值时，
NuttX 装载器会静默拒收，NSH 只打 `command not found`（详见
`NuttX_应用开发全流程.md` §5.0b）。当前基线：`text 63,060 / data 3,048 /
bss 18,408`。

源码目录结构：

| 文件 | 作用 |
|---|---|
| `oled_ui.c` | 五个页面、轮播、走查 `--walk`、自走 `--demo`、Console 历史 |
| `sh1107_page.c` | 页刷新驱动：8 字节分段避开 I2C 无超时自旋、熔断、总线旁路、原始事务录制 |
| `enc.c` | 编码器：直接写 IO_BANK0 补 FUNCSEL、路径积分解码 |
| `vendor/core/` | LUMEN 框架（弹簧动画、脏页刷新、转场、叠层） |
| `vendor/widget/` | 菜单、滚动数字、跑马灯、图标 |
| `vendor/u8g2/` | 只留字体渲染，不含任何真实面板驱动 |

两个 vendor 目录**改了要写注释说明为什么**：`lm_ui.c` 的脏页掩码从
`uint8_t` 改成 `uint16_t` 就是一个例子（128x128 是 16 页，8 位装不下，
屏下半截从第一版起就没发出去过）。

---

## 7. 驱动是抄的，不是自创的

参考代码：`refs/rp2350/模块-4针蓝板模块-SH1107/1.5寸4针参考代码/1.5GME128128-01-IIC4P`，
C51 / STM32 / Arduino 三份的发送原语完全一致：

```c
void OLED_send_cmd(unsigned char c) { start(); write(0x00); write(c); stop(); }
void OLED_send_data(unsigned char d){ start(); write(0x40); write(d); stop(); }
void Column_set(unsigned char c)    { send_cmd(0x10|(c>>4)); send_cmd(0x00|(c&0x0f)); }
void Page_set(unsigned char p)      { send_cmd(0xb0|p); }
void OLED_init(void)                { for (i=0;i<25;i++) send_cmd(OLED_init_cmd[i]); }
```

`sh1107.c` 里是这四个函数 + 25 条初始化命令的逐行移植，
只把 `start/write/stop` 换成一次 `I2CIOC_TRANSFER`（一次事务两个字节）。

**每一页 128 个字节是 128 次独立事务，不是一个 129 字节长包。**
这一点是字形残缺的分水岭，详见定位文档。

---

## 8. 别做的事

| 别做 | 原因 |
|---|---|
| 用 `dd` / 串口传二进制 | 会把 COM7 控制台写死，整块板子只剩回显 |
| 并发开两个 HID 工具 | `HidD_GetInputReport()` 的回执只给先问的那个 |
| 把 `STACKSIZE` 改回 2048 | 帧缓冲压栈，静默什么都不画 |
| `i2c_msg_s.frequency` 留 0 | 驱动算出的分频是垃圾，长包直接 `TX_ABRT` |
| 改完 app 就烧固件 | app 层改动与固件无关，烧了毫无意义 |
| `git add -A` | `refs/*.zip` 有 153 MB，push 必超时 |
| **主循环里 `printf`** | 串口无流控，缓冲写满后 `write()` 阻塞 → 整个界面冻住 |
| 主循环里 `setvbuf(stdout,...)` | `setvbuf` 不在模块符号表里，ELF 直接加载失败 |
| `kill` 掉 app 不收尾 | 面板定格在最后一帧，看起来和死机一模一样 |
| 加静态数组不看 bss | 超上限时装载器静默拒收，只报 `command not found` |
| **在 `sh1107_open()`/`recover()` 里调 `I2CIOC_RESET`** | 驱动把 SCL 当 SDA+1（本板是 GPIO21 = SID 的 IC#），救不了屏还毁 SID 声音 |
| **"清 GRAM" 当成自动恢复** | 清完要靠正卡着的硬件 I2C 重画 → 永远黑屏 |
| **把 `usbguard` 优先级提到 90 以上** | 压在 `fscmd`(110)/应用(100) 之上，插队 USB 下行 → SID 声音失真 |
| **用 `dumpfb` 内容在变当作"屏幕正常"** | 它读的是共享内存帧缓冲，只证明应用在画，不证明面板收到了 |
| **中途取消 `rpfm_fs put`** | littlefs 提交停在半路，之后所有 FS 操作挂死（数据不坏，但卷不可用） |
| **用 `timeout 60` 包 HID 工具** | 挂住时留僵尸进程占 HID 句柄，后续命令全部 `no reply` |

> 面板相关问题的完整结论与回退基线：
> [`NuttX_面板卡死_结论与禁止项.md`](NuttX_面板卡死_结论与禁止项.md)

---

## 9. 实测记录（2026-12-01）

| 项 | 结果 |
|---|---|
| 驱动改成逐字节事务后 | 老板确认"屏幕似乎正常了，没有看见任何残缺不全的字" |
| `--test` 自检 | `oled_console: selftest, 16 pages of 0xff`，16 条亮带齐全 |
| 文字模式 | `oled_console: rot=0 lines=23 shown=16`，命令 0.6 s 返回 |
| 四种旋转 | 0 / 90 / 180 / 270 全部走通 |
| HID 上传 | 5392 字节 / 150 ms = 35 KB/s，`stat` 回读一致 |
| HID 帧率 | `hidbench 2` → 5355 帧/s，fails=0 |

### 9.1 v1.12（2026-12-02）

| 项 | 结果 |
|---|---|
| `--walk` 自动走查 | `WALK-OK shots=21 bad=0`，21 帧总线旁路 + 21 份原始 I2C 事务 |
| 冻结复现与修复 | 根因是主循环 `printf` 写阻塞；删掉后 30 秒内每 3 秒敲回车，10/10 即时响应 |
| 编码器解码 | 换路径积分表（跳态 ±2）；Python 覆盖所有采样密度，一格恒发一次 |
| 编码器实机 | 用户确认"这一次不冻结了" |
| `--demo` 自走 | 5 分 24 秒 ≈10 轮循环，控制台 18/18 即时响应；帧内容像素数 351..1411 连续变化 |
| Console 页 | 64 行滚屏环；翻页前后帧摘要不同（1470 vs 1330 亮像素） |
| bss 上限 | 16,952 / 18,372 可加载；23,244 / 29,244 报 `command not found` |

**v1.12 之后的一次界面修（同一份固件，app 重编）**：主菜单两侧的图标
原来按距离做 `lm_gfx_alpha()` 渐隐，单色屏上是 Bayer 网点，看着像脏点，
两头还各缺半个字符。改成实心线稿、只留 20 / 14 的尺寸差，快速拨动时的
拖影 alpha 保留。`--walk` 复跑仍 `WALK-OK shots=21 bad=0`，对应 app md5
`5feb060c08dbf07b4d6facadfb813d23`（`text 61,324 / data 3,048 / bss 18,396`）。

### 9.2 四向旋转（2026-12-02，app md5 `0160f2b53edd1a95813297e21831135d`）

| 项 | 结果 |
|---|---|
| `--walk` 扩展 | 94 步 / 25 张截图，Display 里加四档旋转各截一张：`WALK-OK shots=25 bad=0` |
| 转置正确性（离线） | Python 独立实现 `sh1107_page_bytes` 与反变换，四种角度 0 处不一致 |
| 转置正确性（总线） | `run_walk.py` 自带的 `rot_check`：解析 WTRACE 原始事务重建面板位图，再按各角度反旋转，四张与 0 度帧逐像素比 —— 差异只落在选项数值那一格（17/25/25 px），其余 0 |
| `stale=` | 四张旋转截图全部 `stale=0`（脏页追赶判据在旋转后仍成立） |
| 90 度帧率 | 主页 95→65、Settings 52→42、Display 73→70、Console 98→96、Status 38→33；静止页不变 |
| I2C 错误 | 全程 `err=0`，无熔断 |
| `--rot=90` 上板 | 以 90 度起跑，旋钮可操作 |
| bss | `text 63,060 / data 3,048 / bss 18,408`，仍在装载器上限内 |

### 9.3 v1.13：屏幕不再"随机死机"（2026-12-03）

> **⚠️ 2026-12-07 更正。** 本节"面板三级自愈"的第三级（整片重初始化 +
> 清屏 + 整屏重发）**在实践中是错的**：清掉 GRAM 之后要靠硬件 I2C 重画，
> 而硬件 I2C 正卡着的时候画不上去，于是"清屏 → 画不上 → 判卡死 → 再清屏"
> 转圈，屏永久黑。**恢复动作只允许"敲 SCL 解锁 + 发 0xAF"，绝不清 GRAM。**
> 另外 `6c9ceff` 在 `sh1107_open()`/`sh1107_recover()` 里加的 `I2CIOC_RESET`
> 必须删掉：`rp23xx_i2c_reset()` 把 SCL 当成 SDA+1（= GPIO21 = SID 的 IC#），
> 既救不了屏，还会让 SID 声音失真。
> 详见 [`NuttX_面板卡死_结论与禁止项.md`](NuttX_面板卡死_结论与禁止项.md)。

固件 md5 `999c528551864056324e758ff42aada1`，
app md5 `f331e02c266199d0f447a78953e51fb3`。

| 项 | 结果 |
|---|---|
| I2C FIFO 等待加超时 | `rp23xx_i2c.c` 两个无限 `while(!TFNF)` 改成 10 ms 有界轮询，超时返回 `-ETIMEDOUT` |
| 开机自动拉起界面 | `usbguard` 枚举成功后 `posix_spawn`，失败 500 ms 重试、60 s 放弃 |
| 面板三级自愈 | 连续失败 1/2/≥3 轮分别停 1 s / 3 s / 整片重初始化 + 整屏重发 |
| 复位取证 | `POWMAN_SCRATCH0/1/2` 心跳；实测 `SCRATCH0` 每 500 ms +1、`SCRATCH1` 恒 `0x1f4` |
| `CHIP_RESET` 是否可用 | **不可用**：上电 / `reboot` / 看门狗复位后都读成 `0x00010000`(POR) |
| `POWMAN_SCRATCH` 是否跨复位 | **是**：三种复位后标记全部保留 |
| 看门狗是否会真的复位 | **是**：`wdtest hang` 关中断，第 9.3 s 串口打断、`uptime` 归零 |
| 烧完自动启动 | 83 s 时 `ps` 里已有 `oled_ui`（PID 7），无人敲命令 |
| `reboot` 后自动启动 | 34.7 s 时界面回来 |
| 看门狗复位后自动启动 | 91.9 s 时界面回来 |
| 30 秒 soak | PID 全程为 7 不变，`uptime` 121→172 单调递增，无复位 |
| littlefs 是否被覆盖 | 内容全在（uf2 只覆盖 `0x10000000` 起，不碰 `0x80000` 的卷） |
| `--walk` 回归 | `WALK-OK shots=29 bad=0`，四档旋转仍 `4 angles match` |

**没验证到的**：三级退避的深度恢复路径本身没有被真实 I2C 故障触发过
（要拉线才能测）。它是原有一档退避的严格扩展，正常路径不回归，但
「真能救回一块乱掉的面板」只有下次出问题时才知道。

**踩过的坑**：`kill` 之后不等干净就起新实例，两个进程抢 `/dev/i2c0`，
`--walk` 29 步里错 12 步（全是 `transition still active`）。
换版本一定要 `kill <pid> && sleep 2 && 起新的`。

---

## 附：Status 页百分比重叠（2026-12-02 修）

`st_render()` 里原来是这么画的：

```c
rw = lm_roll_width(&s->roll, g);
lm_roll_draw(&s->roll, g, LM_W - 4 - rw, 62);   /* 数字 */
lm_text(g, LM_W - 3 - rw, 64, "%");             /* % */
```

`"%"` 的 x 比 `roll_draw` 的 x **还小 1 像素**，也就是说 `%` 画在了数字的
左边界上；数字本身也是按右边缘对齐的，于是两者叠在一起 —— 屏幕上是
"37%" 的 7 和 % 糊成一团。

正确做法是**两个元素各自右对齐到同一条边，中间留一个字符间隙**：

```c
float pw = (float)lm_char_w(g, '%');

lm_text(g, LM_W - 3 - pw, 64, "%");                 /* % 先右对齐 */
rw = (float)lm_roll_width(&s->roll, g);
lm_roll_draw(&s->roll, g, LM_W - 3 - pw - 2 - rw, 62);  /* 数字在它左边 2px */
```

验证方式是走查截图 `WSHOT02`（Status 页）的 y=62..81、x=112..127 区域：
现在能看到数字右端、一个空列、然后是 `%` 的两个圈，不再有交叠。

同一个走查里还顺手把 `status page` 那一步的等待从 900 ms 提到 1400 ms ——
Status 页有跑马灯 + 滚动数字 + 弹簧进度条三组动画，900 ms 时 spring 还没
落到 rest 条件，`ASSERT settled` 会偶发失败。

---

## 附二：`--demo` 自走模式（模拟旋钮）

```
nsh> /mnt/xipfs/oled_ui --demo &
oled_ui: DEMO mode (no encoder, self-driving)
```

不碰 GPIO，由软件往事件队列里投方向键/OK/BACK，把所有页面无限轮一遍。

### 为什么不是固定步表

第一版是一串 `{NEXT} {OK} {BACK}` 的硬编码步表，隐含"每轮都从 sel=0 开始"。
但轮播的 sel 是**有状态**的：走完 About 之后 sel 停在 4，下一轮再 NEXT 就越界，
`home_key()` 进入橡皮筋分支、sel 永远不会变——现象就是**停在最后一个条目上
一直往右弹，怎么看都进不去**。

现在的写法是**读状态、算差值**：

1. 不在页面里却留在子页 → 发 BACK 收回
2. 在主页但 `s_home.sel != target` → 按 `sign(target - sel)` 转一格
3. `sel == target` → OK 进页面，跑该条目的内部脚本
4. 内部脚本跑完 → `target = (target + 1) % N_ITEMS`

任何一步跑偏，下一拍都会把状态拉回目标，不会一路错到底。

另一个必须注意的分支：`if (!s_demo_inside && depth > 1)`。
漏了 `!s_demo_inside`，内部脚本第一步还没发出去就被一条 BACK 收回去，
页面永远进不去。

### 条目账目（改菜单必须同步改这里）

| 层 | 条目数 | 内容 |
|---|---|---|
| 轮播 `N_ITEMS` | 5 | Console / Status / Settings / Display / About |
| Settings | 3 | Display(子菜单) / Toast / Reset defaults |
| Display | 4 | Invert / Auto sleep / Motion / Brightness(叠层) |

**故意不碰 Reset defaults**：它会写 flash，demo 跑几小时等于反复磨损同一个
扇区。要覆盖对话框请用 `--walk`（只跑一遍）。

### 每轮进出账

| 轮播条目 | 怎么进 | 里面做什么 | 怎么出 |
|---|---|---|---|
| Console | OK | 上翻 2 行 → 下翻 2 行 | BACK |
| Status | OK | 无按键，看一眼 | BACK |
| Settings | OK | OK 进 Display 子菜单 → NEXT×2 → PREV×2 → BACK → NEXT 到 Toast → OK 弹 toast(等 2.6 s) → PREV → BACK | BACK |
| Display | OK | NEXT×3 到 Brightness → OK 开叠层 → PREV×3 → NEXT×3 → OK 关 | BACK |
| About | OK | OK（空操作，验证不炸） | BACK |

### 验收

```
nsh> /mnt/xipfs/oled_ui --demo &
t= 18s console=OK   ...   t=324s console=OK     （18/18）
```

5 分 24 秒、约 10 轮循环，控制台每 18 秒敲一次回车全部立即响应。
另外用 `--demo --dump` 每 2.5 秒取一次帧缓冲，像素数在 351..1411 之间变化、
标题行数在 4..8 之间变化 —— 页面确实在换，不是停在一页空转。
