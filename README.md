# SPFM SID 6581 驱动

SID 6581 / 8580 挂到 SPFM 并行总线的驱动 + 控制台冒烟测试。

**硬件：74LS374 + 74HCT02 + 74HCT32**（地址锁存 + 相位译码），
已上机验证。SID 接在 **slot 3**（RE-SPFM 最后一个槽），PHI2 = **1.000 MHz**。

> **2026-11-26：RP2350A 直驱方案已跑通，见 [rp2350/](rp2350/README.md)。**
> 板子自己产生总线时序和 PHI2，主机只推带微秒时间戳的事件，
> 所以 SPFM 协议决定的那条时序上限被绕过了。SPFM 路径保留作对照。

## 文档

| 文档 | 内容 |
|---|---|
| [docs/写入时序调试记录.md](docs/写入时序调试记录.md) | **实测记录**：为什么只有 repeat 能稳定发声、SPFM 与 SID 的时序不匹配分析 |
| [docs/接线表_374_02_min.md](docs/接线表_374_02_min.md) | **✅ 已验证的接线表（现行）**：374 + 02 + 32，三颗 IC |
| [docs/接线表_374_02_74.md](docs/接线表_374_02_74.md) | 方案索引：三颗 IC 的由来，以及两轮误判的记录 |
| [docs/接线表_374_02_123.md](docs/接线表_374_02_123.md) | 旧改进方案（74HC123 单稳态，**已废弃**） |
| [docs/接线表_374_02.md](docs/接线表_374_02.md) | 最早的接线（问题来源，仅作历史记录） |
| [docs/交接文档.md](docs/交接文档.md) | **接手先看这个**：当前状态、不要再修的东西、下一步（按优先级）、写时序结论、门电路与版本记录 |
| [docs/驱动说明.md](docs/驱动说明.md) | 驱动 API、写模式、字节流验证方法 |
| [docs/播放器用法_两个播放器.md](docs/播放器用法_两个播放器.md) | **两个播放器放一起**：`spfmplayer.exe`（SPFM/FT232R）与 `rpfm_sid.exe`（RP2350A）的命令、参数、换文件、烧固件、选择对照表 |
| [docs/播放器_spfmplayer.md](docs/播放器_spfmplayer.md) | **听音乐用这个**：`spfmplayer.exe` 的三种输入、播放列表、`--engine lsfp/native`、排错 |
| [docs/播放器使用说明.md](docs/播放器使用说明.md) | **调试用**：`sidtest.exe` 的 `sidplay`/`sidlist`/`sidextract`、定时器与发送粒度、排错 |
| [docs/sidvgm文件规范.md](docs/sidvgm文件规范.md) | **格式规范**：VGM 式容器、相对偏移、0x65/66/67 芯片 ID、0x41/42/43 写命令、GD3 |
| [docs/sidvgm录制与离线播放.md](docs/sidvgm录制与离线播放.md) | **录制 + 离线播放**：默认 libsidplayfp + reSIDfp（与标杆逐字节一致）；`--engine` / `--model` 可切回 websid / native |
| [docs/libsidplayfp构建.md](docs/libsidplayfp构建.md) | **音质标杆**：原版 libsidplayfp 3.1.2 + reSIDfp 1.3.0 的构建方法，以及为什么 WebSid 不能当标准 |
| [docs/SPFM链路预算与降速分析.md](docs/SPFM链路预算与降速分析.md) | **要不要降速**：链路 37500 条/s（37.5 kB/s 数据），116 首实测最重只用 17.9%、最忙一帧 38% —— **不需要降速** |
| [docs/SPFM时序精度上限.md](docs/SPFM时序精度上限.md) | **开发到此为止的依据**：协议只给主机"写入数据流"、没有引脚控制和 PHI2 概念，普通 PSID 的帧内抖动在 SPFM 上无解；digi 靠 `--pad` 已够用；继续前进只能换控制器 |
| [docs/RSID判定与体积对比.md](docs/RSID判定与体积对比.md) | **123 首实测**：RSID 的真正标志是 `play=0000`（不是头 magic），以及新引擎相对旧引擎的体积膨胀（常规 1.45×，digi 曲 6–22×） |
| [third_party/upstream/README.md](third_party/upstream/README.md) | 上游 WebSid / libsidplayfp / libresidfp 原样源码 + 压缩包（换版本时从这里重取） |

