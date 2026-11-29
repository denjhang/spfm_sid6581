# rp2350 —— SID 6581 控制器固件（RP2350A）

> **v1.10（2026-11-25）**：**共享并行总线只剩一个写入口，在 Core 1。**
> 新增 `src/bus_sink.c`：一张芯片表（`bus_chip_t {name, write}`）+ 一条
> 1024 深 SPSC 队列 + 一个挂到 `sched` 上的源。主机发来的
> `CMD_WRITE_REG` / `CMD_WRITE_AY` 现在只是 `bus_sink_push()`，写发生在
> Core 1，和 SID 的事件按绝对时刻一起排序。
> **这修掉了 §14.7 那个潜伏竞态**：老的 YM/AY 通路在 Core 0 直接往 PIO
> FIFO 塞字，而 `s_ay_sm` 从来没被 claim 过、值是 0，正好等于 `s_bus_sm` ——
> 一次 SID 写要连推 17 个字，中间可以被插进一截 AY 的字，总线上于是出现
> "地址相位是 SID、数据相位是 AY"。那个假独占的槽位已删除；**AY 和 SID
> 共用一个 SM 是对的**，因为写已被 `sched` 串行化。
> AY 通路**只保留架构和接口、没有上板验证**（板上没芯片、主机也不发
> `CMD_WRITE_AY`）；接上时要做的三件事写在文档 §16.3。
> 上板实测：Golden_Axe 8 s、Giana RSID 8 s、turboutrun 8 s、
> `run /APPS/DEMO.ELF` → `0xA5A5045A`、`hidbench` 6328 帧/s，全部正常。
> **这一版必须重烧固件**（uf2 md5 `27965c57f5b8354953f4cecaa200187a`）。
> 详见 [../docs/平台化_Flash卷与热加载.md](../docs/平台化_Flash卷与热加载.md) §16。
>
> **热加载的真实进度（2026-11-25 盘点，详见文档 §17）**：
> 业务 APP **1/6**（位置无关 ELF 能装能跑，但没有任何真实业务是 APP），
> PIO 程序 **0/7**（一行没写）。两条线剩下的**全部是内核工作**，所以
> **改内核仍然要烧固件**——这一点不会因为架构变好而消失。
> 真正开始省烧录的两件事：PIO blob 开机装载（P5）和 APP yield（B3）。
> 每一步必须做什么、要烧几次，文档 §17.5 有预算表。
>
> **v1.9（2026-11-29）**：**Core 1 的 1 µs 级定时升级成"总定时器"，SID 变成
> 挂在它上面的一个源。** 内核切成四层：`sched.c`（选最早到期、精确等待）/
> `sid_source.c`（SID 的队列与时间线）/ `sid_hw.c`（总线、PHI2、/CS、IC#）/
> `main.c`（HID 与命令分发）。等待策略从"全速空转"改成"500 µs 以上挂 timer1
> alarm 睡、以内纯自旋"——阈值由 digi 鼓点的 137~181 µs 间隔定，保证那段最
> 要紧的路径上没有任何中断参与。
> **ELF 热加载改成位置无关**：APP 基址 0 链接 + `-Wl,--emit-relocs`，装载器逐条
> 套 `R_ARM_ABS32`。实测 `run /APPS/DEMO.ELF` 返回 `0xA5A5045A`，entry
> `0x20040005`，重定位确实套上了。
> 详见 [../docs/平台化_Flash卷与热加载.md](../docs/平台化_Flash卷与热加载.md) §13。
>
> **v1.8（2026-11-29）**：**板载 16 MB QSPI flash 变成设备自己的文件系统**，
> 换文件不再需要烧录。实测芯片 Boya BY25Q128AS（JEDEC `68 40 18`），全址可用。
> 分区只有两段：`0x000000` +512 KB 固件、`0x080000` +15.5 MB littlefs。
> **Windows 看不见这块 flash**（littlefs 它认不出；冒充 FAT 要在 SRAM 里维护
> 假目录，只能放一小部分内容），所以文件操作全走 HID：
> `build\rpfm_fs.exe put/get/ls/rm/mkdir/stat`。实测 8 KB 往返 169/61 ms、
> 6.7 MB sidvgm 94/138 KB/s，md5 全一致；**播放中传文件不中断**。
> 旧的 MSC 方案已整套删掉（`msc_flash.c`），设备枚举回到 CDC + HID。
>
> **v1.6（2026-11-27）**：`Q` 退出后音符残留彻底修掉。根因是固件竞态——
> `CMD_SID_START` 由 Core 0 直接置闸门，而 `CMD_SID_STOP` 只是待处理标志，
> Core 1 稍后执行 stop 时把刚开的闸门又关上，**连带截掉了主机的清寄存器事件**，
> 芯片保留旧音量。现在三个控制转换都在 Core 1 按 reset → stop → start 处理；
> 退出再加一道 `CMD_RESET`（IC# 脉冲 + 清全部寄存器）。**这一版必须重烧固件**
> （uf2 md5 `ae4ce6d2e60120cdaac63ab80d7ef9d6`）。
>
> **v1.5（2026-11-27）**：两处收尾。① `Q` 退出现在**立刻**静音（旧版要等队列
> 播完，最多还能响一秒多；换曲本来就是立刻停的）。② 修掉 `.sid` 开头的整段
> 偏移：t=0 曾定在 init 之后的第一个 play 突发，把 init 末尾那段真实会发声的
> 空档吞掉了，整首曲因此提前 14–67 ms——这就是 Giana RSID "第一个音符轻微抢拍"。
> 改成 t=0 = 第一条寄存器写入之后，和 `lsfpref.exe` 参考音频的互相关从 0.86 升到
> 0.992、偏移从 17.14 ms 降到 0.09 ms。
>
> **v1.3（2026-11-27）**：PSID 抖动已解决，上机耳测确认"几乎没有明显的音符错乱"。
> 修的是三处时间轴缺陷（播放列表第 2 首起赶拍子、队列见底后 digi 退化、
> 预填按条数算），另外 `.sid` 改成全程实时流式、不再绕 `.sidvgm` 量化。
> **硬件不用改。**
>
> 保留 SPFM 风格的并行总线（而不是照 USBSID 直驱）是一个有意的选择：同一条总线
> 上还能挂 FM / PSG / 其他芯片一起演奏，这是标准化的做法，比省三颗 IC 重要。

