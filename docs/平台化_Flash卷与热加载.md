# 平台化：Flash 卷 + 复合 USB 设备 + 热加载

> 2026-11-29。把现在的"单固件 demo"改成"空旷内核 + 可换 APP"的架构决策。
> 相关：[板载资源_RP2350A.md](板载资源_RP2350A.md)、[外设扩展_SD_屏_触摸.md](外设扩展_SD_屏_触摸.md)、
> [踩坑记录_RP2350移植.md](踩坑记录_RP2350移植.md)

## 0. 结论先写

1. **板载 16 MB QSPI flash 变成一个 USB U 盘**，插上电脑就是一个复合设备：
   HID 发指令，MSC 大容量存储直接拖文件。不按 BOOTSEL，不重新枚举，不重启系统。
2. **主固件只占前 512 KB，剩下 15.5 MB 全部是一个 FAT16 卷**。APP、PIO 程序、
   日志、曲子都是这个卷里的普通文件，在资源管理器里直接看、直接改。
3. **主系统是一个空旷平台，只负责加载 APP。** 不预设 API，不预设
   ABI，不预设"业务要调用哪些内核函数"——现在还不知道要实现什么功能，
   提前定契约必然返工。
4. **APP 是几 KB 量级，PIO 程序是 4–8 字节。** 这是实测数，不是估计
   （见第 2 节）。所以"换业务"就是覆盖一个几 KB 的文件，不是刷 4 MB。
5. **不引入 RTOS。** 理由见第 7 节——不是因为 RTOS 不好，是因为这一阶段
   它带来的每一样东西（文件系统、USB、驱动）我们都已经有现成的，
   而它会拿走唯一不能丢的东西（Core 1 的时序精度）。

## 1. 现在的固件到底有多大（实测）

```
$ arm-none-eabi-size build/rpfm_sid_player.elf
   text    data     bss      dec
  32356       0  104124   136480
```

`text` 是**整个固件**——TinyUSB 全套（CDC + HID + 设备栈）、PHI2 时序发生器、
11 位总线驱动、SCC 模拟器、WS2812 驱动、全部命令处理，一共 32 KB。

`bss` 的 104 KB 几乎全是缓冲区，不是代码：

| 符号 | 大小 | 用途 |
|---|---|---|
| `s_cmd` | 65,544 B | HID 下行命令缓冲 |
| `s_sid_q` | 32,768 B | Core 0 → Core 1 的 SID 事件队列 |
| `core1_stack` | 2,048 B | Core 1 栈 |

再拆到函数级：

| 单元 | 体积 |
|---|---|
| `core1_sid_main()` — Core 1 全部播放逻辑 | **1,416 B** |
| `main()` — Core 0 主循环 + 全部命令分发 | **2,744 B** |
| `phi2.pio` 编译出的指令 | **4 B** |
| `pio_cs.pio` | **4 B** |
| `spfm_bus.pio` | **8 B** |
| `ws2812.pio` | **8 B** |

**一个 PIO 程序是 4 到 8 个字节。** 一个业务 APP 就是几 KB。所以
"每次新增或更换业务"传过去的东西，按 KB 算，不按 MB 算。任何以 MB
为单位的分区方案都是错的（我第一版就按 4 MB 一个槽划，已废弃）。

## 2. Flash 分区

只有两段，没有第三段：

| 偏移 | 大小 | 内容 | 谁能写 |
|---|---|---|---|
| `0x000000` | 512 KB | 主固件（现在 32 KB，16 倍余量） | 烧录脚本，很少动 |
| `0x080000` | 15.5 MB | **单个 FAT16 卷** | 电脑通过 MSC 读写 |

### 为什么不需要 A/B 双槽和 bootloader

RP2350 的 BOOTSEL 模式在 **ROM 里**。flash 里的内容再怎么坏，按住 BOOTSEL
插上 USB 就还能刷。所以主固件损坏永远可救，不需要第二个程序去救它。
这省掉了 64 KB 的常驻 bootloader、CRC 校验逻辑、槽位切换状态机。

**唯一的例外**：如果你在固件里把 USB 或者 BOOTSEL 的入口弄坏到
`reset_usb_boot()` 都进不去，那就真的要拆板子。所以 `CMD_BOOTSEL`
那条路径（`src/main.c` 里的 `reset_usb_boot(0, 0)`）**永远不要改**。

