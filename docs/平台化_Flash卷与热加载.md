# 平台化：Flash 卷 + 复合 USB 设备 + 热加载

> 2026-11-29。把现在的"单固件 demo"改成"空旷内核 + 可换 APP"的架构决策。
> 相关：[板载资源_RP2350A.md](板载资源_RP2350A.md)、[外设扩展_SD_屏_触摸.md](外设扩展_SD_屏_触摸.md)、
> [踩坑记录_RP2350移植.md](踩坑记录_RP2350移植.md)

## 0. 结论先写

1. **板载 16 MB QSPI flash 变成一个可由电脑管理的文件卷**，插上就是复合设备：
   HID 发指令、走 HID 传文件。不按 BOOTSEL，不重新枚举，不重启系统。
   *原计划的 MSC 方案已废弃*：文件系统是 littlefs，Windows 读不了，伪造 FAT
   视图要吃 SRAM 还要处理一致性，不如把文件通道做在 HID 上（§11.2）。
2. **主固件只占前 512 KB，剩下 15.5 MB 全部是一个 littlefs 卷**。APP、PIO 程序、
   日志、曲子都是这个卷里的普通文件，用 `build/rpfm_fs.exe` 管。
3. **主系统是一个空旷平台，只负责加载 APP。** 不预设 API，不预设
   ABI，不预设"业务要调用哪些内核函数"——现在还不知道要实现什么功能，
   提前定契约必然返工。
4. **APP 是几 KB 量级，PIO 程序是 4–8 字节。** 这是实测数，不是估计
   （见第 2 节）。所以"换业务"就是覆盖一个几 KB 的文件，不是刷 4 MB。
5. **不引入 RTOS。** 理由见第 7 节——不是因为 RTOS 不好，是因为这一阶段
   它带来的每一样东西（文件系统、USB、驱动）我们都已经有现成的，
   而它会拿走唯一不能丢的东西（Core 1 的时序精度）。
6. **Core 1 的 1 µs 级定时是一个"总定时器"，不属于 SID。** SID 只是挂在它上面
   的第一个"源"；下一个芯片、下一段业务都注册成源，共用同一套精度（§13）。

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

只有两段，没有第三段（唯一定义在 `rp2350/src/flash_layout.h`）：

| 偏移 | 大小 | 内容 | 谁能写 |
|---|---|---|---|
| `0x000000` | 512 KB | 主固件（现在 71 KB，7 倍余量） | 烧录脚本，很少动 |
| `0x080000` | 15.5 MB | **单个 littlefs 卷** | 设备自己写；电脑走 HID 文件命令 |

### 为什么不需要 A/B 双槽和 bootloader

RP2350 的 BOOTSEL 模式在 **ROM 里**。flash 里的内容再怎么坏，按住 BOOTSEL
插上 USB 就还能刷。所以主固件损坏永远可救，不需要第二个程序去救它。
这省掉了 64 KB 的常驻 bootloader、CRC 校验逻辑、槽位切换状态机。

**唯一的例外**：如果你在固件里把 USB 或者 BOOTSEL 的入口弄坏到
`reset_usb_boot()` 都进不去，那就真的要拆板子。所以 `CMD_BOOTSEL`
那条路径（`src/main.c` 里的 `reset_usb_boot(0, 0)`）**永远不要改**。

### 为什么只有一个卷，没有分区表

卷头本身就是分区表。要改布局只改一个头文件：

```c
#define FW_OFFSET   0x000000u
#define FW_SIZE     (512u * 1024u)
#define LFS_OFFSET  0x080000u
#define LFS_SIZE    (FLASH_TOTAL_BYTES - LFS_OFFSET)   /* 15.5 MB */
```

### 为什么是 littlefs 而不是 FAT

QSPI NOR 的擦除粒度是 4 KB，而 FAT 是靠固定 FAT 表 + 目录项原地更新来记账的：
断电时 FAT 表和目录项可能不一致，且无法做磨损均衡（每次更新同一个扇区）。
littlefs 是 copy-on-write + 元数据日志 + 块级磨损均衡（`block_cycles=400`），
天然断电安全，就是为裸 flash 设计的。