这是 SPFM 方案的替代品。SPFM 协议的帧内时序上限（见 [../docs/SPFM时序精度上限.md](../docs/SPFM时序精度上限.md)）
由 RP2350A 自己生成总线时序解决——主机只送带微秒时间戳的事件，抖动到不了芯片。

> **时间戳的来源要说清楚。** libsidplayfp **不输出** `.sidvgm`，这个格式是本项目
> 为了把 SID 寄存器流标准化（借用 VGM 容器）自己定的。`sid_lsfp.cpp` 记录的是
> libsidplayfp 的 PHI1 周期数，写盘时按 `1000/clock_hz` 折成毫秒、再量化到
> 44100 Hz 的 tick 网格。**所以 `.sidvgm` 里 1 tick = 22.676 µs 是量化后的下限，
> 不是 SID 真实写入间隔的下限**；真实间隔可以更细。详见
> [../docs/直驱还是锁存_RP2350接SID审计.md](../docs/直驱还是锁存_RP2350接SID审计.md) §2。

## 现状

| 项 | 状态 |
|---|---|
| RP2350A → 2× 74LVC245 → 374/02/32 → SID 6581 | ✅ 出声 |
| PHI2 由 PIO 生成 985 248 Hz（PAL）/ 1 022 727（NTSC） | ✅ 已验证 |
| 自动烧录（HID `CMD_BOOTSEL`） | ✅ 每次都用，不用按按钮 |
| **`.sidvgm` / `.sid` 实时播放（`rpfm_sid.exe`）** | ✅ **v1.3 上机确认：音符错乱现象已消除** |
| 双核：Core 1 跑总线，Core 0 只剩 USB | ✅ |
| 水位线反压（队列 >6000 条就等） | ✅ |
| 换曲边界 `CMD_SID_STOP`：队列丢弃 + 时钟重锚 | ✅ 2026-11-26 |
| 队列见底自动重锚（digi 稀疏开头不再退化成噪音） | ✅ 2026-11-26 |
| 预填按音乐时间 + 事件数双判据 | ✅ 2026-11-26 |
| `.sid` 全程实时流式，不绕 `.sidvgm` 量化 | ✅ 2026-11-27 |
| `--hold N` 写入窗口可调（1..32，默认 12） | ✅ 2026-11-27 |
| **`Q` 退出立刻静音**（STOP + 清寄存器 + START） | ✅ v1.5 |
| **退出走 `CMD_RESET`**（IC# 脉冲 + 清全部寄存器，队列归零才关句柄） | ✅ v1.6 |
| **`CMD_SID_START` 改成请求，消除与 STOP 的竞态** | ✅ v1.6 |
| **t=0 = 第一条寄存器写入**（不再吞掉 init 末尾空档） | ✅ v1.5 |
| 4 颗 WS2812 音量表（3 声部 sustain×gate + 主音量） | ✅ 亮度已确认 |
| `.sidreg` 事件流播放（`tools/sid_stream.exe`） | ✅ 早期工具，保留 |
| **16 MB QSPI flash + littlefs**（15.5 MB 可用，掉电安全） | ✅ v1.8，真板验证 |
| **HID 传文件**（`build/rpfm_fs.exe` put/get/ls/rm/mkdir/stat） | ✅ v1.8，8 KB/6.7 MB 往返 md5 一致 |
| **Core 1 总定时器 + 源模型**（SID 只是第一个源，下一个芯片不用抢核） | ✅ v1.9，A_Pig_Quest / Giana 回归通过 |
| **ELF 热加载（位置无关）** | ✅ v1.9，`run /APPS/DEMO.ELF` → `0xA5A5045A` |
| **PIO 程序热加载** | ❌ 未做（指令本身就是 4–8 字节，但见下） |
| 多文件管理 | ❌ **需要 `rpfm_fs.exe` 逐个传**（没有盘符，Windows 认不出 littlefs） |

## 硬件

| 信号 | GPIO | 去向 |
|---|---|---|
| D0–D7 | 0–7 | U1 74LVC245 A1–A8 |
| WR# | 8 | U2 → SID pin7 (R/W) |
| /RD | 9 | U2（预留） |
| A0 | 10 | U2 → 374 `LE` 逻辑 |
| DIR | 11 | U1 pin1（1 = 写） |
| CS0# | 12 | U2 → U5 pin5 |
| PHI2 | 14 | SID pin8（**PIO 输出**，不用晶振） |
| WS2812 | 16 | 板载（不可动） |
| IC# | 21 | SID pin5 |
| LED | 25 | 板载（不可动） |

完整接线见 [../docs/接线表_完整_RP2350A.md](../docs/接线表_完整_RP2350A.md)。