### 为什么只有一个卷，没有分区表

卷头本身就是分区表。要改布局只改一个宏：

```c
#define APP_FS_OFFSET  (512u * 1024u)              /* 0x080000 */
#define APP_FS_SIZE    (16u * 1024u * 1024u - APP_FS_OFFSET)  /* 15.5 MB */
```

### 簇大小必须是 2 KB，不能是 4 KB

15.5 MB / 4 KB = 3968 个簇，**低于 FAT16 的下限 4085 簇**，FatFS 会把它
格式化成 FAT12。FAT12 的簇上限正好是 4084，卡在边界上，不同实现对
最大簇号的处理不一致，容易出现"最后一个簇读不到"这类问题。

15.5 MB / 2 KB = **7936 个簇**，是合法的 FAT16。而且 2 KB 簇对"很多
几 KB 的小文件"本来就比 4 KB 更省空间。

### 卷里长什么样

就是普通目录，资源管理器里直接看：

```
/APPS/PLAYER.ELF          8 KB    ← 一个业务 APP
/APPS/TEST.ELF            3 KB    ← 换一个
/APPS/LVGL_UI.ELF        40 KB    ← 将来加屏
/PIO/SPFM_BUS.PIO         8 B     ← 一个 PIO 程序 8 个字节
/PIO/PHI2.PIO             4 B
/LOG/BOOT.LOG            32 KB    ← 环形日志
/SID/GIANA.SIDVGM       900 KB    ← 连曲子也能放进去
```

15.5 MB 放得下 1500 个以上的 APP，或者 400 首曲子，或者任意组合。

## 3. USB 复合设备

### 改之前的现状

`src/usb_descriptors.c` 原来是 CDC(2 接口) + HID(1 接口)：

```c
enum { ITF_NUM_CDC, ITF_NUM_CDC_DATA, ITF_NUM_HID, ITF_NUM_TOTAL };
#define EPNUM_CDC_NOTIF 0x81   /* IN  */
#define EPNUM_CDC_OUT   0x02   /* OUT */
#define EPNUM_CDC_IN    0x82   /* IN  */
#define EPNUM_HID       0x83   /* IN  */
```

### 实际做的改动（已完成）

MSC 加一对 bulk 端点（`0x04` / `0x84`），RP2350 的端点数量够，不用删 CDC。
**注意 `CFG_TUD_MSC_EP_BUFSIZE` 是 64 不是 512**——full-speed 的 bulk
端点最大就是 64 字节，写 512 会枚举失败。

1. `src/tusb_config.h`：`CFG_TUD_MSC` 从 `0` 改成 `1`，且**只在
   `RPFM_WITH_MSC` 定义时**打开——`led_test` 和 `flashprobe` 共用同一个
   `usb_descriptors.c` 和这个头，它们没有实现 `tud_msc_*` 回调，
   一开就链接失败。
2. `src/usb_descriptors.c`：加 `TUD_MSC_DESCRIPTOR`，接口计数 `ITF_NUM_TOTAL`
   根据 `CFG_TUD_MSC` 条件编译。
3. 实现五个回调（比原计划多一个）：`tud_msc_inquiry_cb`、
   `tud_msc_capacity_cb`、`tud_msc_test_unit_ready_cb`、
   `tud_msc_read10_cb`、`tud_msc_write10_cb`、`tud_msc_start_stop_cb`，
   外加**必须自己实现的 `tud_msc_scsi_cb`**——TinyUSB 没有给它弱默认定义，
   不写就链接失败。
4. `PICO_FLASH_SIZE_BYTES=16777216` 加在 `rpfm_sid_player` 目标上。
   **不加，`flash_range_erase()` 里的 `hard_assert` 会拦下一切超过 4 MB
   的地址**，症状像"芯片坏了"。

代码在 `src/msc_flash.c`（约 240 行），分区常量在 `src/msc_flash.h`。

### 文件系统是谁在读

这是一个**逻辑**问题，不是技术问题：电脑通过 MSC 写扇区，设备自己又要用
FatFS 读文件，两个写者动同一块 flash 会互相破坏。

解法用 TinyUSB 的 `load_eject` 参数，这是标准做法（Pico 官方 `usb_msc`
示例、Adafruit 的 UF2-MSC 都是这么做的）：

