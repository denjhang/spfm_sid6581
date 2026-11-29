# 平台化：Flash 卷 + 复合 USB 设备 + 热加载

> 2026-11-29。把现在的"单固件 demo"改成"空旷内核 + 可换 APP"的架构决策。
> 相关：[板载资源_RP2350A.md](板载资源_RP2350A.md)、[外设扩展_SD_屏_触摸.md](外设扩展_SD_屏_触摸.md)、
> [踩坑记录_RP2350移植.md](踩坑记录_RP2350移植.md)

## 0.0 停在这里：这条路 2026-11-30 判负，v1.9 是当前唯一可用固件

**结论：hot-load 这一层（`bb54be9` / `53cc01a`）在真实使用上是失败的，已经
整体退回 `rp2350-v1.9`。** 代码没有删，留在分支 `wip/hotload-v1.11` 里，
当作"尝试过"的记录。

**这一轮（2026-11-29 晚 ~ 11-30 凌晨，约 4 小时）到底发生了什么：**

| 尝试 | 结果 |
|---|---|
| PIO 程序热加载 | `pio list` 显示 `from-blob`、装机返回 0，**但没有声音**。真因：导出 blob 时 `pin_count = 0`，装机时 `pio_gpio_init()` 一次都没调；引脚 FUNCSEL 还停在固件内置的 pio0 上，而 blob 被装到了 pio2。状态机在跑，输出没接到任何脚上——**不报任何错**。 |
| 屏幕（SH1107 I2C） | 先后四次：全屏（硬编码测试图案）→ 半屏（真实日志只有 8 行，填不满 16 行画布，旋转后空一半）→ 1/4 屏（分片续传写错，每次重开一帧，只发前 4 页就死循环）→ 全黑（初始化 20~60 ms 超过 APP 的 20 ms 时间片，APP 未画一笔就被杀，`rc=-11`）。 |
| 看门狗 / 崩溃隔离 | 代码写了，从未在"板子真的卡死"时救回来过一次。四次卡死全部靠人按 BOOTSEL 复位（当晚累计约 20 次）。 |
| 结论 | 热加载**从未减少过一次烧录**，反而把 4 小时变成 4 小时原地踏步，并把原本稳定的 SID 播放弄坏（`/PIO/` 里的 blob 覆盖了内置程序，偏移和引脚都对不上）。 |

**根因不在某一行代码，在方法：**

1. **验收标准错了。** 我每次都验"代码按我设想跑了"（`pio list` 有 from-blob、
   `oled_fb` 返回 0、APP 返回 RUNNING、编译通过），从没验"用户要的东西出现了"
   （有声音、屏幕上有正确的字、USB 之后还能响应）。所以四次"成功"都是假成功。
2. **把"能装"当成了"能用"，把"能救"当成了"可省"。** 热加载的价值是省一次烧录；
   兜底的价值是板子不变砖。后者更贵，而我先做前者。
3. **手搓成熟方案。** 载入器、上下文切换、HardFault 隔离、PIO 租约、I2C 驱动、
   看门狗——这六件在 NuttX / Zephyr / MicroPython 里都有跑了几年的实现，
   每一件我都从零写，每一件都踩了同一个坑：**静默失效**（代码跑通、结果不对、
   不报错）。这不是能力问题，是**这些坑成熟框架已经替你踩完了**，重新踩一遍
   只会浪费时间。

**所以这条线先封存。** 下面是当时的完整设计（1–21 节），保留是因为其中关于
"两核分工、总定时器、总线唯一写入口"的分析是有效的，那些部分在 v1.9 里本来
就有；但涉及"热加载 / APP / PIO blob / 屏幕"的实施方案，**不要照着做**。

如果将来还要做平台化，正确的起点是**先选一个现成框架**（MicroPython 或
Zephyr），而不是继续在这个自制内核上加层。

---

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
7. **共享并行总线只有一个写入口，在 Core 1。** 不管多少种芯片接在同一条
   总线上，写都是排队 + 串行化的，一个 SM 就够（§16）。
8. **热加载还没用起来，一共还差 12 步**（业务 APP 差 5 步、PIO 程序差 7 步，
   其中 PIO 的运行中热换可以不做，所以必须做的是 11 步）。两条线剩下的全是
   内核工作，所以**短期内改内核仍然要烧固件**——这是物理事实，不是架构没
   做好（§17）。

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
**这一节是最初的计划；实际步数与烧录预算以 §17 为准**（原来把 PIO 热加载
写在最后并说"最简单"，是错的——它是最难的一步之一）。

1. ~~**把 16 MB flash 变成一个能放文件的卷。**~~ ✅ **已完成**
   最初的 MSC + FAT16 版本跑通过（写 235 KB/s、读 2.5 MB/s、断电不丢），
   后来因为 FAT 对 QSPI NOR 不友好而整体换成 littlefs，MSC 删除（§3）。
2. ~~**littlefs + HID 文件通道。**~~ ✅ **已完成**
   `CMD_FS_*` 十一条命令 + `build/rpfm_fs.exe`（ls/put/get/rm/mkdir/stat）。
   8 KB 往返 md5 一致；6.7 MB sidvgm 94/138 KB/s；边播边写不打断。
3. ~~**ELF 加载器 + `CMD_APP_RUN`。**~~ ✅ **已完成并上板**
   位置无关：基址 0 链接 + `--emit-relocs` + 装载器套 `R_ARM_ABS32`。
   `run /APPS/DEMO.ELF` → `0xA5A5045A`。
4. ~~**总定时器 + 源模型。**~~ ✅ **已完成并上板**（§13）
   Core 1 不再属于 SID，SID 只是挂在 `sched` 上的第一个源。
   ~~总线竞态~~ 也已修（§16，`bus_sink.c`）。
5. **内核服务表**（§17.2 的 B2）。让 APP 碰得到总线/文件/日志。
6. **APP 能 yield**（§17.2 的 B3）。不再阻塞 `tud_task()`。
7. **崩溃隔离**（§17.2 的 B4）。现在 APP 一跳飞整板 HardFault 死循环。
8. **第一个真实业务 APP**（§17.2 的 B6）。
9. **PIO blob 装载 P1–P5**（§17.3）。做完之后改时序/加芯片不再烧固件。
   运行中热换（P6）可以不做。