> **`CS0#` 实际是常量 0。** `write_reg_sid()` 每次写都调 `cs_select(0)` 把它拉低，
> 之后不再拉回，所以 `TRIG_n = ¬A0 ∨ /WR ∨ CSn` 里的 CS 项从来不起作用。
> 现在的片选不承担任何选择工作，多片 SID 靠这条线是选不出来的。
> 这只是架构冗余，不是故障——但"片选可以单独控制时序"这种说法在当前固件里不成立。
>
> 为什么保留三颗 IC、要不要取消锁存器、直驱能省多少，全部量过并写在
> [../docs/直驱还是锁存_RP2350接SID审计.md](../docs/直驱还是锁存_RP2350接SID审计.md)：
> 结论是不必为时序改电路（吞吐余量 5 倍以上），锁存器可以在下次打板时整组删掉。

## 构建

```bash
export PATH=/d/msys64/ucrt64/bin:/d/msys64/mingw64/bin:/d/msys64/usr/bin:/usr/bin:/bin
cd E:/working/zcode-projects/spfm_sid6581/rp2350
cmake -S . -B build -G "Unix Makefiles" \
      -DCMAKE_MAKE_PROGRAM=/d/msys64/usr/bin/make.exe \
      -DPICO_PLATFORM=rp2350-arm-s -DPICO_BOARD=pico2
cmake --build build -j8
```

产物：`build/rpfm_sid_player.uf2`（SID 播放器）、`build/led_test.uf2`（流水灯自检）、
`build/flashprobe.uf2`（读 flash 的 JEDEC/SFDP/容量）、`build/lfstest.uf2`
（littlefs 自检）。

主机侧工具（在仓库根目录跑，复用 `build/*.o`）：

```bash
bash rp2350/scripts/build_host.sh     # -> build/rpfm_sid.exe
bash rp2350/scripts/build_probes.sh   # -> 探针 + build/rpfm_fs.exe + build/lfstest.exe
```

依赖：ARM GCC 16.2 + picotool 2.3.1（在 `/d/msys64/ucrt64`），Pico SDK 2.2.0 已随仓库带在 `pico-sdk-2.2.0/`。

## 设备文件系统（v1.8 新增）

板载 16 MB QSPI flash 上跑了 littlefs（`0x080000` 起的 15.5 MB）。
**Windows 看不见它**——littlefs 不是 Windows 认识的文件系统，而冒充 FAT
需要在 SRAM 里维护一份假目录，容量和一致性都是负担。所以文件操作走 HID：

```powershell
cd E:\working\zcode-projects\spfm_sid6581
.\build\rpfm_fs.exe ls /                        # 列根目录
.\build\rpfm_fs.exe put .\app.bin /APPS/APP.BIN # 上传（覆盖同名）
.\build\rpfm_fs.exe get /APPS/APP.BIN .\back.bin
.\build\rpfm_fs.exe mkdir /LOGS
.\build\rpfm_fs.exe rm /LOGS/OLD.TXT
.\build\rpfm_fs.exe stat /APPS/APP.BIN
```

实测 8 KB 往返 169 / 61 ms，6.7 MB 文件 94 / 138 KB/s，**播放中传文件不中断**。

> **在 Git Bash 里跑要加 `export MSYS2_ARG_CONV_EXCL='*'`**，否则
> `/APPS/APP.BIN` 会被 MSYS 路径转换改成 `D:/Program Files/Git/APPS/APP.BIN`。
> PowerShell 没这个问题。

> **同一时刻只能有一个程序占用 HID**。跑 `rpfm_fs` 之前先退出 `rpfm_sid.exe`。
> 工具会校验上行帧的 seq，如果回复属于别的命令会明确报
> "another program is using the board's HID link"，而不是把别人的数据当成自己的。

离线批量管理（不需要板子在跑，但要进 BOOTSEL）：

```bash
picotool save -r 0x10080000 0x10FFFFFF dev.bin -t bin
python -m littlefs list    --block-size 4096 dev.bin
python -m littlefs extract --block-size 4096 dev.bin outdir/
```

## 自动烧录

```powershell
cd E:\working\zcode-projects\spfm_sid6581\rp2350
.\tools\rpfm_bootsel.exe     # 让板子自己进 BOOTSEL
# 等 G: 盘出现，然后
Copy-Item .\build\rpfm_sid_player.uf2 G:\
```

固件里 `CMD_BOOTSEL (0x20)` 调 `reset_usb_boot()`，所以永远不用按按钮。

## 播放 .sidvgm / .sid

`tools\sid_stream.exe` 是上一轮的临时工具（只认 `.sidreg`）。正式播放器是
`build\rpfm_sid.exe`，它是 `..\src\spfmplayer.c` 换传输层改出来的：
播放列表、键盘、libsidplayfp 录制、`.sidvgm`/`.sidreg` 回放都沿用，
只把 SPFM 总线换成 RPFM HID 帧。

```powershell
cd E:\working\zcode-projects\spfm_sid6581
.\build\rpfm_sid.exe sidvgm\turboutrun              # 整个文件夹连播
.\build\rpfm_sid.exe "sidvgm\atmos.sidvgm" --seconds 60
.\build\rpfm_sid.exe sid\games                      # .sid 直接用 libsidplayfp 跑
.\build\rpfm_sid.exe "sid\rsid\RoboCop_3.sid" --hold 6   # 缩短写入窗口
```

关键部分：

- **`.sid` 一律实时流式播放**，中间不经过 `.sidvgm`。libsidplayfp 给出的是
  **PHI1 周期级**的时间戳，写进任何容器都要先量化到那个容器的时间基，
  实时路径没有这一步，所以拿到的是引擎能给出的最细精度。
  `--seconds` 在实时循环里生效（到了就停），不再先录完整段再回放。