- 电脑挂载 → 设备侧把这个卷设为**只读**，自己不碰。
- 电脑弹出 → 设备重新 mount 一次，开始读。
- **设备永远不写这个卷**，只读。日志写在另一个地方（见下）。

于是同一时刻永远只有一个写者，不存在竞态。

### 日志怎么做到"电脑随时能看"

日志如果也走 FAT，每写一行就要擦 4 KB 扇区再回写目录项——**一场演出能
把 flash 擦穿**。做法是：

1. 启动时 `f_open("/LOG/BOOT.LOG", FA_WRITE|FA_OPEN_ALWAYS)`，然后
   `f_lseek()` 预分配整个文件（32 KB），让 FatFS 一次把簇链建好。
2. 之后**只做原地覆盖**：`f_lseek(写指针)` → `f_write("\n")` +
   `f_lseek(写指针 + 1)`，在已分配的空间里绕圈。扇区擦除次数等于
   文件长度，不随写入行数增长。
3. 写到末尾就绕回开头，文件头里放一个魔数标记环形的当前位置。

这样文件系统元数据永远不改，电脑随时打开都能看到最新的内容。

## 4. 热加载

### 命令流

```
电脑：把 /APPS/PLAYER.ELF 拖进 U 盘，弹出卷
电脑：HID 发一帧 CMD_APP_RELOAD
设备：f_open + 校验
      → 停 Core 0 的业务
      → 按 PT_LOAD 把段拷到 SRAM 固定地址，清 .bss
      → __DSB() / __ISB()，跳转
```

全程 **USB 不重新枚举，HID 不断，Core 1 的 SID 总线一行代码不动**。

### 为什么不需要重定位

Cortex-M33 的 `BL` 指令跨度是 ±16 MB。RP2350 的 520 KB SRAM 全在
`0x20000000` 一段里，整个都在这 16 MB 之内。所以：

- APP 固定链接到一个约定的 SRAM 地址（比如 `0x20040000`），
- 加载器不需要重定位表、不需要 PLT/GOT、不需要符号解析，
- 就是"逐个 PT_LOAD 段 memcpy 到 `p_paddr`、`memset` 清 `.bss`、跳 entry"
  ——**大约 150 行 C**。

这也是为什么不抄 Zephyr LLEXT 的装载器（它 29 KB，围绕 `k_heap` 写的，
剥不出来）而抄 NuttX 的 `libelf_loadfile()`（约 200 行纯 C，不依赖任何
OS 概念）。详见 `refs/REFS.md`。

### PIO 程序怎么热加载

比 APP 简单得多——PIO 的指令内存只有 32 条指令，一个程序 4–8 个字节。
但有三个硬约束：

1. **`pio_add_program()` 没有配对的 free。** 必须调 `pio_remove_program()`
   才能重新装，或者直接用 `pio_sm_set_instr()` 逐条覆盖。
2. **JMP 指令的地址是相对程序起点的。** 所以裸二进制要么附带"程序装到
   第几条指令"的元数据，要么**固定装到 offset 0**（最简单，现在就是这么做的）。
3. **只能在总线空闲时换。** 播放中换 PIO 程序会让 PHI2 停一拍。

**PIO 程序存在 PIO 自己的指令内存里，不在 flash 里。** 所以一旦装好，
后面无论怎么擦写 flash（XIP 停摆），已经装好的 PIO 程序都照常输出 PHI2。
这是这个架构占的便宜。

## 5. 唯一真正的麻烦：XIP 停摆

往 flash 写数据时 XIP 必须关掉，此时**所有在 flash 里的代码都不能执行**。

SDK 有现成的 `flash_safe_execute()`（`pico_flash/flash.c:75`），它会：

- 关中断（因为 ISR 向量在 flash 里，擦写期间取指会崩）；
- 用 `multicore_lockout` 把 Core 1 停住——**前提是 Core 1 已经调过
  `multicore_lockout_victim_init()`**，否则停不住，Core 1 会在 XIP 停摆
  期间取指然后崩。
- 把擦写函数的代码拷到 SRAM 里跑（`.time_critical` 段）。

### 量化

4 KB 扇区擦除 5–10 ms 量级。写满 15.5 MB 要擦 7936 次（2 KB 簇），
**累计几十秒**。这期间 Core 1 被暂停，SID 总线停摆。