10. **视情况决定 Core 0 要不要换 NuttX。** 触发条件是"真的要接屏和 SD"。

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
3. **空队列时 `peek()` 不会被再调用。** 队列空了调度器就把 Core 1 挂到
   `__wfe()` 上，"饿死太久要重锚点"这个判断不能写在空队列分支里（写了也
   永远不会执行第二次）。改成只置一个 `s_was_idle` 标记，真正的判断放在
   队列重新有货的那一次 peek。

## 14. 这一轮踩到的坑（2026-11-29，v1.9）

按"发现成本"从高到低排。前两条烧掉的时间最多，而且**桌面上的任何测试都
发现不了**——它们只在真板上暴露。

### 14.1 机械搬运代码丢了初始化器 → 板子彻底不亮

`sid_hw.c` 是从 `main.c` 抽出来的，PIO 句柄原样搬了过来，但**漏了 `= pio0`
和 `= pio1`**：

```c
static PIO  s_bus_pio;      /* ← NULL！原来是 = pio0 */
static PIO  s_cs_pio;       /* ← NULL！原来是 = pio1 */
static PIO  s_phi_pio;      /* ← NULL！原来是 = pio0 */
```

第一次 `pio_add_program(NULL, ...)` 就飞了。症状是：**心跳灯不亮、USB 不
枚举、插上去什么都没有**。看起来像"固件全坏了"，实际是三行。

教训有两条：

1. **`static` 变量抽文件时必须逐个核对初始化器。** C 里 `static PIO x;` 是
   合法的（零初始化），编译器一声不吭。这类错误没有任何静态检查能抓——
   只有"上板"和"人眼"。
2. **抽取之后的第一件事应该是上板冒烟测试，不是继续写。** 我在抽完
   `sched`/`sid_source`/`sid_hw` 三层之后又改了重定位、文档、打包脚本，
   才第一次烧板子——所以出了问题要回头怀疑三层代码，而真正的原因在第四层。

### 14.2 APP 的返回值判据是瞎的（第一次上板时）

第一版 `demo_app` 用"把所有指针地址加起来取低 8 位"当判据。问题是 APP 区在
`0x20040000`，**基址只影响地址的高 16 位**，低 8 位完全不变。于是装载器
一条重定位都不套，返回值也一模一样。

修法：取绝对指针的**高 16 位**，`0x2004` = 重定位成功，`0x0000` = 一条都没
套。这条数值现在是 `0xA5A5045A` 里的 `04`。

**教训：判据必须落在"被测机制真正改变的那一位上"。** 这里被测机制是
"加基址"，那就只能看基址落进去的位。

### 14.3 `-Wl,--emit-relocs` 漏了，ELF 里根本没有重定位段

装载器写了三百行处理 `.rel.text`，但 CMake 的 `demo_app` 自定义命令里没有
`--emit-relocs`，所以链接器把重定位全部消化掉、不写进 ELF。装载器扫一遍
节表，一条 `SHT_REL` 都找不到，于是"成功装载、零重定位"——和 14.2 叠加起来
就是一个完全自洽的错误答案。

**怎么在桌面就发现**：`readelf -S demo_app.elf | grep rel` 应该看到
`.rel.text` / `.rel.data`。这条检查现在应该写进构建脚本。

### 14.4 GCC 把 `.data` 里的指针常量折叠掉了

想测 `.rel.data` 路径，于是写了 `static uint32_t *s_dyn_ptr = &s_counters[2];`。
`-O2` 能看穿这个 static 变量的初值，直接把 `*s_dyn_ptr` 折成常量，`.data`
变成空段，那条路径一条都没测到。

修法：`static uint32_t *volatile s_dyn_ptr` + 一个 `noinline` 的 `deref()`。
**测试代码要抗优化**，否则它测的是编译器，不是你的代码。

### 14.5 `__nop` 隐式声明 → 生成头必须排在后面

`spfm_bus.pio.h` 里的 AY 时序辅助函数用 `__nop()`，它来自
`hardware/sync.h`。如果 `.pio.h` 先被 include，编译器按隐式声明处理，
之后遇到 `sync.h` 里的 `static __force_inline` 定义就报冲突。在 `main.c` 里
没暴露，因为那里面别的头先把 CMSIS 带进来了。

### 14.6 自旋阈值按"微秒数"拍脑袋是错的

第一版写 `SCHED_SPIN_US = 50`，理由是"中断 2~4 µs，所以短间隔自旋"。这
完全错了：**digi 鼓点的间隔就是 137~181 µs**，50 µs 的阈值意味着每一条
鼓点事件都要走"挂 alarm → 中断 → 唤醒"，那 2~4 µs 的中断开销直接叠在
137 µs 的间隔上——正是之前花了很久才修好的抖动。

阈值必须**大于最密集的事件间隔**，所以是 500 µs。这是个信号意义上的数，
不是开销权衡出来的数。

### 14.7 两个核共用一个 PIO 状态机（已修，见 §16）

写本文时核对的，`main.c` 里老的 YM/AY 通路：

```c
write_reg_ym(...) → ym2413_pio_write_reg(sid_hw_bus_pio(), sid_hw_bus_sm(), ...)
write_reg_ay(...) → ay8910_pio_write_reg(sid_hw_bus_pio(), s_ay_sm, ...)
```

`s_ay_sm` 从来没被 claim 过，值是 0，而 `s_bus_sm` 也是 0（第一个被 claim 的）。
**所以 Core 0 的 YM/AY 写和 Core 1 的 SID 写压的是同一个 SM 的同一个 FIFO。**

潜伏的原因很具体：`CMD_WRITE_REG` / `CMD_WRITE_AY` 目前没有主机在用。
但它是真竞态 —— 一次 SID 写要往 FIFO 连推 17 个字（3 地址 + 12 hold +
2 数据），Core 0 插进来的 7 个 YM 字可以落在任意位置，总线上于是出现
"地址相位是 SID、数据相位是 YM"这种谁也不认的写入。