- **`.sidvgm` 是另一回事**：它借 VGM 的容器（44100 Hz tick），时间戳只能是
  1/44100 s 的整数倍，**这是量化后的下限 22.676 µs，不是 SID 真实间隔的下限**。
  实测真实间隔可以细到 4.06 µs（4 个 PHI2 周期）。所以同一个曲子用 `.sid`
  播放比用 `.sidvgm` 播放时间精度更高。
- **时钟由曲子的 region 决定**：板子收到 `CMD_PHI2` 后切 985248 / 1022727 Hz。
- **时间戳在事件里**：主机把每个写连同 µs 增量一起推给板子，板子按绝对
  deadline 执行。所以 USB 抖动不影响发声时刻。
- `--pad` / `--digi` / `--proto` 全部**不存在**——它们是为 1.5 Mbaud UART 补时序的，
  这里每个事件自带微秒时间戳，没有线速问题。

### `--hold N` —— 唯一能改写入间隔的参数

一次寄存器写在总线上是 `hold + 5` 个 PHI2 周期（地址相 3 字 + 数据相 hold 字
+ 释放 1 字 + 空闲 1 字），所以

```
单写耗时 = 1.65 µs（固定开销）+ (hold + 5) × 1.015 µs（PAL 一个周期）
```

| `--hold` | 单写耗时 | 说明 |
|---|---|---|
| 1 | 7.73 µs | `/CS` 窗口只有 1.015 µs。**v1.3 之后上机确认与 12 差别已不明显** |
| 4 | 10.78 µs | 接近 Edge of Disgrace / Arkanoid 的 4 周期真实间隔 |
| 6 | 12.81 µs | ≈ Golden Axe / Turbo Outrun 的 6 周期（6.09 µs） |
| 8 | 14.84 µs | |
| **12** | **18.90 µs** | **默认** |
| 16 | 22.96 µs | 超过 22.676 µs，`.sidvgm` 的 1-tick 连发开始被压 |
| 32 | 39.20 µs | 上限 |

`hold` 越大，`/CS` 低电平窗口越长（越容易锁存成功），但单写越慢，
密集段落越容易被压成等距。这是唯一一个"窗口长度"和"时间精度"直接对冲的旋钮。

**一条被推翻的结论，记在这里免得后人再走一遍。** v1.2 时代 hold 从 1 改到 12
之后 digi 鼓从噪音变正常，当时归因于"/CS 窗口太短，SID 来不及锁存"。v1.3 修完
三处时间轴缺陷（换曲不重锚、队列见底不重锚、预填按条数算）之后重新上机，
**hold=1 和 hold=12 的差距已经几乎听不出来**。

所以当时的根因不是窗口长度，而是时间轴：队列见底后 deadline 已经过期，
整批事件按总线速度灌出去，hold=1 时"按总线速度"和"按乐谱速度"差得最多，
听起来就是鼓声散架；hold=12 时两者都慢，反而被掩盖了。也就是说**当时用
长窗口掩盖了一个调度 bug**。现在调度对了，窗口长度就不是瓶颈了。

给硬件测试用的比对基准（真实 PHI2 周期数，由 libsidplayfp 原始流算出）：

| 曲子 | 最小真实间隔 | 折合 PHI2 周期 |
|---|---|---|
| Edge of Disgrace | 4.060 µs | 4.00 |
| Arkanoid | 4.060 µs | 4.00 |
| Golden Axe | 6.090 µs | 6.00 |
| Turbo Outrun | 6.090 µs | 6.00 |
| RoboCop 3 | 9.135 µs | 9.00 |

`hold=1` 时单写 7.73 µs，仍比 4.06 / 6.09 慢，所以**现有总线的理论下限
就够不到最密的那些段落**。要真正复现 4 周期间隔，得取消地址相的 3 个字
（即直驱，见审计文档）。

## 板载 WS2812：三个声部音量表 + 一个写入密度表

4 颗灯 = 3 个声部 + `$D415-$D418`，**颜色固定**。三颗声部灯显示音量，
红灯显示写入密度——两者不一样，因为这两件事本来就不一样：

| 灯 | 声道 | 颜色 | 亮度取自 |
|---|---|---|---|
| 0 | 声部 1（`$D400-$D406`） | 绿 | sustain `$D406` 高半字节，`$D404` bit 0 = 1 才算 |
| 1 | 声部 2（`$D407-$D40D`） | 蓝 | sustain `$D40D` 高半字节，`$D40B` bit 0 = 1 才算 |
| 2 | 声部 3（`$D40E-$D414`） | 黄 | sustain `$D414` 高半字节，`$D412` bit 0 = 1 才算 |
| 3 | `$D415-$D418` | 红 | 该 20 ms tick 内这个块的写入条数 |

```c
lvl = sustain * LED_MAX / 15;                       // 声部，sustain 为 0 或 gate=0 时 lvl = 0
lvl = digi_writes_this_tick * LED_MAX / LED_FULL_HITS;  // 红，LED_FULL_HITS = 24
```

**为什么声部显示音量而不是密度：** SID 没有"每个声部一个音量寄存器"。真正决定
听感的是包络乘进波形、再由控制寄存器的 gate 位开关，而包络在芯片内部、固件
读不到。所以用外面能写的两个数：sustain（稳定电平，高半字节）和 gate（有没有
发声）。sustain=15 但 gate=0 的声部是**静音**的，把它点亮就是撒谎。