代价是 Windows 看不见它——见 §11.2 的取舍。

### 参数

```
read_size      1        /* NOR 支持字节读 */
prog_size      256      /* 页编程粒度 */
block_size     4096     /* 扇区擦除粒度 */
cache_size     256
lookahead_size 32
block_cycles   400      /* 磨损均衡：一块被重写 400 次就搬一次 */
```

`read_size=1 / prog_size=256 / block_size=4096` 是这颗片子的物理参数，
用错了不会立即崩，而是性能塌陷或者写坏数据。

### 卷里长什么样

就是普通目录（`rpfm_fs.exe ls` 看得到）：

```
/APPS/DEMO.ELF            5 KB    ← 一个业务 APP
/APPS/PLAYER.ELF          8 KB    ← 换一个
/PIO/SPFM_BUS.PIO         8 B     ← 一个 PIO 程序 8 个字节
/PHI2.PIO                 4 B
/LOG/BOOT.LOG            32 KB    ← 环形日志
/SID/GIANA.SIDVGM       900 KB    ← 连曲子也能放进去
```

15.5 MB 放得下 1500 个以上的 APP，或者 400 首曲子，或者任意组合。

## 3. USB 复合设备

### 现在是什么

`src/usb_descriptors.c`：**CDC(2 接口) + HID(1 接口)**，没有 MSC。

```c
enum { ITF_NUM_CDC, ITF_NUM_CDC_DATA, ITF_NUM_HID, ITF_NUM_TOTAL };
#define EPNUM_CDC_NOTIF 0x81   /* IN  */
#define EPNUM_CDC_OUT   0x02   /* OUT */
#define EPNUM_CDC_IN    0x82   /* IN  */
#define EPNUM_HID       0x83   /* IN  */
```

### MSC 做过、又删掉了

第一版确实把 flash 挂成过 U 盘（15.5 MB FAT16，写 235 KB/s、读 2.5 MB/s、
断电不丢，见 §11 的历史数据）。删掉的理由是三个叠起来：

1. **FAT 对 QSPI NOR 不友好**：原地更新 FAT 表和目录项，既没有磨损均衡也
   不能断电安全，和 littlefs 是相反的设计。
2. **Windows 读不了 littlefs**，所以要走 littlefs 就必须放弃"资源管理器里
   直接拖文件"这个便利。
3. **HID 文件通道已经够快**：8 KB 往返 169/61 ms，6.7 MB 的 sidvgm 94/138
   KB/s，边播边写不打断播放。传一个几 KB 的 APP 是毫秒级的事。

于是取舍是：**留 MSC 只能配 FAT，而 FAT 会毁掉 flash 的寿命和一致性**。
选 littlefs + 专用的上位机。

### 文件通道（`CMD_FS_*`，0x40–0x4A）

```
FS_LIST   [idx]                  → 目录项（名字 + 目录/结束标志）
FS_OPEN_R [len][path] 只读       → 回复里带文件大小
FS_OPEN_W [len][path] 写/建
FS_OPEN_A [len][path] 追加
FS_READ   [n]                    → 一帧最多 44 字节数据
FS_WRITE  [n][bytes]             → 一帧最多 56 字节
FS_CLOSE                         → 落盘，回复写了多少字节
FS_REMOVE [len][path]
FS_MKDIR  [len][path]
FS_STAT   [len][path]
FS_ABORT                         → 丢弃，不干净关闭
```

设计上是**"当前文件"模型而不是句柄表**：同时只允许打开一个文件，下一次
OPEN 隐式关闭上一个。传输本来就是串行的，句柄表只会带来状态机 bug。

上行帧的布局（`protocol.h` 的 `FS_REPLY_*`）：标准 8 字节头之后是
magic `0xF1 0xF2`、版本、状态、value、aux，然后 44 字节数据。

### 上位机 `build/rpfm_fs.exe`