**已修**：总线只有一个写入口，就在 Core 1（`bus_sink.c`，§16）。
`s_ay_sm` 这个假独占的槽位删掉了 —— AY 和 SID 共用一个 SM 是**对的**，
因为写已经被 `sched` 串行化，不需要第二个状态机。


### 14.8 Git Bash 会改写 `/APPS/X.ELF`

MSYS 把 `/APPS/X.ELF` 当 POSIX 路径转成 `D:/Program Files/Git/APPS/X.ELF`，
于是报 `APP_ERR_NOENT`，看起来像设备没那个文件。PowerShell 无此问题。
Git Bash 里要 `export MSYS2_ARG_CONV_EXCL='*'`。

### 14.9 边播边写文件会"突然快一段"

littlefs 每次擦写都用 `flash_safe_execute()` 把另一核**挂起**几十毫秒
（XIP 关闭期间 flash 里的代码不能执行）。Core 1 回来时时间线已经落后，
接下来一串事件被"补发"。修法与空队列重锚同一个阈值：事件迟到 > 20 ms 就把
时间线重锚到当下。

## 15. 下一步的设计思路

### 15.1 总线所有权：这是多芯片的唯一真问题

**先说结论：并行总线本来就是分时复用的，不需要某种芯片独占它。** 你描述
的模型是对的——遇到 SID 寄存器就按 SID 的时序走，遇到 AY8910 就按 AY 的，
遇到 YM2413 再一套。要实现这个，缺的不是架构，是**三条明确的规矩**。

**(a) 一个源 = 一个芯片 = 一套时序。** 现在 `sid_source.c` 把"SID 的时序"
写死在自己身上（`sid_hw_write`）。下一步应该是：

```
sched_src_t  (调度器只认这个)
   ↓ ctx
chip_src_t   { 芯片类型、寄存器地址 → 时序程序的映射 }
   ↓
bus_ops_t    { write(addr,data)、chip_reset() }   ← 每个芯片一份实现
```

`sid_hw.c` 变成四个 `bus_ops_t` 里的一份；AY、YM 各写一份。**调度器与源
的接口一个字都不用改**——这正是这一轮分层的收益。

**(b) 总线写只能在 `fire()` 里发生。** 这条原来只对 SID 成立。老的
YM/AY 路径在 Core 0 的主循环里直接推 PIO FIFO（§14.7），既绕过了调度器，
又和 Core 1 抢同一个 SM。**已经按这个方向做完，见 §16**：Core 0 只往
`bus_sink` 的队列里推，写发生在 Core 1。代价是 Core 0 再也不能自己碰总线，
好处是"同一时刻只有一个源在写总线"从"约定"变成"结构保证"。

**(c) 共享的物理资源要显式登记。** 这一条的经验相反，值得记下来：多个源
共用同一批 GPIO 和 PHI2 是**必须**的（物理上就一条总线），但**不需要各用
各的 SM**。原方案里那个"AY 专用 SM"从来没被 claim，值一直是 0，正好等于
SID 的 SM —— 两个核共用一条 FIFO，就是 §14.7 那个竞态。

正确的做法是：**一个总线 PIO 程序 + 一个 SM**，由 `sched` 串行化所有写。
一个 SM 的 TX FIFO 只有 4 深，真正需要第二个 SM 的场景是"两条总线同时要
出字"（比如并行总线和 SPI 屏），而不是"两种芯片接在同一条总线上"。
RP2350 的三块 PIO 各 4 个 SM 留给后者。


### 15.2 PIO 程序必须来自 flash：这是算出来的，不是选出来的

**先说数。** RP2350 的 PIO 总量是：

```
3 块 PIO × 32 条指令 = 96 条指令字
3 块 PIO × 4 个状态机 = 12 个 SM
```

现在用了 12 条指令、4 个 SM：

| 程序 | 指令数 | 用在哪 |
|---|---|---|
| `spfm_bus_write` | 4 | SID / YM / AY 的并行总线 |
| `phi2_gen` | 2 | PHI2 时钟 |
| `cs_out` | 2 | /CS |
| `ws2812` | 4 | 灯 |

**30 种芯片**如果每种都要一套独立程序、每套 4–8 条，就是 120–240 条——
96 条装不下。所以"从 flash 按需装载"不是灵活性上的加分项，**是规模上的
必要条件**。

> **注意：12 个 SM 不是芯片数量上限。** 这里原来写"同时最多驱动 12 种芯片"
> 是错的（§15.1(c) 已纠正）：同一条总线上的多种芯片共用一个 SM，靠 `/CS`
> 区分。12 个 SM 的真正含义是"最多 12 条**物理上不同**的接口同时在跑"
> （并行总线一条、SPI 屏一条、WS2812 一条……）。按这个标准，现实用量是
> 3–5 个，余量很大。

**但真正的好消息是：大多数复古音源芯片共用同一个总线程序。**

YM2413 和 AY8910 现在跑的就是同一个 `spfm_bus_write`（4 条指令），区别只在
**每次写之间要等多久**（YM 20 µs、AY 可调 1 µs），而这个等待是主机侧
`pio_bus_put()` 之间的间隔，不是指令。所以：

- **一条通用"并行总线写"程序，能服务所有"地址/数据复用 8 位总线"的芯片**
  （SID、YM2413、YM2151、AY8910、SN76489、OKI MSM6295 的命令口……）。
- 只有**总线形态真的不同**的才需要新程序：串行（SPI/I²C 类）、纯时钟
  发生器、WS2812 这种自定时的。
- 30 种芯片现实里大概只需要 **6–10 套程序，40–80 条指令**——放得下，
  但接近上限，所以按需装载仍然必须有。

### 15.2.1 一个 PIO 程序到底需要哪些东西才能装

不能只存指令。看 `spfm_bus.pio.h` 里生成的 `*_program_init()`，除了 4 条
指令，它还设置了七样东西：