## 当前状态

**✅ 已上机验证通过：三个声部同时演奏正常，`.sid` 播放已跑通；
带中断、带数字鼓的曲目（PSID 与 RSID）离线回放全部正常。**

- 写时序已解决，单次写入（`--repeat 1`）稳定，音高正确
- `music` 命令三声部同时工作：脉冲波旋律 + 三角波低音 + 噪声打击乐
- 曲目：小星星、欢乐颂、生日快乐、巴赫（移植自 `Arduino_SID/SID_Bach`）
- `sidplay` 可以直接放 C64 的 `.sid` 文件：内嵌 6502 跑一遍，把寄存器流按时序推到
  真芯片上；10 秒 R-Type 实测最大滞后 2 ms（一帧 19.96 ms）
- 离线引擎换成了 libsidplayfp 3.1.2 + reSIDfp 1.3.0：CIA 中断、RSID、数字鼓
  （`$D418` 采样和 `$D416/$D417` 滤波扫描两种）都能还原，
  输出与官方 `lsfpref.exe` 逐字节相同
- **`spfmplayer.exe`（SPFM SIDVGM Player）** 把这个引擎接到真芯片上：边仿真边推，
  第 N+1 帧在仿真时第 N 帧还在响，所以 digi 鼓和真 RSID 的节奏都还在

问题曾是：只有 `--repeat` ≥ 4 才能稳定发声，且音高不跟随指令。根因是 `/CS` 与 `R/W`
两路不同源（一路过两个 NOR 门、一路裸接 `/WR`），且 `/CS` 在两相之间一直是低的。

现在的做法（详见 [接线表_374_02_min.md](docs/接线表_374_02_min.md)）：

1. `LE = NOR(A0, /WR)` 在地址相给 374 一个上升沿，锁住 `addr & 0x1F`；
2. `TRIG_n = ¬A0 ∨ /WR ∨ CSn` 把写条件编码成一个信号，**直连 SID 的 `/CS`（pin6）**；
3. SPFM 的 `/WR` **直连 SID 的 `R/W`（pin7）**；
4. `PHI2` 由 1 MHz 晶振独立供给（pin8）。

**三颗 IC：74LS374 + 74HCT02 + 74HCT32。** 不需要 74HC74，不需要移位寄存器，不需要单稳态。

> **时序精度已到协议上限，开发到此为止。** SPFM 是给雅马哈 YM 系列设计的写入
> 数据流协议：主机只能发"哪个槽哪个寄存器写什么值"和 NOP，`/WR`、`/CS`、`A0`
> 全由固件自己产生，没有引脚控制，也没有 PHI2 概念。所以 digi 的 `$D418`
> 可以用 `--pad` 把间隔钉在 6.667 µs 的字节刻度上（误差约 5%，听觉成立），
> 但**普通 PSID 的帧内时序抖动（微秒级、且要求相序）在 SPFM 上无解**——
> 不是参数不够，是刻度比信号还粗。详见
> [docs/SPFM时序精度上限.md](docs/SPFM时序精度上限.md)。

> 早期版本用过 74HC74 整形，还把 `TRIG_n` 同时接到 `/CS` 和 `R/W`。2026-11-20 实测
> 拆掉 74HC74、把 `/WR` 单独接 `R/W` 后**无任何副作用**，同时写入更稳定。
> 这说明 6581 在这里就是异步写器件，`/CS` 与 `R/W` 同时为低即锁存，
> 不存在"必须等 PHI2 沿"的约束——之前那个结论是从 FPGA 软核 RTL 推出来的，过于保守。

## 快速上手

先切到 exe 所在目录（`ftd2xx64.dll` 必须和 exe 同目录，已经放好了）：