```
rpfm_fs ls   /APPS
rpfm_fs put  build/demo_app.elf /APPS/DEMO.ELF
rpfm_fs get  /SID/GIANA.SIDVGM GIANA.SIDVGM
rpfm_fs stat /APPS/DEMO.ELF
rpfm_fs rm   /APPS/OLD.ELF
rpfm_fs mkdir /LOG
rpfm_fs run  /APPS/DEMO.ELF        ← 加载并运行一个 ELF
```

两个必须知道的坑：

1. **Windows 允许同时多个进程打开同一个 HID collection。** 播放器开着的时候
   `GetInputReport` 可能返回**另一个程序**的回帧。所以 `rpfm_link_send_raw()`
   校验 seq，重试一次，仍不对就明确报"另一个程序占着 HID 链路，先关播放器"。
2. **Git Bash 会把 `/APPS/X.ELF` 当路径改写**成 `D:/Program Files/Git/APPS/X.ELF`。
   在 Git Bash 里要先 `export MSYS2_ARG_CONV_EXCL='*'`；PowerShell 不受影响。

### 日志

littlefs 的追加写是 copy-on-write 的：每写一小段都可能搬一次块。所以日志
**不能**每行 `lfs_file_sync()`，做法是打开后连续追加、每 4–8 KB 同步一次，
或者干脆固定大小环形缓冲一次性写。

## 4. 热加载

### 命令流

```
电脑：rpfm_fs put build/app.elf /APPS/APP.ELF   （HID 传文件，不重枚举）
电脑：HID 发一帧 CMD_APP_RUN "/APPS/APP.ELF"
设备：lfs_file_open → 校验 ELF 头
      → 按 PT_LOAD 把段拷进 SRAM，清 .bss
      → 套重定位（基址 + APP_REGION_START）
      → __DSB() / __ISB()，换 SP，跳 entry
      → 返回后换回 SP，把结果塞进 FS 回复槽
```

全程 **USB 不重新枚举，HID 不断，Core 1 的 SID 总线一行代码不动**。

### 为什么必须位置无关（这是改过一次的地方）

第一版把 APP 固定链接到 `0x20040000`，理由是"Cortex-M33 的 `BL` 跨度是
±16 MB，整个 SRAM 都在范围内，所以不需要重定位"。**那条理由只说明代码里
的跳转不需要修，没说明数据里的指针不需要修**——固定地址的代价是 APP 区
一旦挪动（内核 bss 长了几百字节、将来要给屏幕帧缓冲让路），所有 APP 都要
重新编译。这不能接受。

现在：

- **APP 链接基址是 0**（`src/app.ld`），ELF 里所有地址都是"相对基址的偏移"；
- 链接时加 `-Wl,--emit-relocs`，留下 `.rel.text` / `.rel.data`；
- 装载器把段拷到 `APP_REGION_START + p_vaddr`，然后逐条应用重定位：
  `*(uint32_t*)(base + r_offset) += base`。

实测一个故意写复杂的 APP（指针表、`.data` 里的初始化指针、`.bss` 数组、
字面量池）**只产生 `R_ARM_ABS32`**，`R_ARM_RELATIVE` 偶尔出现，都是同一种
"加基址"操作。代码里的 `B`/`BL` 是 PC 相对寻址，不需要重定位；引用 APP
**外部**符号在链接期就失败，所以也不会有 `THM_CALL`/`JUMP24` 需要编码。
结论：这 30 行重定位代码就是全部，不需要抄 Zephyr 的 `thm_jumps_handler()`。

验证 APP 的返回值专门设计成能分辨"套了重定位"和"没套"：取绝对指针的
**高 16 位**（`0x2004` = 成功 / `0x0000` = 一条都没套）。低 16 位是被基址
影响的，第一版用它做判据，装载器一条重定位都不套也能算出同样的数——测试
是瞎的。

### 边界与限制（第一版）

- **没有符号解析**：APP 不能引用内核符号，需要的能力靠参数或以后的 API 表。
- **没有 MPU 保护**：APP 写坏内核是自己的责任。
- **同步执行**：`app_run()` 期间 `tud_task()` 不跑，USB 会停——只适合短任务。
  要长时间运行需要"内核服务表"让 APP 能主动 yield，那是下一步。