```c
sm_config_set_out_pins(&c, base_pin, 11);      /* 输出：11 根，起点 base_pin */
sm_config_set_in_pins(&c, phi2_pin);           /* `wait pin 0` 读哪根 */
sm_config_set_out_shift(&c, true, false, 32);  /* 移位方向 / autopull / 阈值 */
sm_config_set_wrap(&c, offset, offset + 3);    /* 循环边界（**绝对指令地址**）*/
for (i...) pio_gpio_init(pio, base_pin + i);   /* 把 GPIO 拨给 PIO 功能 */
pio_sm_set_consecutive_pindirs(pio, sm, base_pin, 11, true);
pio_sm_set_pins_with_mask(pio, sm, 初值, 掩码);
```

还有四样这个例子没用但别的芯片会用：`sideset`（含 optional 位）、
`clkdiv`（含 frac8）、`jmp_pin`、`origin`。

**关键发现：`pio_sm_config` 在 RP2350A 上正好是 16 字节**（`PICO_PIO_USE_
GPIO_BASE` = 0，因为 `NUM_BANK0_GPIOS` = 30 ≤ 32，所以没有 `pinhi` 字段）：

```c
typedef struct { uint32_t clkdiv, execctrl, shiftctrl, pinctrl; } pio_sm_config;
```

这意味着**整套 SM 配置可以原样序列化、原样 `pio_sm_set_config()` 应用**，
不需要自己重写 SDK 的位域编码。这是最省事也最不容易错的路。

但有两个字段**必须装机时打补丁**：

1. **`wrap` 是绝对指令地址**（`execctrl` 的 bit 7..16），装载偏移变了就得重算。
2. **`pinctrl` 里的 pin base 是绝对 GPIO 号**，换板子/换接线就要重绑。

这两处正是"PIO 的 ELF 重定位"——和 §4 里 `R_ARM_ABS32` 是一回事。

### 15.2.2 文件格式：一个自描述的 blob

```
偏移  内容
 0    "PIOB"               magic
 4    version = 1
 5    length               指令条数 1..32
 6    origin               -1 = 任意位置；其它 = 必须从这个槽开始
 7    flags                bit0 sideset 存在、bit1 sideset optional、bit2 uses jmp_pin
 8    wrap_bottom          相对指令 0
10    wrap_top             相对指令 0
12    clkdiv_int           整数分频（硬件值，不是浮点）
14    clkdiv_frac8         小数分频（1/256 单位）
15    out_base / out_count   0xFF = 未使用
17    set_base / set_count
19    in_base
20    sideset_base / sideset_count
22    shift_flags          bit0 in_right, bit1 in_autopush,
                           bit2 out_right, bit3 out_autopull
23    in_thresh / out_thresh
25    pin_count            pins[] 的项数
26    crc8                 覆盖除本字节外的全部
27    pins[pin_count]      每项 4 字节：gpio, func(=PIO), dir, init_level
     instr[length]        每项 2 字节
```

**为什么存 `clkdiv_int` + `clkdiv_frac8` 而不是浮点**：PHI2 的分频是
76.123（`150e6/(2*985248)`），浮点来回转换会引入不到 1% 的误差，而这正好
落在音分上。硬件要的就是"整数 + 1/256"，存硬件值不会有任何损耗。

**为什么 `wrap` 存相对值**：绝对地址依赖装载偏移，存相对值再 `+offset`
才是可重定位的。

**为什么要 `pin_count` 和 `pins[]`**：`pio_gpio_init()` 和初始电平/方向
**不属于** `pio_sm_config`，它们是生成代码里另外做的副作用。不把这块带上，
装进去的程序连引脚都不会动。

体积：`27 + 4×pin_count + 2×length`。一个 11 针 + 4 指令的程序是
`27 + 44 + 8 = 79` 字节。30 套程序总共 2.4 KB——在 15.5 MB 里连噪声都算不上。

### 15.2.3 装机顺序（顺序错了就是踩半装的程序）

```c
pio_sm_set_enabled(pio, sm, false);        /* 1. 先停 */
pio_remove_program(pio, &old, old_off);    /* 2. 再看能不能移除（assert 会检查槽确实被它占着）*/
pio_add_program_at_offset(pio, &prog, off);/* 3. 装，SDK 自动给 JMP 加 offset */
/* 4. 打两个补丁：wrap 用 offset + 相对值；pinctrl 的 pin base 重绑 */
pio_sm_init(pio, sm, off, &cfg);           /* 5. 应用配置 */
/* 6. 做 pins[] 里的 gpio_init / pindir / 初始电平 */
pio_sm_set_enabled(pio, sm, true);         /* 7. 最后才跑 */
```

`pio_remove_program()` 里有 `assert(program_mask == (used_space & program_mask))`，
所以**卸载前必须确认这个槽真是它占的**——记错 offset 会直接断言重启。

### 15.2.4 什么时候换（这是最关键的一条策略）

不能在播放中换：换程序会让 PHI2 停一拍，而 PHI2 是 SID 的时基。

所以规则是：**按曲目装载，不按事件装载。**

- 一首曲子的头部（或宿主播放器）声明它用哪几种芯片；
- `CMD_SID_START` 之前把这一组程序全部装好；
- 曲子播完、`CMD_SID_STOP` 之后才允许换下一组。

这正好和现有的 `sid_source` 控制状态机对齐：`stop` 之后队列是空的，
总线是闲的，是唯一的合法换程序窗口。**不需要新增任何同步机制**——
"队列为空"这个条件已经由源自己维护了。

装载失败（文件不存在 / CRC 不对 / origin 放不下 / 槽被占）必须
**在 START 之前就报错**，不能等到第一个音符才发现，否则听到的是沉默，
而沉默没法诊断。

### 15.2.5 上电流程：从 flash 读，但留一份固件内的兜底

```
main()
  ├ sid_hw_init()           ← 先用固件内置的 12 条指令起来
  │                           （没有它，连 IC# 复位和清寄存器都做不到，
  │                            板子会带着上一轮的残留状态启动）
  ├ rpfm_fs_init()
  ├ pio_registry_load_all() ← 扫 /PIO/*.PIO，逐个校验 + 装载
  │     失败的处理：记一条日志，保留内置版本，**不中断启动**
  └ tud_init()
```