**为什么红灯显示密度而不是 `$D418` 的电平：** `$D418` 低半字节是总音量，**每一首
曲子在第一帧就把它写成 0x0F**。按电平显示的话红灯会永远满亮——试过，全曲目都亮，
还不如原来的密度表。所以红灯保留写入密度：那个块是 digi 鼓走的路，一串
`$D418` 写入就该闪。

旧规则对四颗灯都用写入密度，结果是 C-2048 这种"每帧把 25 个寄存器全写一遍 00"
的曲子四颗一起亮——它前 150 ms 三个门控位都还是 0，根本不出声，但清零也是写。
现在换成三颗看音量：C-2048 前 10 秒 500 个 tick 里 L0 一次都不亮、L1 只亮 22 个、
L2 只亮 12 个，红灯按 4 次/tick 稳定在亮度 2（很暗）。

`ws_frame()` 是唯一把 level 变成颜色的地方，它对每个通道都夹一遍 `LED_MAX`，
不存在绕过上限的路径。**没有累加**，所以不会有任何东西往上爬；也不做颜色混合，
所以没有灯会偏白。音量不变时 `want` 不变，连 WS2812 帧都不发。

RPFM 原版其实**完全没有亮度控制**：`ws_led_on()` 直接把 `cs_colors[slot]`
原样写进去，再挂一个 50 ms 定时器，超时 `ws_led_off_all()`。这里是它唯一
的中间态——同样的固定色，按音量调暗。

三条约束，别自己发明：

1. **颜色必须走 `urgb_u32()`**（GRB 顺序）。
2. **上限 `LED_MAX = 0x10`**，`ws_frame()` 里逐通道夹住。`led_test.c` 用的
   0x18 是"同时只有一两颗亮"时的值；这里四颗会一起亮，所以更保守。0x18
   在四颗全亮时偏亮，0x28 以上刺眼。
3. **`ws2812_update()` 发完 4 个字就返回，什么都不等。** 帧距靠
   `led_update()` 的 20 ms 节拍保证——那是 280 µs latch 时间的 60 倍。
   往里面塞 `busy_wait_us_32()` 会卡住主循环，而主循环还要喂 `tud_task()`
   和 SID 事件队列。

**灯和播放现在在不同核上，这条不再需要了。** 分核之前，播放的 deadline 等待
就在 Core 0 主循环里，那个 `while` 必须顺带调 `led_update()`，否则灯会停在
第一批事件的画面上。现在 `write_reg_sid()` 在 Core 1，`led_update()` 在
Core 0，互不影响。

灯的刷新在 `led_update()` 里 20 ms 一拍合成，**不在 `write_reg_sid()` 里**——
后者峰值 4500 次/秒，而一次 `ws2812_update()` 要占 PIO 约 120 µs。
`write_reg_sid()` 只把计数加到 `s_ws_hits[]`（Core 1 写、Core 0 读，所以是
`volatile`）。

## 上电行为

**不发声。** 早期版本上电会自检琶音，已删除。板子只清寄存器、
`$D418` 停在 0，等主机推事件。

## 协议

64 字节 HID 帧，`[CMD, SEQ, LEN, payload..., CRC8]`，CRC 多项式 0x31。

| CMD | 内容 |
|---|---|
| `0x30` | `CMD_SID_EVENTS` `[dt_lo,dt_hi,addr,data] × N` 带时间戳；`addr=0xFF` = 只等待不写 |
| `0x32` | `CMD_SID_WRITE` `[addr,data] × N` 立即写 |
| `0x31` | `CMD_PHI2` `[0=PAL/1=NTSC]` |
| `0x33` | `CMD_SID_STEP` `[1..32]` 数据相保持几个 PHI2 周期（默认 12） |
| `0x34` | `CMD_SID_START` 释放播放闸门 + 以"现在"为新原点重新锚定时钟（预填完成后发） |
| `0x35` | `CMD_SID_STOP` 关闸门、丢掉队列里剩下的、忘掉时间轴。**换曲边界用它** |
| `0x03` | `CMD_RESET` 清事件队列 + 复位 IC#（100 ms 脉冲）。开程序时用一次，**退出时也用它** |
| `0x20` | `CMD_BOOTSEL` |

## 源码结构

固件从 RPFM（`E:\working\vscode-projects\YM2163-Midi\RPFM`）原样复制后小改。
共 16 个文件 1688 行，**只动了三处**：

| 文件 | 改动 |
|---|---|
| `src/spfm_bus.pio` | 13 位 → 11 位（A1/A2 不用）；`autopull` 关掉 |
| `src/pio_cs.pio` | `autopull` 关掉 |
| `src/main.c` | 引脚号（CS 12 / DIR 11 / PHI2 14 / WS2812 16）、`phi2_init()`、`write_reg_sid()`、SID 事件队列与 Core 1 播放循环、WS2812 音量表 |

`src/phi2.pio` 是新增的，抄自 USBSID-Pico 的 `src/pio/clock.pio`（用 `set pins` 而不是 sideset）。
`src/ring_buf.h`、`src/command_buffer.h`、`src/vgm_player.h` 与 RPFM 逐字节相同。

主机侧：

| 文件 | 来源 |
|---|---|
| `tools/rpfm_link.[ch]` | `RPFM_Player/src/rpfm_hid.cpp` 改 C，增加 SID 事件批处理 |
| `tools/rpfm_sid.c` | `../src/spfmplayer.c` 换传输层（骨架、播放列表、键盘、libsidplayfp 录制全部沿用） |
| `scripts/build_host.sh` | 复用仓库 `build/*.o` 与 `third_party/local/lib` 静态库 |

### 诊断小工具（`rp2350/tools/`，都不发声、不改固件）