- **堆封顶**：装载器强定义 `_sbrk`，把堆顶限制在 `APP_REGION_START`，
  否则 SDK 的默认实现会把堆一路长进 APP 区。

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

| 职责 | 代码位置 | 归属 |
|---|---|---|
| 总定时器（选源 + 精确等待） | `sched.c` 250 行 | 内核，永不换 |
| SID 回放源（队列 + 时间线 + 控制） | `sid_source.c` 285 行 | 内核，永不换 |
| SID 硬件层（总线/PHI2/CS/IC#） | `sid_hw.c` 194 行 | 内核，永不换 |
| USB 设备栈 | TinyUSB | 内核 |
| littlefs + HID 文件通道 | `rpfm_fs.c` 180 + `rpfm_fs_cmd.c` 280 行 | 内核 |
| ELF 加载器（含重定位） | `app_loader.c` 300 行 | 内核 |
| HID 命令分发 + LED + main | `main.c` 718 行 | 内核（但要极简） |
| 播放列表、选曲、按键、UI、屏 | **全部搬进 APP** | APP，可换 |

也就是说，内核最终就是"定时 + 总线 + USB + 文件 + 加载器"这五件事，
自己写的不到 2000 行，其余全是 SDK 和 littlefs。

## 7. 为什么不引入 RTOS（这一阶段的结论）

不是因为 RTOS 不好。是因为把清单摊开之后，RTOS 在这一阶段**给不了新东西**，
却要拿走唯一不能丢的东西。

| 需要的东西 | 裸机 + SDK 现有件 | NuttX |
|---|---|---|
| 文件卷 | littlefs（已跑通，断电安全） | `fs/littlefs` 现成 |
| **HID 设备类** | **已有，整套上位机工具在跑** | **没有**。`drivers/usbdev/` 只有 CDC/ECM/NCM/MSC/DFU/MTP，HID 只在 `usbhost/` 里。要自己写约 400 行，**现有上位机全部要改** |
| ELF 加载 | 已跑通（约 300 行，含重定位） | `binfmt` + `libc/elf` 现成 |
| 精确定时 | 已跑通：timer1 alarm + 自旋混合 | 要重做一遍；RTOS 的 tick 和中断屏蔽会威胁 1 µs 级精度 |
| PIO 精确时序 | 现在这套已验证 **+43 µs** | 要重做，`rp23xx_pio.c` 未必能到这种精度 |
| SD 卡 / ILI9341 / LVGL | 要自己写 | 全是现成 |
| 达到当前功能所需时间 | 已完成 | 2–4 周，且时序有风险 |

**分水岭是"要不要接屏和 SD"。** 一旦要接 ILI9341、要跑 LVGL、要接
SPI SD 卡，NuttX 的现成驱动会明显省钱。但即使到那一天，答案也是
**把 Core 0 换到 NuttX，Core 1 永远裸机**——两核是两个独立程序，
Core 1 一行都不移植。

而文件通道 + ELF 加载这两层，无论走哪条路都是同一份代码，不返工：它们只
依赖 HID 帧格式和 `PT_LOAD` 拷贝，跟有没有调度器完全无关。

## 8. 不预设 API

**这是本文最重要的一条纪律。**

现在不知道将来要实现哪些业务（可能是播放列表、可能是屏上 UI、可能是
多芯片切换、可能是网络），所以：

- **不定义 `kernel_api_t`**，不定义函数表，不定义版本协商。
- 第一版的"APP"就是"一个**基址 0 链接**、导出 `app_main()` 的 ELF"，装载器
  负责把它放到任何位置（见 §4）。**能跑起来、能被换掉、挪了地方还能跑**
  就达成目标。
- 等真正写了第二个 APP、发现两个 APP 都要调同一段内核代码的时候，
  再从实际需要里**提炼**出 API 表——那时它是对的，因为它是从两个
  真实用例里长出来的，不是我凭空设计的。
- 提前定 API 的后果是：每加一个功能都要改 API 表、改版本号、重新编译
  所有 APP。在还不知道要做什么的时候，这是纯粹的拖累。