**内置的那一份不能删。** 它只占 24 字节（12 条指令），但它是"flash 里的
程序全坏了也还能启动、还能通过 HID 修"的唯一保证。这和 §2 里
"BOOTSEL 在 ROM 里所以不需要 bootloader"是同一个思路：**恢复路径必须
不依赖被恢复的东西。**

### 15.2.6 三十种芯片真正麻烦的地方不是 PIO

PIO 程序是这堆事里**最简单**的一件：定长、无依赖、可校验、装错了立刻
不工作。

真正的工作量在后面两件：

1. **"寄存器号 → 时序"的映射**。SID 的 `$D418` 和 YM 的 `$2A` 完全不同，
   这层知识现在硬编码在 `sid_source.c` / `vgm_player.h` 里。30 种芯片就是
   30 份这样的映射——**这才是应该变成 APP 的东西**（§8 的纪律：等第二、
   第三个真实用例出现再提炼 API，但现在可以确定它会是 APP，因为它是
   "业务"不是"内核"）。
2. **芯片组合的描述**。一首曲子同时要 SID + AY + YM 时，谁在第几个 CS、
   各自的时钟是多少。这天然是配置文件，放 `/CFG/` 里，由 APP 读。

所以最终形态是：

```
/PIO/SPFM_BUS.PIO        ← 指令 + 配置（本节的 blob）
/CFG/CHIPS.CFG           ← 板上有哪些芯片、在哪个 CS、什么时钟
/APPS/PLAYER.ELF         ← 寄存器号 → 时序 的映射 + 播放逻辑
```

**内核只负责"把 blob 装进 SM"和"按时刻写出字"**，不认识任何一种具体芯片。
这才是真正支持二三十种芯片的形状。

### 15.3 三种芯片同时在队列里的样子

你要的那个图，落到具体的数据结构上是这样：

```
Core 0 (USB)          Core 1 (sched_run)                总线
─────────────         ─────────────────────            ────────────────
SID 事件 → sid_q  ┐
AY 事件  → ay_q   ├─→ peek() 比各队首的绝对时刻      fire() 独占总线
YM 事件  → ym_q   ┘   取最早的一个到期                ├ SID: PHI2 定相 + /CS 窗口
                                                      ├ AY : /WR 脉冲宽度可调
                                                      └ YM : 20 µs 步进
```

关键点：**三个队列各自无锁**（单生产者单消费者），调度器每轮只比三个
`due_us`。总线在 `fire()` 期间被独占，所以不同时序程序不会交错。

一个必须提前想清楚的问题：**同一时刻两个芯片都到期怎么办**。答案是
"谁早谁先"，第二个会因为已经晚了 1~2 µs 而立刻执行——这个误差（一两条
寄存器写的总线时间，约 17 µs）在 20 ms 级的帧内是完全可接受的。但如果
将来出现"每 100 µs 一个事件 × 3 个芯片"这种密度，就得算总线占用率了：
现在一条 SID 写是 17 µs，三个芯片各 1 条就是 51 µs，还在 100 µs 之内。

### 15.4 落地顺序（重排过的）

1. ~~总定时器 + 源模型~~ ✅ v1.9
2. ~~修 §14.7 的总线竞态~~ ✅ **已做**：`bus_sink.c` 是总线唯一的写入口，
   Core 0 不再碰 PIO（§16）。
3. **`bus_ops_t` 抽出**：SID 变成第一份实现，接口固定下来。
   （现在 `bus_chip_t` 就是它的雏形：`{ name, write(slot,addr,data) }`。
   还差 `chip_reset` 和"这套时序需要哪个 PIO 程序"两个字段。）
4. **第二个芯片的源**（AY 最省事：几何上和 SID 共用同一条 8 位总线，
   只差 /WR 脉冲宽度）。**接口已就位、不验** —— 见 §16.3。
5. ~~`pio_slot_t` 表 + 多 SM 分配~~ → **结论改了**：同一条总线上的多种芯片
   共用一个 SM，不需要一芯片一 SM（§15.1(c)）。
6. **PIO blob 格式 + 装载器**（§15.2.2 的格式，先只支持"开机从
   `/PIO/` 读"，不做运行中热换）。
7. **运行中热换**（§15.2.3/15.2.4：stop 之后、start 之前那个窗口）。
8. 内核服务表（让 APP 能 yield）：等第二个 APP 出现再设计。

第 6 步和第 7 步分开，是因为它们的风险完全不同：开机装载失败了还能用兜底
版本起来，运行中热换失败了当场哑。先把低风险的那半做完，能立刻带来
"改 PIO 不用重烧固件"的收益。

## 16. 总线统一入口（2026-11-25 落地）

### 16.1 做了什么

`src/bus_sink.c` / `bus_sink.h` 是共享并行总线的**唯一写入口**：

```
HID 回调 (Core 0)
   │  bus_sink_push(chip_id, slot, addr, data)
   ▼
bus_sink 的 1024 深 SPSC 队列
   │  peek() 返回 due = now
   ▼
sched (Core 1)  ——  和 SID 源按绝对时刻一起排序
   │  fire()
   ▼
chip->write(slot, addr, data)   ← 芯片自己的时序（/CS + PIO 字序列）
```

三个直接收益：

1. **§14.7 那个竞态从"潜伏"变成"不存在"**：Core 0 里再也没有一行代码
   能碰到 PIO FIFO。一次 SID 写的那 17 个字是原子的，不会被插进一截
   AY 的字。
2. **`s_ay_sm` 删掉了**。它是"假独占"：从来没 claim 过，值是 0，就是
   `s_bus_sm`。现在 AY 明确地用总线 SM，靠 `sched` 串行化。
3. **加第三、第四种芯片不改架构**：`write_reg_*` 一个函数 +
   `bus_sink_register()` 一行。`CMD_WRITE_REG` / `CMD_WRITE_AY` 的
   线格式一个字都没改。

### 16.2 一个必须记住的细节：Core 1 上调用就直写