计时类问题不能靠猜，这几个工具各自只量一个数：

| 工具 | 量什么 | 用法 |
|---|---|---|
| `hidbench.c` | 主机这一端每秒能推多少 64 字节帧 | `hidbench.exe 1` → 本机 6846 帧/s = 10.2 万事件/s |
| `wbench.c` | 板子连续写寄存器的极限 | `wbench.exe 4000` → 18.9 µs/写 = 5.3 万写/s |
| `qprobe.c` | 固件上报的队列水位是不是真的 | `qprobe.exe`（推 2000 条应报 2000，推到 1.2 万应饱和在 8191） |
| `mutebench.c` | 静音序列（STOP+清寄存器+START）之后队列是否真的归零；不归零 = 清寄存器被截断、音符会残留 | `mutebench.exe 20` |
| `drainprobe.c` | 一段真实事件的实际播放速率 vs 文件本身 | `drainprobe.exe <file.sidvgm> <起始ms> <条数>` |
| `pairprobe.c` | 播放列表里"第 2 首"的开头是否赶拍子 | `pairprobe.exe <A.sidvgm> <B.sidvgm> 1200` |
| `gapsprobe.c` | 静音后接密集段，鼓的间距是否保住 | `gapsprobe.exe` |
| `liveprobe.c` | 走 libsidplayfp 实时路径时队列深度曲线 | `liveprobe.exe <file.sid> 0 12` |
| `lsfpdump.c` | 把实时 `.sid` 的事件流导成文本，和 `.sidvgm` 逐条 diff | `lsfpdump.exe <file.sid> 0 6` |
| `realprobe.c` | **libsidplayfp 原始写间隔**（未经 `.sidvgm` 量化），判断真实时间精度 | `realprobe.exe <file.sid> 20` |
| `originprobe.c` | 从 init 最后一个写到最后 play 首写之间那段空档有多长（旧 t=0 规则就吃掉了它） | `originprobe.exe <file.sid> -1 3` |
| `firstev.c` | 同一条曲的两条提取路径（`extract` / `stream`）前 N 条事件并排，看时间轴是否一致 | `firstev.exe <file.sid> -1 40` |
| `deadsim.c` | 只跑固件的 deadline 算法（无 USB、无队列），得到板子自己的节拍误差 | `deadsim.exe <file.sid> -1 60 6` |
| `replaywav.c` | 把我们的事件流灌进 reSIDfp 出 WAV，和 `lsfpref.exe` 的参考音频做互相关 | `replaywav.exe <file.sid> out.wav 4 -1` |
| `cmpfirst.c` | 实时 `.sid` 流与录制好的 `.sidvgm` 逐条比较时间戳 | `cmpfirst.exe <a.sid> <a.sidvgm> 40` |

一次编译全部（先跑过 `scripts/build_host.sh`，它提供 `.o` 和静态库）：

```bash
bash rp2350/scripts/build_probes.sh
```

## 踩过的坑

**完整清单见 [../docs/踩坑记录_RP2350移植.md](../docs/踩坑记录_RP2350移植.md)**，含代码、症状和成因。

摘要：

1. **同一组引脚只能有一个 PIO 状态机。** RPFM 原文会在总线 SM 之外再启动一个 AY8910 SM，
   同一个程序抢同一组 GPIO0–10，A0 被盖成 0，整个芯片像死了一样。已删除。
2. **`out pins, N` 配 autopull 时阈值必须等于 N。** 否则和显式的 `pull block` 打架，
   每两个推送的字丢一个。现在 `autopull=false`。
3. **`pio_sm_put_blocking` 打向未使能的 SM 会永久阻塞**，卡死在 `main()`，
   USB 从不枚举 → BOOTSEL 发不进去。WS2812 输出前有 `s_ws_ready` 闸门。
4. **播放循环所在的那一核必须定期跑 `tud_task()`**，否则 USB 协议栈停摆。
   现在播放搬到了 Core 1，Core 0 专职跑 `tud_task()`，这个约束自然满足。
5. **PHI2 用 `set pins` 不用 sideset。** 抄 USBSID-Pico 的 `clock.pio`。
6. **单核跑播放会拖慢。** 4500 写/秒 × 140 µs = 单核超过 60%，密集帧 100%+，
   必然饿死 `tud_task()`。分核之后才实时——这是最后才找对的一条。
7. **队列满了是静默丢事件。** `sid_q_push()` 返回 false 但没人看，听起来就是
   "拖慢 + 掉音"。水位线必须当反压用。
8. **`wait` 不是"等边沿"。** 写成 `wait 1 pin` → `wait 0 pin` 时，若 SM 到达
   时 PHI2 已经高，第一句直接穿过，第二句也几乎立刻穿，两个字之间只剩几十纳秒。
   必须 `wait 0` → `out` → `wait 1`（USBSID 的顺序），才能保证每字至少一个周期。
   这一条把 digi 鼓从噪音救回来了。
9. **`/CS` 窗口不能跟着节拍一起缩。** 节拍变快是对的（1 周期/字），但数据相
   必须保持 N 个周期（默认 12），否则密集的 `$D418` 写会有一批锁存失败。
   两件事必须分开调。
   **v1.3 更正**：这条的因果关系当时判断错了。修完时间轴之后 hold=1 和 hold=12
   听不出区别，说明当年"digi 变噪音"不是窗口太短，而是队列见底后 deadline 已
   过期、整批按总线速度灌；长窗口只是让两种速度都变慢，把问题掩盖了。
   见下面第 13 条。