同理，也**不预设 APP 之间怎么通信**、**不预设资源所有权**、**不预设
APP 崩溃怎么恢复**。第一版只解决"能传、能换、断电不丢"这三件事。

## 9. 落地顺序

每一步都能单独上机验证，也都能单独回退。

1. ~~**把 16 MB flash 变成一个能放文件的卷。**~~ ✅ **已完成**
   最初的 MSC + FAT16 版本跑通过（写 235 KB/s、读 2.5 MB/s、断电不丢），
   后来因为 FAT 对 QSPI NOR 不友好而整体换成 littlefs，MSC 删除（§3）。
2. ~~**littlefs + HID 文件通道。**~~ ✅ **已完成**
   `CMD_FS_*` 十一条命令 + `build/rpfm_fs.exe`（ls/put/get/rm/mkdir/stat）。
   8 KB 往返 md5 一致；6.7 MB sidvgm 94/138 KB/s；边播边写不打断。
3. ~~**ELF 加载器 + `CMD_APP_RUN`。**~~ ✅ **已完成**
   位置无关：基址 0 链接 + `--emit-relocs` + 装载器套 `R_ARM_ABS32`。
   `run /APPS/DEMO.ELF` 能把段拷进 SRAM、跳 `app_main`、拿回返回值。
4. **总定时器 + 源模型。** ✅ **代码已完成**（§13），待上板回归。
   Core 1 不再属于 SID，SID 只是挂在 `sched` 上的第一个源。
5. **把播放列表搬进 APP。** 内核的 `main()` 里那个 `switch` 开始变瘦。
6. **内核服务表。** 让 APP 能主动 yield 而不是阻塞 `tud_task()`——
   这是从"两个真实 APP"里提炼 API 的时机。
7. **PIO 热加载。** 最后做，因为它最简单也最少用到。
8. **视情况决定 Core 0 要不要换 NuttX。** 触发条件是"真的要接屏和 SD"。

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

## 11. 历史：MSC + FAT16 版本（已删除，数据留档）

第一版把 flash 挂成过 U 盘，实测通过：

```
Get-Disk 3:  Denjhang SID Flash App FS   16,252,928 B   USB
Get-Partition: PartitionNumber 1, DriveLetter G, 15.5 MB, FAT16
```

| 项目 | 结果 |
|---|---|
| 枚举 | 正常，复合设备识别为 `Denjhang SID Flash App FS` |
| 格式化 | `Format-Volume` 成功，**必须显式指定 `-AllocationUnitSize 2048`** |
| 写 1 MB | 4,455 ms → **235 KB/s** |
| 读 1 MB | 409 ms → **2,564 KB/s** |
| 断电持久化 | BOOTSEL 完整重启后文件和目录结构全在，md5 一致 |
| 播放中写盘 | 34 KB 在 609 ms 内写完，播放没有中断，USB 没有重新枚举 |
| SID 通路 | `hidbench` 5,830 frames/s（未受影响）；`A_Pig_Quest.sid` 正常出声 |

**为什么删掉**：FAT 在裸 NOR 上做原地元数据更新，没有磨损均衡、断电不能
保证一致；而 Windows 读不了 littlefs，所以"要 littlefs"和"要有盘符"这两件
事互斥。选了 littlefs，MSC 就没了。代价是传文件要靠 `rpfm_fs.exe`，
收益是 flash 寿命和断电安全。

### 那个 FAT12 的坑（现在用不到了，留作记录）

用默认参数格式化会得到 FAT12，因为 Windows 按 4 KB 簇算只有 3960 个簇，
低于 FAT16 的 4085 下限。要用 `-AllocationUnitSize 2048` 才会是 FAT16。
`rp2350/scripts/fatcheck.ps1` 直接读 BPB 报告真实的 FAT 类型。

### 写比读慢一个数量级的原因（对 littlefs 同样成立）