`bus_sink_push()` 一开始是"永远入队"。这会**死锁**：老的 `vgm_player.h`
本身就在 Core 1 里运行，它推一个写就会排在自己后面 —— 而它此刻正卡在
`fire()` 里等这条执行完。

所以实现里有一个 `get_core_num() != 0` 分支：在 Core 1 上下文直接调
底层回调。这是安全的，因为调度器同一时刻只让一个源 `fire()`。

### 16.3 关于 AY：只保留架构和接口，不上板验证

AY 这条通路的**接口是完整的、可以立刻用的**：

```c
static const bus_chip_t s_chip_ay = { .name = "ay8910", .write = write_reg_ay };
s_id_ay = bus_sink_register(&s_chip_ay);
/* 之后任何地方： bus_sink_push(s_id_ay, slot, reg, data); */
```

C 侧的全部路径都在：芯片表、排队、`sched` 排序、`/CS` 选择、
`ay8910_pio_write_reg()` 的时序。这一版**没有在板子上播过 AY**，因为
（a）板上没接 AY8910，（b）主机侧还没有发 `CMD_WRITE_AY` 的代码。

将来接 AY 只需要三件事，都不涉及 `bus_sink`：
1. 主机发 `CMD_WRITE_AY`（`payload = [slot,reg,data] × N`）；
2. 确认 `s_ay_delay_100ns` 的默认值适合实际的 AY 时钟（现在 10 = 1 µs）；
3. 用 `CMD_SID_STEP` 那套思路确认 /WR 窗口。

### 16.4 YM/VGM 通路的现状

`vgm_player.h` **保留，但清零了它的动力**：

- `core1_vgm_main()` 没有调用者（Core 1 是 `sched_run()`），文件头已写明
  它是死代码，以及为什么**不能**用复活它来恢复 VGM —— 它直接调
  `write_reg_ay()`，等于开第二个写者，正好把 `bus_sink` 修掉的竞态请回来。
- `CMD_VGM_DATA` / `CMD_VGM_START` / `CMD_WRITE_TICK` 等仍然存在，仍然往
  `s_cmd` 里写，但没有人读。保留是因为 SCC 模拟器、mixer、静音表、DAC PWM
  初始化都要复用，删掉就得重写一遍。
- 要真恢复 VGM，正确形状是：Core 0 解析 VGM 命令后
  `bus_sink_push()`，或者写一个 `vgm_source.c` 挂到 `sched` 上，
  每条 `fire()` 执行一条命令。**不是**复活那个大循环。

## 17. 距离"真正的热加载"还差几步（2026-11-25 盘点）

这一节回答一个具体问题：**要把热加载从"演示能跑"变成"日常在用"，还要
多少步、其中几步必须烧固件。**

先说两条结论，都不好听：

1. **业务热加载只完成了 1/6。** ELF 那种"传进去、跑一下、返回一个数"已经
   通了，但它现在只能跑一个几百字节的验证程序——**没有任何真实业务是
   APP**。`.sid` 播放走的是主机推事件 + Core 1 定时，`PLAYER.ELF` 只是一个
   能被装进去的样本。
2. **PIO 热加载是 0/7，一行没写。**

而且两条线剩下的步骤**全部是内核工作**，所以短期内烧录次数不会下降。
能下降的是"改 PIO / 加芯片"这一类改动，见 §17.5。

### 17.1 一张总表

| 线 | 现在 | 还差 | 完成后省掉什么 |
|---|---|---|---|
| 业务 APP | 1/6（位置无关 ELF 能装能跑） | **5 步** | 换业务不用烧；但业务本身要能跑 |
| PIO 程序 | 0/7 | **7 步** | 换时序 / 加芯片不用烧（前 5 步）；运行中热换是后 2 步 |
| 内核 | — | 永远要烧 | 不可省。改 `sched`/`bus_sink`/HID 协议就是改内核 |

两条线之间**没有依赖**，可以任意顺序做。共同的前置（`blob_loader.c` 的
数据源抽象 + 按魔数分发）已经完成，所以两条线都不用再改装载器主流程。

### 17.2 业务热加载：还差 5 步

B1 已经是完成状态，列出来是为了说明后面的步骤接在哪。

| # | 步骤 | 状态 | 必须吗 |
|---|---|---|---|
| B1 | 位置无关 ELF 装载 + 重定位 | ✅ 已上板（`0xA5A5045A`） | — |
| B2 | **内核服务表**（APP 能回调内核） | ❌ | **必须**。否则 APP 只能算数，碰不到总线、文件和日志 |
| B3 | **APP 能 yield**（不再卡住 USB） | ❌ | **必须**。否则 APP 一跑超过几十毫秒，主机就掉线 |
| B4 | **崩溃隔离**（APP 挂了只杀 APP） | ❌ | **必须**。现在 APP 一跳飞，整个板子进 HardFault 死循环 |
| B5 | **APP 区/SM 资源的租约**（谁在用哪块） | ❌ | 可延后。单 APP 时用不上 |
| B6 | **第一个真实业务**（作为 APP 跑） | ❌ | **必须**。这是"有用"的定义 |

#### B2 内核服务表

现在的 `app_abi.h` 故意只有三条约定，没有 API 表。要跑真实业务，APP 至少
需要四个能力，每个都是一层薄封装：

```
bus_sink_push()     往共享总线排一次寄存器写      <- 已被 sched 串行化，安全
rpfm_fs_*()         打开/读一个文件               <- 和内核共用同一套锁
log_line()          写 /LOG/                     <- 见 §17.4 的日志一步
sched_submit()      注册自己的时间线（如果要做播放器 APP）
```

做法不需要函数指针数组：**APP 的 ELF 里留一个未定义符号，装载器在装载时
从内核导出表中查表填进去**（等价于微型的动态链接）。或者更简单——把这张表
做成一个 `const app_svc_t *` 通过 `app_main(const app_svc_t *svc)` 传进去。
后者改一次 ABI，但不用写符号解析。我倾向后者：`app_main` 的签名从
`int app_main(void)` 变成 `int app_main(const app_svc_t *)`，一次性把
"APP 能干什么"写成结构体，版本号放第一个字段。