10. **没有预填就开始播 = 开头赶拍子。** RPFM 的 Phase 1 先填 1/4 buffer 再发
    START，Phase 2 才边推边播。不做这一步，头几百个事件按 USB 到达速度执行。
11. **`CMD_SID_START` 必须重开时间轴，否则只有第一首是对的。** 固件的 deadline
    是绝对时间；第二首预填的事件在"上一首的 deadline"之后全是过期事件，于是
    整段预填按总线速度灌出去。用 `build/pairprobe.exe` 量过：同一首开头 999 ms
    的音乐，第一首用 1101 ms 播完，接着播第二首只用了 439 ms —— 这就是"只有
    `turboutrun_s01` 这种单曲很完美、`sidvgm` 全目录开头赶拍子"的全部原因。
12. **换曲要用 `CMD_SID_STOP (0x35)`，不能用 `CMD_RESET`。** RESET 是 100 ms 的
    IC# 脉冲，每首之间来一次会卡；STOP 只关闸门 + 丢队列 + 重锚时钟。
    主机的 `sched_reset()` 在预填之前发它，并补一遍清寄存器（播放列表原本发的
    那次清寄存器会被 STOP 一起丢掉）。
13. **队列空的时候不能让时钟继续跑。** 一首曲子里可以静音几秒再突然来一段
    密集 `$D418`（Giana RSID 第一秒 79 次写，之后三秒几乎不写，然后每秒 7247
    次）。队列空着时 deadline 追不上墙钟，等那批事件到了全都"过期"，板子就按
    总线速度（15 条/285 µs）灌，而不是 137 µs 一条 —— 听感就是鼓声退化成噪音。
    所以 `sid_q_pop()` 失败且墙钟已超过 deadline 20 ms 时，把 deadline 重锚到
    "现在"。间距（音符本身）完全不变，只是原点移动，而那段是静音。
    **这一条和第 11、12 条是同一个病的三个入口**，修完之后 PSID 抖动一起消失。
14. **`.sidvgm` 的 1 tick = 22.676 µs 不是 SID 的时间下限。** 本格式借 VGM 的
    容器，时间基写死 44100 Hz，所以录出来的时间戳只能是 1/44100 s 的整数倍。
    libsidplayfp 本身报的是 PHI1 周期，实测真实间隔可以细到 4 个周期
    （4.06 µs：Edge of Disgrace、Arkanoid）和 6 个周期（6.09 µs：Golden Axe、
    Turbo Outrun），RoboCop 3 是 9 个周期（9.135 µs）。
    所以别拿 22.676 µs 当"硬件能支持的最快写入"去推断，那只是容器的分辨率。
    要量真实间隔用 `build/realprobe.exe`（直接读引擎原始流）。
15. **`.sid` 不要经过"先录整段再回放"。** v1.3 之前 `--seconds` 会调
    `sid_lsfp_extract()` 把整曲录进内存再 replay，等于把 PHI1 周期级的
    时间戳走一遍 44100 Hz 量化。现在 `.sid` 无论有没有 `--seconds` 都走
    `play_live_lsfp()`，`--seconds` 在实时循环里生效，精度是引擎的原始精度，
    第一声也不用等整段录完。
16. **`.sid` 的 t=0 必须是第一条寄存器写入，不是 init 之后的第一个 play 突发。**
    旧规则（"第一个超过半帧的空档 = init 结束"）把那段空档压到 t=0，可它并不
    静音：init 已经打开了振荡器的门、跑起了包络、设好了音量，参考播放器在那
    段时间里是**出声**的。所以压缩它等于把整首曲提前。用 `build/replaywav.exe`
    把我们的事件流灌进同一个 reSIDfp，再和 `build/lsfpref.exe` 的参考音频做
    互相关，量的就是纯时间轴误差：

    | 曲目 | init 末尾空档 | 旧规则偏移 | 新规则偏移 | 旧/新相关 |
    |---|---|---|---|---|
    | Great Giana Sisters | 17.07 ms | +17.14 ms | +0.09 ms | 0.858 → 0.992 |
    | Commando | 14.32 ms | +14.69 ms | +0.14 ms | 0.920 → 0.961 |
    | Guns'n'Ghosts | 52.65 ms | +54.74 ms | +0.09 ms | 0.812 → 0.946 |
    | Galencia | 14.83 ms | +14.97 ms | +0.14 ms | 0.729 → 0.730 |

    偏移量和空档长度一一对应，这就是"Giana RSID 第一个音符轻微抢拍"的全部
    原因。只有**第一条写入之前**的静音被丢掉，那一段是真的没声音（芯片还没被
    写过）。注意 `.sidvgm` 是旧规则录的，所以同样的曲目用 `.sidvgm` 播和用
    `.sid` 播会差这一段；重录一遍就一致了。
17. **`Q` 退出要"丢弃 + 清寄存器 + 真复位"，不能只清寄存器。** 清寄存器本身
    也是一串事件，排在几秒的积压后面，要等积压播完才生效——所以旧版按 `Q` 之后
    声音还会响一秒多，而按 `n` 换曲立刻停（换曲走 `sched_reset()`，里面发的是
    `CMD_SID_STOP`）。
    v1.5 的 `hw_mute()` 是 STOP → 清寄存器 → START：STOP 丢掉积压并关闸门，
    清寄存器全是 `dt==0`，START 的重锚规则让它立刻执行完。
    **但 v1.5 上机仍然有"退出后音符残留"** —— 原因不在静音序列，而在固件的
    竞态：`CMD_SID_START` 当时由 Core 0 直接置 `s_sid_running = true`，而
    `CMD_SID_STOP` 只是待处理标志，Core 1 稍后执行时又把闸门关掉，**清寄存器
    那 25 条事件被一起截断**，芯片保留旧音量/门状态。v1.6 把 START 也改成请求
    （三个控制在 Core 1 按 reset → stop → start 处理），并且退出时走
    `hw_shutdown()`：STOP → `CMD_RESET`（IC# 100 ms 脉冲 + 清全部 25 个寄存器）
    → 等队列真正归零再关句柄。