```cmd
cd /d E:\working\zcode-projects\spfm_sid6581\build
```

**① 确认连上硬件**

```cmd
sidtest.exe list
```

能看到 FTDI 设备就说明 SPFM 在线。看不到就是 USB / 驱动问题。

**② 列出所有曲子**

```cmd
sidtest.exe music --list
```

```
  twinkle   Twinkle Twinkle Little Star
  ode       Ode to Joy
  birthday  Happy Birthday
  bach      Bach (SID_Bach transcription)
```

**③ 播放**

```cmd
sidtest.exe music --song twinkle
sidtest.exe music --song ode
sidtest.exe music --song birthday
sidtest.exe music --song bach
```

不加 `--song` 默认播小星星。**切换曲目就是换 `--song` 后面的名字。**

| 参数 | 作用 | 默认 | 例子 |
|---|---|---|---|
| `--song NAME` | 选曲目 | `twinkle` | `--song bach` |
| `--bpm N` | 速度 20–400 | 120 | `--bpm 90` 慢 / `--bpm 180` 快 |
| `--loops N` | 重复次数 | 1 | `--loops 3` 连播三遍 |
| `--list` | 只列曲目不播放 | — | `music --list` |

组合例子：

```cmd
sidtest.exe music --song bach --bpm 90
sidtest.exe music --song twinkle --bpm 150 --loops 2
```

参数顺序随便，`--song bach music` 也能跑，但建议写成 `music --song bach`。

**④ 不接硬件也能验证**（只打印发出去的字节流）

```cmd
sidtest.exe --dry-run music --song bach
```

## 听音乐：`spfmplayer.exe`

**听曲子用这个。** 它专做一件事：把 SID 曲目放到真芯片上。三种输入都认。
`sidtest.exe` 保留为调试工具，它的 `sidplay` 在普通 PSID 上听感仍更好。

```cmd
spfmplayer.exe sid\Golden_Axe.sid            :: 一直播到按键
spfmplayer.exe sid\R-Type.sid --seconds 60    :: 只播 60 秒
spfmplayer.exe sid\rsid                      :: 整个目录连播
spfmplayer.exe sid\rsid --list               :: 先看目录里有什么
```

`.sid` 的录制器默认是 **libsidplayfp**（`--engine lsfp`），它跑自己的 6502 + VIC +
CIA：`play()` 由曲目真正的 CIA/VIC 中断触发，所以

- **digi 鼓**能听到（同一首 Turbo Outrun：lsfp 记到 98035 次 `$D418` 写入，
  内置核心是 0）；
- **真 RSID**（`play=0000`、自己装中断向量的曲目）按原来的速率跑，不再被当成
  每帧一次的 VBI 曲目。

**但普通 PSID 用 `--engine native`（内置 fake6502，纯 C）听着更好**——这是人工
试听的结论。普通 PSID 每帧只调一次 `play()`、没有帧内 `$D418` 写入，两套核心的
寄存器流本就接近。所以：

| 曲子 | 用哪个 |
|---|---|
| 普通 PSID | `--engine native`（默认仍是 `lsfp`，两者都试一遍最稳） |
| digi 鼓 / 真 RSID（`play=0000`） | `--engine lsfp` |

**digi 鼓的时间精度**和 `sidtest` 是同一份代码（`src/spfm_pad.c`），所以
`--pad` 那一整套在这里同样能用，参数和默认值一字不差：

```cmd
spfmplayer.exe sidvgm\rsid\turboutrun\turboutrun_s01.sidvgm ^
    --pad 1 --pad-window 50 --pad-local 50 --pad-scope digi

:: 活体 .sid 也一样，不用 --seconds：一帧一帧地录、一帧一帧地放
spfmplayer.exe sid\rsid\turboutrun.sid ^
    --pad 1 --pad-window 50 --pad-local 50 --pad-scope digi
```