235 KB/s 不是 USB 慢（full-speed 上限 1.2 MB/s），也不是 USB 没吃满
（`hidbench` 证明 5,830 帧/s）。是 flash 的物理代价：每 4 KB 扇区要擦一次
（5–10 ms），1 MB 就是 256 次擦除。读路径不擦，直接从 XIP 窗口 memcpy。
littlefs 的写也受同一个物理下限约束。

## 12. littlefs 落地并实测（2026-11-29）

`src/rpfm_fs.c`（块设备胶水，约 180 行）+ `src/rpfm_fs_cmd.c`（11 条
`CMD_FS_*`，约 280 行）。

| 项目 | 结果 |
|---|---|
| 挂载 | 首次自动格式化，之后 mount 正常 |
| 3000 字节写/读 | 一致；BOOTSEL 重启后 `boot_count` 严格 +1 |
| 与 `littlefs-python` 互通 | `picotool load` 灌镜像 → 设备 `ls` 看得到；设备写 → `picotool save` → 主机能 list/extract |
| 8 KB 往返 | 上传 169 ms / 下载 61 ms，md5 一致 |
| 6.7 MB sidvgm | 94 KB/s 上传、138 KB/s 下载，md5 一致 |
| 播放中写文件 | 不打断播放，USB 不重新枚举 |
| 枚举 | 只剩 CDC + HID；`hidbench` 6,230 帧/s（比 v1.7 的 5,830 更快） |

### 实现上必须知道的四件事

1. **`multicore_lockout_victim_init()` 必须在 Core 1 上调用。**
   `flash_safe_execute()` 用它暂停另一核；没调用会返回
   `PICO_ERROR_NOT_PERMITTED`，落盘静默失败。现在这一句在
   `sched_init()` 里（Core 1）。
2. **`PICO_FLASH_SIZE_BYTES=16777216`**，否则 `flash_range_erase()` 的
   `hard_assert` 拦下一切超过 4 MB 的地址。
3. **littlefs 的错误码不是 Linux errno**：IO=5、CORRUPT=84、NOENT=2、
   EXIST=17、NOTDIR=20、ISDIR=21、NOTEMPTY=39、BADF=9、FBIG=27、INVAL=22、
   NOSPC=28、NOMEM=12、NOATTR=61、NAMETOOLONG=36。上位机按 Linux 语义
   解释会打印出完全错的名字。
4. **`littlefs-python` 的构造函数在挂载失败时会自动格式化**（于是报
   `LFS_ERR_NOSPC` 而不是"挂不上"）。必须 `LittleFS(mount=False)` 再手动
   `lfs.mount()`，才能区分"坏了"和"空的"。

## 13. 总定时器与"源"模型（2026-11-29 重构）

### 问题

SID 的 1 µs 级定时原来长成"Core 1 专属的 8192 深队列 + deadline/锚点/
饿死 逻辑 + 自旋等待"。这是整个项目最有价值的东西，但它被私有化了：

- 下一个芯片（AY、YM、第二个 PIO 协议）想用同样的精度，只能再抄一遍；
- 两个芯片同时要时序，会抢 Core 1；
- 定时精度和"播放 SID"绑死，业务上没法只借定时。

### 现在的分层

```
sched.c        总定时器：选最早到期的源、精确等到那一刻、让源 fire()
               不知道 SID，也不知道总线
sid_source.c   SID 作为一个"源"：自己的队列、时间线语义、start/stop/reset
sid_hw.c       SID 的硬件层：PIO 总线、/CS 窗口、PHI2、IC#、一次寄存器写
main.c         HID 协议 + 命令分发 + LED + APP 加载；只剩下这些
```

一个新芯片接进来 = 写一个源 + `sched_register()`，不用碰调度器。

### 源接口（`sched.h`）

```c
typedef struct sched_src {
    const char *name;
    bool (*peek)(struct sched_src *, uint64_t *due_us, sched_ev_t *ev);
    void (*fire)(struct sched_src *, const sched_ev_t *ev);
    bool (*service)(struct sched_src *);   /* 可选：应用挂起的控制迁移 */
    void *ctx;
} sched_src_t;
```

- `peek()` 返回**绝对**到期时刻，但怎么算由源自己决定（SID 存的是增量 dt，
  它用自己的锚点换算）。**必须幂等**：等待可能被打断并重问。