## 双核与流控

RPFM 高性能的三个部件在这里都用上了，结构照 `src/rpfm/main.c`：

| 部件 | RPFM | 这里 |
|---|---|---|
| 环形缓冲 | `cmd_buf_t`（64 KB，VGM 字节） | `sid_ev_t` 队列（8192 条 = 32 KB） |
| 水位线 | `STATUS_BUF_HIGH`（>75% 填满） | 同一个位，用在 `get_report_cb` |
| 双核 | Core 0 = USB，Core 1 = VGM 播放 | Core 0 = USB + 灯，Core 1 = SID 总线 |

**为什么必须双核**：`write_reg_sid()` 一次 7 步 × 20 µs = **140 µs**，
Turbo Outrun 是 733634 写 / 162.6 s ≈ **4500 写/秒**，也就是单核 63%，
密集帧远超 100%。放在 Core 0 上必然饿死 `tud_task()` —— 这就是"拖慢"的
来源。Core 1 本来空闲，把播放循环搬过去之后 Core 0 只剩 USB，和 RPFM
保 FM 播放流畅的做法完全一样。

**水位线是反压，不只是标志位。** 阈值 `Q_HIGH 4096` / `Q_LOW 2048`，
就是 RPFM 的"buffer > 50% 就等，排空到 25% 再继续"。没有这一层的话队列满了
`sid_q_push()` 会直接返回 false，事件**静默丢失**——听起来就是"拖慢 + 掉音"。

**预填 + START 闸门，照 RPFM 的 Phase 1 / Phase 2**
（`RPFM_Player/src/ay8910_window.cpp`）：

```
Phase 1: 推满 bufTargetBytes/4，此时设备还不消费
         然后发 CMD_VGM_START
Phase 2: 继续推，buffer > 50% 就等
```

这里对应的是 `CMD_SID_START (0x34)`：固件有 `s_sid_running` 闸门，
没收到 START 前 Core 1 一个事件都不消费；主机先预填，再发 START，
固件在这条命令里把时间轴原点重锚到"现在"。

预填的判据是**音乐时间 + 事件数两个都要满足**（`prefill_more()`：
≥800 ms 且 ≥1500 条，上限 6000 条 / 6 s）。只用事件数不够：Giana RSID
第一秒只写 79 次，1500 条要到 4 秒以后，那时它的 digi 段正好开始，队列
只剩 39 条——`build/liveprobe.exe` 实测。队列中途见底 = 后面那段鼓按总线
速度播。两个都满足时，4 秒的 6502 模拟只花约 0.25 秒主机时间，而且板子的
闸门还关着，听众不会等。

**没有这个预填，第一个 audio 块就是"按 USB 到达速度执行"**——听感就是开头
一两秒赶拍子。这是 RPFM 早就解决的问题。

单写者约定照 RPFM 的 `ring_buf.h`：head 只在 Core 0 写，tail 只在 Core 1 写，
所以不需要锁。`CMD_RESET` / `CMD_SID_STOP` / **`CMD_SID_START`** 也因此只置一个
请求位（外加一个队列截断位置），由 Core 1 自己清队列。

**`CMD_SID_START` 必须也是请求，不能由 Core 0 直接置 `s_sid_running`。**
v1.5 之前它是直接生效的，于是有一个竞态：`CMD_SID_STOP` 只是一个待处理的标志，
如果 START 先跑，Core 1 随后进 stop 分支把 `s_sid_running` 又置回 false ——
闸门刚开就被关掉，主机在 STOP 之后推的那 25 条清寄存器事件全部搁在队列里，
芯片留着上一首的音量和门状态，**按 `Q` 退出后音符一直余音**。现在三个控制转换
都在 Core 1 同一轮里按 reset → stop → start 的顺序处理，和分机的发送顺序一致。

## 时序参数

**总线是 PHI2 时钟驱动的，没有主机延时。** 抄 USBSID-Pico 的
`src/pio/bus_control.pio`。

```asm
.wrap_target
    pull block
    wait 0 pin 0     ; 先确认在时钟低位（若为高就阻塞）
    out pins, 11     ; 在低电平期间换总线
    wait 1 pin 0     ; 真的等上升沿
.wrap
```

`wait` 不是"等边沿"，是"电平符合就通过"。写成 `wait 1` → `wait 0` 会让两个字
之间只剩几十纳秒，`/CS` 窗口不够锁存——这就是 digi 鼓退化成噪音的根因。
先等低、再等高，才能保证每个字至少占一个完整 PHI2 周期。

**`/CS` 窗口 = `SID_HOLD` 个 PHI2 周期**，默认 **12**（PAL 12.2 µs）。
做法是把数据相那个字连推 N 次，PIO 每周期才换一次总线，所以低电平时长正好
是 N 个时钟周期——等价于 USBSID 的 `delay_timer.pio` 周期计数器。
`CMD_SID_STEP (0x33)` 可改，范围 1..32。

一次寄存器写 = 3 个地址字 + 12 个数据字 + 2 + 1 个 idle ≈ **18 µs**，
原来 `busy_wait_us_32(20)` 的版本是 140 µs。digi 鼓（4500 写/秒）已上机确认正常。