#### B3 APP 能 yield（这一步最重）

现在 `app_run()` 是同步的（`app_trampoline` 一路 `blx` 进去，返回才继续），
期间 `tud_task()` 不跑。三种做法：

| 做法 | 代价 | 判断 |
|---|---|---|
| APP 跑在 Core 1，作为 `sched` 的一个源 | APP 会污染 1 µs 定时；一个死循环就毁掉播放 | **不行** |
| APP 做成协程，`yield()` 时保存 SP 返回内核 | 需要在 APP 栈上做手动上下文切换（约 40 行汇编） | 可行，最省 |
| APP 在主循环里分片跑，每片后调 `tud_task()` | 同上，但由内核决定切片点 | 同上 |

第二种/第三种本质是同一件事：**给 APP 一个独立栈 + 一个能保存/恢复 SP 的
`yield`**。`app_trampoline` 已经把 SP 切过去了，加一个 `app_yield()` 把当前
SP 存进 APP 控制块、恢复内核 SP 返回，下次再切回来即可。Cortex-M33 上不需要
PendSV，因为本来就是显式切换。

#### B4 崩溃隔离

**现在一个 `*(int*)0 = 1` 就把板子打死**：`src/` 里没有任何 HardFault
处理（grep `hardfault` 无结果），SDK 的默认处理是死循环，USB 随之消失，
只能按 BOOTSEL 重烧。

最小可用版本：装一个 HardFault handler，从异常栈帧取 `PC`，判断它是否落在
`APP_REGION_START..APP_REGION_END`：

- 在 → 记下"APP 崩了 + PC"，把 APP 标记为已终止，恢复内核栈继续跑，回一个
  错误码给主机。板子活着。
- 不在 → 真内核 bug，进原来的死循环并点亮红灯（这是应该死的）。

不需要 MPU 也能做到这一条。MPU 是后面防止"APP 写坏内核数据"的，属于加强，
不是必需。

#### B6 第一个真实业务

B2–B4 做完之后，必须有一个**真的在用的 APP** 来证明这条路通了。最省事且
有实际价值的候选是 **`.sid` 播放器**：现在它编译进主机工具（`rpfm_sid.exe`），
如果把它改成跑在板子上，就需要 B2 的 `bus_sink_push` 和 `sched_submit`、
B3 的 yield（它要持续运行）、B4 的隔离（它最容易越界）。

### 17.3 PIO 热加载：还差 7 步

| # | 步骤 | 必须吗 | 烧固件吗 |
|---|---|---|---|
| P1 | **blob 格式 + 主机打包工具**（`.pio` → `.piob`） | 必须 | 不改固件，只写工具 |
| P2 | **`pio_loader.c`**：`blob_fmt_t` handler，magic `"PIOB"`，装机序列 | 必须 | **烧**（新增内核模块） |
| P3 | **`wrap` 与 pin base 补丁**（两个绝对字段） | 必须 | **烧**（与 P2 同一次） |
| P4 | **SM / 程序租约表**（谁占了哪几个指令字和哪个 SM） | 必须 | **烧**（同一次） |
| P5 | **开机从 `/PIO/` 装 + 固件内兜底** | 必须 | **烧**（同一次） |
| P6 | 运行中热换（stop 之后、start 之前的窗口） | **可以不做** | — |
| P7 | 芯片描述符（"这种芯片用哪个 blob、什么时序"） | 可延后 | — |

#### P1 blob 格式

**格式在 §15.2.2 已经定过了，直接用那一版**（`magic "PIOB"` + 相对 wrap +
`clkdiv` 存硬件值 + `pins[]` 表 + CRC8，体积 `27 + 4×pin_count + 2×length`）。
这里只补三条实现时核对过的硬事实：

- **`pio_sm_config` 在 RP2350A 上正好 16 字节**：
  `PICO_PIO_USE_GPIO_BASE` 是 `(NUM_BANK0_GPIOS > 32)`，RP2350A 只有 30 个
  GPIO 所以是 0，结构体里没有 `pinhi` 字段，可以整块原样序列化。换到
  RP2350B（48 脚）会多 4 字节 —— 所以 §15.2.2 的 `version` 字段不是装饰。
- **`wrap` 必须自己加偏移。** `add_program_at_offset()`（`pio.c:161`）里
  只对 JMP 做了 `instr + offset`，`execctrl` 里的 `WRAP_BOTTOM`（bit 7..11）
  和 `WRAP_TOP`（bit 12..16）是**绝对指令地址**，SDK 一个字节都不动。
- **pin base 也是绝对的**：`pinctrl` 的 `OUT_BASE` / `IN_BASE` /
  `SET_BASE` / `SIDESET_BASE` 存的是绝对 GPIO 号。

体积账：一个 11 针 + 4 指令的程序 = 79 字节。30 套约 2.4 KB。

#### P2 装机序列（顺序错了就是踩半装的程序）

```
1  pio_sm_set_enabled(sm, false)
2  （旧程序存在时）pio_remove_program(pio, old, old_offset)
      —— 它会 assert(program_mask == (used & program_mask))，
         长度或偏移错一个就 abort，这是保护不是障碍
3  pio_can_add_program_at_offset(pio, prog, off) 先查，再
   pio_add_program_at_offset(pio, prog, off)
      —— 用 _at_offset 版本而不是 pio_add_program()：
         后者自动找空位，偏移不可预测，wrap 就没法预先算好
4  patch copy of pio_sm_config：wrap_bottom += off，wrap_top += off，
   四个 pin base 改成实际引脚
5  pio_sm_init(pio, sm, off, &patched_config)
6  pio_gpio_init() 每个引脚 / pio_sm_set_consecutive_pindirs() /
   pio_sm_set_pins_with_mask() 设初始电平     ← 这三件事不在 config 里
7  pio_sm_clear_fifos()，然后 pio_sm_set_enabled(sm, true)
```

第 6 步是最容易漏的：`pio_sm_config` 只描述"状态机怎么出字"，**不描述
"引脚归谁、方向是什么、初始电平是什么"**。只做 `sm_init` 会得到一个跑起来
但一根线都不动的状态机——和 §14.1 那次"丢了 `= pio` 初始化器"是同一类错误
（沉默、不报错）。