SID 是真芯片，它会保持最后写入的状态继续发声，所以不会炸音；但曲子会因为
收不到新的寄存器写而**卡顿**。

### 三条路，推荐第二条

1. 把 Core 1 全部热路径搬进 RAM（`.time_critical`），锁定期缩到 1 ms 以内。
   能减轻，但累加起来仍然能听出来。
2. **上传前发 `CMD_SID_STOP` 静音，传完 `CMD_SID_START` 从新位置继续。**
   干净，而且不重启系统、不重连 USB——正好是"不轻易重启"的要求。
3. 只在两首曲子之间传文件。最保守。

### 写入对齐的坑

电脑发来的 `WRITE(10)` 是 512 字节任意对齐，而 flash 编程页是 256 字节。
所以必须先读-改-写。而且**必须缓存"这个扇区已经擦过"**，否则每写
512 字节就擦一次，速度会掉到不可用。

## 6. 主系统有多空旷

迁移完成之后，主固件里剩下的东西**只有这些**：

| 职责 | 现在的代码 | 归属 |
|---|---|---|
| Core 1 播放循环（deadline 自旋 + 写寄存器） | `core1_sid_main()` 1,416 B | 内核，永不换 |
| PIO 总线 / PHI2 / CS | 24 字节的 PIO 指令 + 初始化 | 内核，永不换 |
| USB 设备栈 | TinyUSB | 内核 |
| MSC 回调 | 新增约 200 行 | 内核 |
| FatFS（只读卷 + 环形日志） | `ff.c` 现成 | 内核 |
| ELF 加载器 | 新增约 150 行 | 内核 |
| HID 命令分发 | `main()` 里的 `switch` | 内核（但要极简） |
| 播放列表、选曲、按键、UI、屏 | **全部搬进 APP** | APP，可换 |

也就是说，内核最终就是"USB + flash + 文件 + 加载器 + SID 时序"这五件事，
估计 3 万行里 2.9 万行是 SDK 和 FatFS 现成的，自己写的不到 1000 行。

## 7. 为什么不引入 RTOS（这一阶段的结论）

不是因为 RTOS 不好。是因为把清单摊开之后，RTOS 在这一阶段**给不了新东西**，
却要拿走唯一不能丢的东西。

| 需要的东西 | 裸机 + SDK 现有件 | NuttX |
|---|---|---|
| MSC 大容量存储 | TinyUSB MSC，改一个宏 | `USBMSC` 现成 |
| FAT 文件系统 | FatFS R0.14 已在 SDK 里 | `fs/fat` 现成 |
| **HID 设备类** | **已有，整套上位机工具在跑** | **没有**。`drivers/usbdev/` 只有 CDC/ECM/NCM/MSC/DFU/MTP，HID 只在 `usbhost/` 里。要自己写约 400 行，**现有上位机全部要改** |
| ELF 加载 | 自己写约 150 行 | `binfmt` + `libc/elf` 现成 |
| PIO 精确时序 | 现在这套已验证 **+43 µs** | 要重做一遍，`rp23xx_pio.c` 未必能到这种精度 |
| SD 卡 / ILI9341 / LVGL | 要自己写 | 全是现成 |
| 达到当前功能所需时间 | 3–5 天 | 2–4 周，且时序有风险 |

**分水岭是"要不要接屏和 SD"。** 一旦要接 ILI9341、要跑 LVGL、要接
SPI SD 卡，NuttX 的现成驱动会明显省钱。但即使到那一天，答案也是
**把 Core 0 换到 NuttX，Core 1 永远裸机**——两核是两个独立程序，
Core 1 一行都不移植。

而且有一个关键事实：**MSC + FAT + ELF 加载这一层，无论走哪条路都是同一份
代码，不返工。** 它只依赖 `tud_msc_*` 回调和 `PT_LOAD` 拷贝，跟有没有
调度器完全无关。所以先做这一层不会白做。

## 8. 不预设 API

**这是本文最重要的一条纪律。**

现在不知道将来要实现哪些业务（可能是播放列表、可能是屏上 UI、可能是
多芯片切换、可能是网络），所以：

- **不定义 `kernel_api_t`**，不定义函数表，不定义版本协商。
- 第一版的"APP"就是"一个固定链接到某个 SRAM 地址、导出一个 `app_main()`
  的 ELF"，**能跑起来、能被换掉**就达成目标。