活体 `.sid` 每帧在播放之前就已经渲染完，所以帧内的每一处间隔都是已知的，填充照常
生效；只有帧边界跨不过去（下一帧还不存在），而那是 ~20 ms 的静音，远大于
`--pad`，本来也不会被填。唯一要注意的是录制器：`--engine native`（内置 6502）
看不到帧内 `$D418` 写入，那种情况下闸门永远打不开，鼓也就没了——digi 曲目保持默认
的 `lsfp` 即可。参数表见
[docs/播放器_spfmplayer.md §4.1](docs/播放器_spfmplayer.md) 与
[README 的 `--pad` 一节](#数字鼓digi音质pad-系列)。

旧的 `sidtest.exe sidplay` 仍然保留，走的就是 `native` 那条路。详见
[docs/播放器_spfmplayer.md](docs/播放器_spfmplayer.md)。

播放列表按键：`n` 下一首、`b` 上一首、`,` 上一个子曲、`.` 下一个子曲、`q` 退出。

## 调试与录制：`sidtest.exe`

`sid/` 下面有 12 首单曲、`sid/rsid/` 里 111 首、`sid/rsid/ganasis/` 里 3 首（共 126）。`sidtest` 是上机调试工具
（探针、时序、寄存器扫描），它的 `.sid` 播放走内置 6502，用于对照和离线录制。

```cmd
sidtest.exe sidinfo sid/Commando.sid              :: 看标题、PAL/NTSC、子曲数
sidtest.exe sidplay sid/Commando.sid              :: 无限播，按键停
sidtest.exe sidplay sid/R-Type.sid --seconds 120  :: 只播 120 秒
sidtest.exe sidplay sid/R-Type.sid --subsong 3    :: 换子曲（0 起）
sidtest.exe sidplay sid/R-Type.sid --speed 1.5    :: 1.5 倍速
sidtest.exe sidlist sid                           :: 整个目录连着放
sidtest.exe sidlist sid/rsid --from 10            :: 从第 11 首开始

:: 预渲染的寄存器流也能直接放，不再跑 6502
sidtest.exe sidplay sidvgm\Golden_Axe.sidvgm
sidtest.exe sidlist sidvgm                        :: sidlist 也扫 .sidvgm / .sidreg
```

播放列表里按键：`n` 下一首、`b` 上一首、`,` 上一个子曲、`.` 下一个子曲、`q` 退出。
不带 `--seconds` 时每首一直播到你按键，没有时长上限，也不去猜循环点。

**`sidtest` 的默认行为是冻结的**：`.sid` 仍然走内置 fake6502（每帧一次 `play()`、
`play=0000` 靠 `$FFFE`/`$0314` 猜入口），RSID 没有任何特殊处理，不加新参数时输出
与以前逐字节相同。新增的是两类东西：认识 `.sidvgm` 这个容器（读完交给 `.sidreg`
现成的那条回放路径），以及下面 `--pad` / `--digi` 这些**必须显式开启**的 digi
调音旋钮。`sidtest.exe` 不链接 libsidplayfp，想用那个引擎只有 `spfmplayer.exe`。

| 参数 | 作用 | 默认 |
|---|---|---|
| `--seconds N` | 提取/播放多长 | 0 = 无限 |
| `--subsong N` | 子曲序号，0 起 | 文件默认 |
| `--speed X` | 播放倍速 | 1.0 |
| `--proto P` | 写入协议：`1step`（一条 Path A）或 `2step`（两条 Path B） | `1step` |
| `--no-cache` | 不读也不写 `.sidreg` 缓存 | 关 |
| `--cache-dir DIR` | 缓存目录 | `sid_cache` |

写协议是唯一需要按硬件调的参数：这套接线下 SID 是异步写器件，`1step` 实测兼容性
更好（`2step` 会放坏一部分曲子）；换回旧的四芯片接线时用 `--proto 2step`。
启动时会打印实际用的协议。

### 数字鼓（digi）音质：`--pad` 系列

这是目前唯一能让 digi 鼓"听着像原曲"的办法，也是唯一需要按曲子调的一组参数。

**为什么需要它。** 数字鼓是每 ~136 µs 写一次 `$D418`。老路径靠主机 `Sleep` 给
每个采样计时，而 Windows 的睡眠精度是毫秒级——比 136 µs 大 7 倍。采样间隔一抖，
鼓的音色就没了（发闷、像被降采样）。而 136 µs 在 1.5 Mbaud 下正好是 **20.4 字节**：
命令占 4 个，剩下 16 个用 NOP（`0x80`）填满，时间就由 UART 硬件时钟精确复现，
抖动从 ~1 ms 降到 1 个字节时间（6.7 µs）。

```powershell
# 推荐起手式：只填鼓侧的间隔，每 50 ms 内最多占 50% 线速
.\build\sidtest.exe sidplay "sidvgm\rsid\turboutrun\turboutrun_s01.sidvgm" `
    --pad 1 --pad-window 50 --pad-local 50 --pad-scope digi
```

| 参数 | 默认 | 说明 |
|---|---|---|
| `--pad MS` | 关 | 填充 ≤MS 的间隔。**越大鼓越好，也越吃带宽** |
| `--pad-scope all\|digi` | `all` | `digi` 只填与 `$D418` 相邻的间隔，不动旋律 |
| `--pad-window MS` | 0 | 滑动窗口；配合 `--pad-local` 限制局部超支 |
| `--pad-local PCT` | 100 | 窗口内允许的线速上限 |
| `--pad-duty PCT` | 75 | 全局平均上限（漏桶） |
| `--pad-lead MS` | 25 | 主机领先音乐多少 = 延迟 + 欠载余量 |
| `--pad-chunk KB` | 2 | 每次 USB 传输的块大小 |
| `--pad-burst MS` | 200 | 漏桶能攒多少 |
| `--pad-min MS` | 0 | 短于此的间隔不填 |
| `--pad-lag MS` | 0 | 线上时间领先音乐过多时暂停填充 |
| `--pad-partial` | 关 | 允许半填；默认全填或全不填（半填会造成变速感） |
| `--pad-rate HZ` | 200 | `$D418` 写入密度达到多少才算"鼓段落" |
| `--pad-hold MS` | 60 | 鼓停下来之后还继续填多久 |
| `--pad-always` | 关 | 忽略密度闸门，整首无条件填（旧行为） |

**`--pad` 只在鼓段落里生效。** 填充替换掉主机计时，前提是这一段足够密：只有在
`$D418` 写入密度过 `--pad-rate` 的地方，填充才有用、也才付得起带宽。PSID 曲目、
以及 digi 曲目的前奏（比如 Giana RSID 开头约 4 秒）每秒只写几十次 `$D418`，
那里如果照填，主机会按 `--pad-lead` 提前跑，而稀疏段产生的字节远少于线路排空
速度，芯片就饿着等，然后一次成团吐出——听感就是"卡顿 + 节奏不对"，和鼓完全
无关。所以程序在回放前先把整条流扫一遍，标出"密度够"的区段，只在标出来的地方
切换到填充节拍，其余部分走原来那套主机截止时间，与普通 PSID 回放逐字节相同。
`pad:` 行会打印实际生效的区间，例如 `gated on 4.0-159.0 s`；如果整首都不够密，
它会打印 `no dense $D418 passage` 并完全按普通路径播放。

**"pad 越大越好但速度不均匀"是局部超支。** 全局 `--pad-duty` 按整首平均，
看不见 20 ms 窗口内的尖峰：平均 56% 的一首，有些 20 ms 窗口会到 105%。一旦超
100%，那段时间的字节排不下，`FT_Write` 阻塞，主机错过下一个录音时间点，整首往后
推——听感就是忽快忽慢。`--pad-window` + `--pad-local` 就是给这种尖峰加的就地闸门：
超了就当场放弃那一处填充，该间隔退回主机计时。

结束时会打印两行，用来判断调得对不对：

```
  link: 800 transfers (40/s), 1636484 bytes, largest 2048 B, wire 55%
  pad: 9427 ms filler, 834 gaps refused, gated on 12.0-151.4 s
```

`wire` 是平均占空比；`refused` 是被闸门拒掉的间隔数——尖峰多的曲子上它会涨，
那是闸门在起作用，不是坏事。`--digi HZ`（默认关）是另一条正交的旋钮：
把 `$D418` 按 1/HZ 重采样，**只会降低鼓的信息量**，省带宽但音质变差。

离线渲染（不需要硬件，也不需要 FTDI）：

```cmd
build\sidextract.exe sid/R-Type.sid rtype.sidreg --seconds 120 --subsong 0
```

`.sidreg` 是纯文本 `时间(ms) 寄存器 值`，可以直接喂回 `sidplay`，也可以拿来差分对比：

```cmd
sidtest.exe sidplay rtype.sidreg
```

**性能**：30 秒的音乐提取约 30 ms（旧 Python/py65 版要几分钟）；实机 10 秒 R-Type
最大滞后 2 ms。缓存目录 `sid_cache/` 已在 `.gitignore` 里。

### 一次性转好整个目录

`sidvgm/` 是给 `sidplay` / `sidlist` 直接回放的预渲染流，和 `sid/` 分开放
（同样被 `.gitignore` 排除，因为内容是同一批有版权的曲子）：

```bash
./tools/convert_all_sidvgm.sh --seconds 60
# sid/x.sid -> sidvgm/x.sidvgm，sid/rsid/y.sid -> sidvgm/rsid/y.sidvgm
```

已有输出会跳过，中断后重跑即可续；`--force` 全部重录。录制器是
`sidextract` 的默认 libsidplayfp，digi 鼓和真 RSID 的节奏都不会丢。

## 三声部分配

| 声部 | 波形 | 用途 | 包络 |
|---|---|---|---|
| 1 | 脉冲波 `0x40` | 旋律 | AD=0x08（A=0，D=300 ms）SR=0x06（S=0，R=204 ms） |
| 2 | 三角波 `0x10` | 低音 | AD=0x0A（D=1500 ms）SR=0x06 |
| 3 | 噪声 `0x80` | 打击乐 | 底鼓 0x0400/300 ms、军鼓 0x0E00/240 ms、踩镲 0x2400/168 ms |

**钢琴感来自 `sustain = 0`。** SID 的 sustain 是"按住键时保持的音量"：
填 15 会让音符一直满音量直到下一个音（风琴感），填 0 才会自然衰减到消失。
音符时值结束前一个 tick 还会主动降 gate，保证每个音都有干净的 0→1 重触发边沿。

## 编译

MinGW-w64（本机在 `D:\msys64`）：

```bash
export PATH="/d/msys64/mingw64/bin:/d/msys64/usr/bin:$PATH"
make            # 全部：sidtest + spfmplayer + 两个离线工具
make player     # 只编 build/spfmplayer.exe（边跑边听的那个）
make tools      # 只重新编两个离线工具（硬件程序正在跑时用这个）
make ref        # 只编参考渲染器 build/lsfpref.exe
```

产物在 `build/`：

| 文件 | 作用 |
|---|---|
| `spfmplayer.exe` | **听音乐用这个**：`.sid` / `.sidvgm` / `.sidreg` / 目录，走真芯片 |
| `sidtest.exe` | 上机调试工具：寄存器试探、时序扫描、自检（也要 `ftd2xx64.dll`） |
| `sidextract.exe` | `.sid` → `.sidreg` / `.sidvgm` |
| `sidvgmplay.exe` | 播放 `.sidvgm` / `.sidreg` / `.sid`，输出 WAV 或实时出声 |
| `lsfpref.exe` | 音质标杆渲染器（`make ref`），原版 API，不含本项目 SID 代码 |

两个离线工具的 SID 引擎用第三方的 libsidplayfp 3.1.2 + reSIDfp 1.3.0，
静态库和头文件已经放在 `third_party/local/`，**直接 `make` 就能编，不需要先建库**。
要从上游 release tarball 重新建库（换版本时）：

```bash
/d/msys64/usr/bin/bash.exe tools/build_libsidplayfp.sh
```

必须用 MSYS2 的 bash；Git Bash 的 autoconf 看不到 gcc。细节和三个坑见
[docs/libsidplayfp构建.md](docs/libsidplayfp构建.md)。

## 离线播放 / 试听（不需要硬件）

```powershell
# 实时出声，.sid 直通 libsidplayfp，和标杆逐字节相同
.\build\sidvgmplay.exe sid\turboutrun.sid

# 整目录连播，每首 60 秒
.\build\sidvgmplay.exe sid --seconds 60

# 出 WAV
.\build\sidvgmplay.exe sid\turboutrun.sid --wav to.wav --seconds 20

# 和真芯片走同一条路：先录寄存器流，再重放
.\build\sidvgmplay.exe sid\turboutrun.sid --record

# 8580 滤波曲线 / 只打印标题
.\build\sidvgmplay.exe sid\Golden_Axe.sid --8580
.\build\sidvgmplay.exe sid --info
```

按键：`n` 下一个文件、`b` 上一个、`,` / `.` 切子曲（仅 `.sid`）、`q` 退出。

`--engine lsfp|websid|native` 选录制器，`--model lsfp|websid|native` 选音频后端，
默认都是 `lsfp`。**带中断、带数字鼓的曲目只有 lsfp 是对的**（WebSid 在
`turboutrun.sid` 上鼓点瞬态 0 vs 55）。详见
[docs/sidvgm录制与离线播放.md](docs/sidvgm录制与离线播放.md)。

## 用法

在 `build/` 目录下（Windows cmd）：

```cmd
sidtest.exe list                                # 枚举 FTDI 设备
sidtest.exe init                                # 复位 + 初始化 slot 3
sidtest.exe selftest                            # 不上硬件，验证生成的字节流
sidtest.exe music                               # 三声部小曲（默认小星星）
sidtest.exe music --song ode                    # 欢乐颂
sidtest.exe music --song birthday               # 生日快乐
sidtest.exe music --song bach                   # 巴赫（移植自 Arduino_SID/SID_Bach）
sidtest.exe music --list                        # 列出所有曲子
sidtest.exe music --bpm 160 --loops 3           # 改速度和重复次数
sidtest.exe scale                               # C 大调音阶（方波）
sidtest.exe scale --wave saw --filter           # 锯齿 + 低通滤波
sidtest.exe chord                               # C / Am / F / G / C 三声部和弦
sidtest.exe noise                               # 噪声频率扫描
sidtest.exe pwm                                 # 占空比扫描
sidtest.exe filter                              # 滤波器截止频率扫描
sidtest.exe adsr                                # 四组 ADSR 对比
sidtest.exe checkup                             # 上电五项检查（需要万用表/示波器）
sidtest.exe interactive                         # 手敲寄存器
sidtest.exe --dry-run music --song bach         # 不连硬件，打印解码后的总线动作
```

在 git bash 里把 `sidtest.exe` 换成 `./build/sidtest.exe` 即可。

常用选项：`--slot N`（默认 3）、`--device N`（默认 0）、`--write-mode`、`--gap N`、`--verbose`、`--repeat N`。

## 关键约束

- 复位后 `0x18`（音量）= 0，**不写就没有声音**
- 初始化要先清零全部寄存器（374 上电后 Q 输出不定）
- `TRIG_n = ¬A0 ∨ /WR ∨ CSn` 必须经 74HCT32 译码；直连 CSn 会在地址相写入垃圾值导致起音咔哒
- `TRIG_n` 只驱动 SID 的 `/CS`（pin6），`R/W`（pin7）接 SPFM 的 `/WR`。
  **不要再把 `TRIG_n` 同时接到两个脚**——一个 74HCT32 门带两个负载会拖慢边沿，
  那正是早期"单次写入失真"的真正原因
- SID 的 pin8 是 PHI2，不是写信号；接错则完全无时钟
- 6581 需要 +12V（8580 是 +9V），缺了完全无声且很难察觉
- `0x18` 的 bit4–7 是滤波器模式 + 声部 3 静音，**不是波形开关**