#### P3/P4 为什么必须一起做

`pio_remove_program()` 的断言意味着**必须准确知道旧程序的长度和偏移**。
所以内核要维护一张表：

```c
typedef struct {
    PIO  pio;
    uint sm;
    uint offset;
    uint length;
    bool busy;          /* 有人在用（总线在跑） */
    const char *name;
} pio_slot_t;
```

这张表同时解决两件事：热换时知道要卸载什么；以及**共享程序（比如
`spfm_bus_write`）在被 SID/AY/YM 共用时不能被换掉**（`busy` 为真就拒绝）。

#### P5 开机流程

上电时：先装固件里的内置版本（现在这四个程序），再扫 `/PIO/*.piob`
尝试覆盖。装失败就保留内置版本并记一行日志。**永远不能出现"一个 PIO 都没装
就继续跑"** —— 那会让 USB 正常、播放无声，最难查。

#### P6 为什么可以不做

运行中热换的真实需求是"同一条总线上换芯片的时序"。而 SID/AY/YM 已经共用
`spfm_bus_write`，真正需要换的是**加一种总线形态不同的芯片**——那件事用
"开机重新装载 + 重启播放"就够了，不需要在播放中间换。风险收益不划算。

### 17.4 顺带必须补的一件事：日志

P5 的"装失败记一行日志"依赖一个现在不存在的东西：`/LOG/BOOT.LOG` 只出现在
文档里，代码里没有。没有日志，P5 的所有失败模式都会退化成"板子不出声"。

最小版本：一个 1 KB 的 RAM 环形缓冲 + 帧边界时批量 append 到 littlefs。
**不能每行 sync**（littlefs 的追加是 copy-on-write，每行一 sync 磨损很快）。

### 17.5 最短路径与烧录预算

如果目标是**"加一种芯片 / 改一个时序不再烧固件"**，走 P1→P5，砍掉 P6/P7：

| 阶段 | 内容 | 预计烧录次数 |
|---|---|---|
| 第一次 | P1 工具 + P2/P3/P4 一起写（同一个内核模块），零 warning 后烧 | 1 |
| 第二次 | 装机序列调试（大概率 wrap 或 pin base 错一次） | 1（可能 2） |
| 第三次 | P5 开机装载 + 兜底 | 1 |
| 之后 | 改 PIO 只 `put` + 重启播放 | **0** |

如果目标是**"换业务不用烧固件"**，走 B2→B3→B4→B6：

| 阶段 | 内容 | 预计烧录次数 |
|---|---|---|
| 第一次 | B2 服务表（ABI 改成 `app_main(const app_svc_t *)`） | 1 |
| 第二次 | B3 yield（SP 切换 + 控制块） | 1 |
| 第三次 | B4 HardFault 隔离 | 1 |
| 第四次 | B6 第一个真实 APP | 0（APP 本身是 `put` 进去的） |

**两条线都要 3–4 次烧录，而且不可能更少**：新增内核模块必须进固件。
唯一能省的是"同一次烧录带上更多东西" —— 所以正确做法是**把 P1–P5 当成
一次交付、一次烧录**，而不是像我这一轮那样先烧一次、再改初始化顺序烧第二次。

### 17.6 一句话总结

- 热加载今天**确实没用起来**：业务 1/6，PIO 0/7。
- 但它不是空的：数据源抽象、格式分发、位置无关装载都已完成并上板，两条线
  都不用再碰装载器主流程。
- 真正开始省烧录，发生在 P5 和 B3 各完成之后。在那之前，每一次内核改动都
  要烧一次，这是物理事实。

## 18. 待确认

**热加载的完整步数与烧录预算见 §17**，这一节只留"能不能通"这类待验证项。

- [x] ~~板子实际 flash 是不是 16 MB~~ → **是，16 MB，Boya BY25Q128AS**（§10）
- [x] ~~文件通道能不能通~~ → **通**（§12）
- [x] ~~ELF 加载器~~ → **通**，位置无关版本已上板（`0xA5A5045A`）（§4）
- [x] ~~总定时器 + 源模型~~ → **通**，Golden_Axe 8 s / Giana RSID 8 s 正常
- [x] ~~§14.7 的总线竞态~~ → **已修**（`bus_sink.c`，§16）：Golden_Axe 8 s、
      Giana RSID 8 s、`run /APPS/DEMO.ELF` 全部正常
- [ ] **AY 通路只有接口、没上板**：从主机看 `s_id_ay` 是通的（排队、时序、
      /CS 全在），但板上没接 AY8910、主机也不发 `CMD_WRITE_AY`。§16.3 列了
      接上时要做的三件事。
- [ ] **digi 鼓点的主观听感**：自旋阈值 500 µs 是为它定的，但只有人耳能
      判断有没有变糊。上板弹 Giana 时确认。
- [ ] **`pio_sm_config` 序列化能不能原样往返**（§17.3 P1）：RP2350A 上 16
      字节、无 `pinhi` 字段（`NUM_BANK0_GPIOS` = 30 < 32）。换 RP2350B 会
      多 4 字节，版本号必须能区分。
- [ ] **`wrap` 补丁正确性**（§17.3 P1/P3）：SDK 的
      `add_program_at_offset()` 只重定位 JMP，`execctrl` 里的
      `WRAP_BOTTOM`(bit 7..11) / `WRAP_TOP`(bit 12..16) 是绝对指令地址，
      必须自己加偏移。错了的表现是"跑起来但行为不对"。
- [ ] **开机装载失败能不能被看见**（§17.4）：这条依赖日志，而日志现在只
      存在于文档里。没有日志，所有 P5 失败模式都会退化成"板子不出声"。
- [ ] 16 MB 芯片一次完整擦除（64 KB block erase）的实测毫秒数。
- [ ] 环形日志的频率策略：littlefs 的追加是 copy-on-write，每行 sync 会
      很快磨损，需要定一个"每 N KB 或每 N 秒 flush"的规则。