- 等真正写了第二个 APP、发现两个 APP 都要调同一段内核代码的时候，
  再从实际需要里**提炼**出 API 表——那时它是对的，因为它是从两个
  真实用例里长出来的，不是我凭空设计的。
- 提前定 API 的后果是：每加一个功能都要改 API 表、改版本号、重新编译
  所有 APP。在还不知道要做什么的时候，这是纯粹的拖累。

同理，也**不预设 APP 之间怎么通信**、**不预设资源所有权**、**不预设
APP 崩溃怎么恢复**。第一版只解决"能传、能换、断电不丢"这三件事。

## 9. 落地顺序

每一步都能单独上机验证，也都能单独回退。

1. ~~**`CFG_TUD_MSC=1` + 回调 + 扇区擦除缓存。** 目标：电脑上出现一个
   15.5 MB 的空盘，能正常读写。这一步不碰任何播放逻辑。~~ ✅ **已完成**（§11）
2. **FatFS 只读挂载 + 环形日志。**
   目标：电脑上能看到 `/LOG/BOOT.LOG` 并且内容随播放更新。
   *现在设备侧还没有 FatFS，卷完全由电脑管理；目录和文件是电脑建的。*
3. **ELF 加载器 + `CMD_APP_RELOAD`。**
   先传一个只做 `for(;;) __wfi();` 的 200 字节 APP，验证跳转。
4. **把播放列表搬进 APP。**
   内核的 `main()` 里那个 `switch` 开始变瘦。
5. **PIO 热加载。** 最后做，因为它最简单也最少用到。
6. **视情况决定 Core 0 要不要换 NuttX。** 触发条件是"真的要接屏和 SD"。

## 10. 板载 flash 实测结果（2026-11-29，已确认）

用 `rp2350/src/flashprobe.c`（独立固件，不播放）+ `build/flashprobe.exe` 实测：

```
JEDEC ID   : 68 40 18   →  Boya (博雅) BY25Q128AS
capacity   : code 0x18 = 2^24 = 16,777,216 bit = 16 MB
SFDP       : 无响应
Unique ID  : 5003140210A1890C
写测试 0xF00000 : 擦后读 0xFF 通过，编程后读回一致
回绕检测   : 0x300000 / 0x700000 / 0xB00000 均读不到魔数
```

**结论：芯片能用，真实容量 16 MB，3 字节地址模式正好够（16 MB 就是 24 位上限）。**

### 探测方法为什么可信

不依赖芯片自报。在 `0xF00000` 写一个魔数，然后去各个可能容量对应的回绕落点
（`0xF00000 & (容量-1)`）各读一遍：

| 若芯片实际是 | 0xF00000 回绕到 | 会读到魔数吗 |
|---|---|---|
| 1 MB | `0x000000` ← **固件区，绝对不能测** | —— |
| 2 MB | `0x100000` | 会 |
| 4 MB | `0x300000` | 会 |
| 8 MB | `0x700000` | 会 |
| 12 MB | `0xB00000` | 会 |
| **16 MB** | `0xF00000`（自己） | **不会** ← 实测 |

三处都读不到，所以 `0xF00000` 是独立地址，芯片确实是 16 MB。写测试的安全门是
`JEDEC capacity code >= 0x15`（即 ≥ 2 MB），因为 1 MB 芯片上 `0xF00000` 会回绕
到 `0x000000`，正好砸在固件头上。

### 两条必须写进代码的推论

1. **不能依赖 SFDP。** 这颗博雅片子不支持 SFDP，任何"向芯片要参数自动识别"的
   逻辑都会拿到全 `0xFF`。容量靠 JEDEC ID 的容量指数（0x18）+ 编译期常量。
2. **`PICO_FLASH_SIZE_BYTES` 必须改成 16 MB。** `flash_range_erase()` 里有
   `hard_assert(flash_offs + count <= PICO_FLASH_SIZE_BYTES)`，保持 pico2 默认的
   4 MB 时，写 `0xF00000` 会触发 assert 直接重启，症状看起来像"芯片坏了"，
   实际是软件拦下来的。

## 11. 第一步已落地并实测（2026-11-29）

`CFG_TUD_MSC=1` + 四个回调 + 扇区缓存的通道已经跑通，**电脑上真的出现了一个
15.5 MB 的盘**。实测数据：