- `fire()` 是唯一碰总线的时刻，调度器保证此时只有一个源在跑。
- `service()` 处理 start/stop/reset，返回 true 时调度器放弃当前选择重排。

### 为什么是"每源一个队列 + 取最早"而不是一个全局堆

堆要在 Core 0 推入、Core 1 弹出的路径上加锁。现在每个源都是单生产者单
消费者（Core 0 只写 head、Core 1 只写 tail），**无锁**。源的数量是个位数，
每轮比一次各源队首的代价远小于一次自旋锁，而且不可能死锁。

### 等待策略：这是唯一和精度有关的部分

| 剩余时间 | 做法 |
|---|---|
| 没有待办 | `__wfe()`，等 `sched_wake()`（`__sev()`）或 alarm |
| > 500 µs | 挂 timer1 alarm，`__wfe()` 睡到 `due - 30 µs`，醒来再判 |
| ≤ 500 µs | **纯自旋**（先把 alarm 撤掉，避免它在中途响） |

**500 µs 这个阈值不是"多少以下自旋划算"，是由 digi 鼓点定的**：一场 digi
是每 137~181 µs 一条 `$D418` 写、连续几秒。阈值必须盖住整段鼓点，否则每条
事件都要付 2~4 µs 的中断进出，那正是花很久才修好的抖动量。普通 PSID 一帧
20 ms 的间隔照样睡掉 97% 以上，原来那种全速空转的浪费就没了。

旧代码是 `while (time_us_64() < deadline) tight_loop_contents();`，而
`tight_loop_contents()` 在 RP2350 上是**空内联函数**——真正的全速空转，
20 ms 的静音期烧掉 30 万周期。

### 为什么不用 SDK 的 alarm_pool

`add_alarm_at()` 用默认池，绑在 Core 0 的 timer0 alarm3 上；在 Core 1 里调用
会让回调跑在 Core 0 的中断里——而我们要的是"把 Core 1 叫醒"。所以直接用
timer1 的寄存器和自己的 exclusive handler，中断里只有 ack + `__sev()`。

（RP2350 有两个定时器各四个 alarm，默认池只占 timer0 的 alarm3，
所以 timer1 整块空着。）

### 三个实现上的坑

1. **alarm 已 armed 时写 `alarm[]` 会被硬件忽略。** 重新装表前必须先写
   `ARMED` 清掉，否则"新来的事件更早"这种情况会被旧的时刻压住，Core 1
   睡过头。
2. **`sched_wake()` 要无条件发，不能只在"队列空→非空"时发。** Core 0 读到
   的是 Core 1 消费前的快照，两边都以为对方负责，Core 1 就会睡到下一条
   事件——经典的丢唤醒，听感是"偶尔卡一下"。
3. **自旋用 32 位 `timerawl` 的有符号差值**，不读 64 位：64 位读要先读高字
   再校验没进位，十来条指令，直接算进抖动里。

## 14. 待确认

- [x] ~~板子实际 flash 是不是 16 MB~~ → **是，16 MB，Boya BY25Q128AS**（§10）
- [x] ~~文件通道能不能通~~ → **通**（§12）
- [x] ~~ELF 加载器~~ → **通**，位置无关版本待上板回归（§4）
- [ ] **总定时器 + 源模型上板回归**：`A_Pig_Quest.sid`（普通 PSID）、
      Great Giana Sisters（digi）、以及边播边用 `rpfm_fs put` 写文件。
      重点听 digi 鼓点有没有变糊——自旋阈值调到 500 µs 就是为了这个。
- [ ] 16 MB 芯片一次完整擦除（64 KB block erase）的实测毫秒数。
- [ ] 环形日志的频率策略：littlefs 的追加是 copy-on-write，每行 sync 会
      很快磨损，需要定一个"每 N KB 或每 N 秒 flush"的规则。
- [ ] `app_run()` 是同步的（期间 `tud_task()` 不跑），长时间运行的 APP 需要
      内核服务表让它 yield。等第二个 APP 出现再设计。