```
Get-Disk 3:  Denjhang SID Flash App FS   16,252,928 B   USB
Get-Partition: PartitionNumber 1, DriveLetter G, 15.5 MB, FAT16
```

| 项目 | 结果 |
|---|---|
| 枚举 | 正常，复合设备识别为 `Denjhang SID Flash App FS`，厂商串来自 `tud_msc_inquiry_cb` |
| 格式化 | `Format-Volume` 成功，**必须显式指定 `-AllocationUnitSize 2048`** |
| 写 1 MB | 4,455 ms → **235 KB/s** |
| 读 1 MB | 409 ms → **2,564 KB/s** |
| 断电持久化 | BOOTSEL 完整重启后文件和目录结构全在，`PLAYER.ELF` md5 一致 |
| 播放中写盘 | 34 KB 在 609 ms 内写完，**播放没有中断，USB 没有重新枚举** |
| SID 通路 | `hidbench` 5,830 frames/s（未受影响）；`A_Pig_Quest.sid` 正常出声 |

### 一个必须显式指定的东西

用默认参数格式化会得到 **FAT12**，因为 Windows 按 4 KB 簇算只有 3960 个簇，
低于 FAT16 的 4085 下限：

```
默认 4 KB 簇:  3,960 clusters -> FAT12   ← Windows 自己选的结果
指定 2 KB 簇:  7,912 clusters -> FAT16   ← 正确
```

FAT12 能读写，但簇数正好卡在 FAT12 上限 4084 附近，不同实现对最大簇号的
处理不一致。所以格式化时**必须**：

```powershell
Format-Volume -DriveLetter G -FileSystem FAT -AllocationUnitSize 2048 -NewFileSystemLabel SIDFLASH -Confirm:$false
```

`rp2350/scripts/fatcheck.ps1` 直接读 BPB 把实际 FAT 类型和簇数打出来，
不靠 `Get-Volume` 那个笼统的 "FAT" 字样。

### 写比读慢一个数量级的真实原因

235 KB/s 不是 USB 慢（full-speed 上限 1.2 MB/s），也不是 USB 没吃满
（`hidbench` 证明 5,830 帧/s）。是 flash 的物理代价：每个 4 KB 扇区要
擦一次（5–10 ms），所以 1 MB / 4 KB = 256 次擦除，光擦除就 1.3–2.6 s。
读路径不需要擦，直接从 XIP 窗口 memcpy，所以快一个数量级。

这个速度对"传一个几 KB 的 APP"完全够用——**一个 8 KB 的 APP 是 35 ms**。
只有一次灌很多曲子的时候才会感觉到。

### 实现上三个关键点

1. **`multicore_lockout_victim_init()` 必须在 Core 1 的第一行。** 少了它
   `flash_safe_execute()` 会返回 `PICO_ERROR_NOT_PERMITTED`，落盘会静默
   永不发生——数据留在 RAM 里，重启就没了，而且没有任何报错。
2. **不能每条 WRITE10 都落盘。** 电脑写一个文件会命中同一个扇区很多次，
   每次都擦等于"写 512 字节擦 4 KB"。改成主循环里按 100 ms 合并
   （`msc_flash_service()`），换扇区时才真正擦写。
3. **`tud_msc_scsi_cb` 必须自己实现。** TinyUSB 没有给它弱默认定义，
   不写就链接失败。

## 12. 待确认

- [x] ~~板子实际 flash 是不是 16 MB~~ → **是，16 MB，Boya BY25Q128AS**（§10）
- [x] ~~MSC 通道能不能通~~ → **通，235 KB/s 写 / 2.5 MB/s 读，断电不丢**（§11）
- [ ] `PICO_FLASH_SIZE_BYTES=16777216` 已经加在 `rpfm_sid_player` 目标上，
      但 `led_test` 和 `flashprobe` 没加（它们不需要写高地址）。
      以后新增任何要写 flash 尾部的目标都要记得加。
- [ ] 16 MB 芯片一次完整擦除（64 KB block erase）的实测毫秒数。
      现在的 5–10 ms 是按 4 KB 扇区推的，没实测。
- [ ] 电脑弹出卷之后，Windows 多久会重新认盘（决定上传 APP 的交互节奏）。
- [ ] 环形日志到底放 FAT 卷里还是单独一个裸扇区区。
      现在文档按"放卷里、预分配、原地覆盖"写，好处是电脑直接能看。
