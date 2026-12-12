# NuttX 在"效率 + 热加载"上有没有竞争对手

日期：2026-12-02
方法：GitHub Search API 实测（未认证 60 次/时、认证 5000 次/时；
搜索接口 10 次/分钟）。每个候选都**点进仓库看代码**，不只看 README。

> 先修正问题里的一个前提：**NuttX 本身并不"兼顾"效率和热加载。**
> 它给的是"原生代码 + XIP 原地执行"这一半，效率是真的；热加载则是
> `binfmt/elf.c` + `CONFIG_BINFMT_ELF_RELOCATABLE` 这一套，能加载但
> **我们实测没打通**（`nsh` 跑任意 ELF 报 ENOMEM，见 memory 里那条）。
> 所以准确的说法是：**NuttX 是唯一把"原生代码 + flash 原地执行"做成主线功能的**，
> 热加载能力是它的半成品。下面找的是"谁能同时做到这两半"。

---

## 0. 结论

**在这条具体路线上（原生代码、flash 原地执行、MCU 级内存），NuttX 没有真正的对手。
但有一个项目比 NuttX 做得更彻底——`ulso/ubiqos`。**

| 项目 | 原生代码 | flash 原地执行 | 热加载闭环 | MCU 可用 | 活跃度 |
|---|---|---|---|---|---|
| **NuttX** | ✅ | ✅ XIPFS | ⚠️ 半成品 | ✅ | 4,138★，日更 |
| **UbiqOS** | ✅ | ✅✅ **模块常驻 flash** | ✅ 模块目录 + 引用计数 | ✅ RP2350/STM32 | 1★，2026-11 活跃 |
| Zephyr LLEXT | ✅ | ❌ 全部拷进 RAM 堆 | ✅ | ✅ | 17,230★ |
| RT-Thread LWP | ✅ | ❌ | ✅ | ❌ **要 MMU/大内存** | 12k★ |
| ThistleOS | ✅ | ❌ PSRAM | ✅ | ⚠️ 只 ESP32 系 | 21★ |
| CMRX | ✅ | ❌ | ❌（静态配置） | ✅ | 145★ |
| MKRTOS | ✅ | ❌ | ✅ | ⚠️ 只有 QEMU/少量板 | 18★ |
| Aster | ❌ 只 WASM/AOT | ❌ PSRAM | ✅ | ⚠️ 只 ESP32 系 | 21★ |

**一句话**：NuttX 的对手不是"另一个大 RTOS"，而是**一个 1 星的小项目 ubiqos**
——它把 NuttX 只做到一半的那件事（模块原地跑在 flash 里）做完整了。
而所有大牌 RTOS（Zephyr / RT-Thread）在这条路上都选了"拷进 RAM 执行"。

---

## 1. 搜索过程（可复现）

### 1.1 搜索词与命中数

| 查询 | 命中 | 说明 |
|---|---|---|
| `rtos elf loader` | 2 | |
| `topic:rtos dynamic loading` | 3 | |
| `topic:rtos elf` | 4 | |
| `embedded elf loader` | 14 | |
| `microkernel mcu` | 8 | |
| `rp2350 rtos` | 28 | |
| `rp2350 operating system` | 9 | |
| `rp2350 app loader` | 1 | |
| `execute in place microcontroller loader` | **0** | ← 这条 0 命中很说明问题 |
| `rtos XIP flash module load` | **0** | |
| `dynload rtos` | **0** | |

**"XIP + 模块加载"这个组合在 GitHub 上几乎没有人用这几个词描述过。**
NuttX 那条路（`fs/xipfs/`）之所以稀有，不是因为它简单，是因为没人这么写。

### 1.2 值得点进去看的（全部读过程序）

| 仓库 | ★ | 最后提交 | 语言 |
|---|---|---|---|
| `ulso/ubiqos` | 1 | 2026-11-29 | C, Apache-2.0 |
| `rh1tech/frank-os` | 265 | 2026-06-19 | C |
| `ventZl/cmrx` | 145 | 2026-11-17 | C |
| `wan0net/thistle-os` | 21 | 2026-11-30 | Rust, BSD-3 |
| `lotoohe-space/mkrtos-real` | 18 | 2025-03-31 | C |
| `EmbSoft3/Mk` | 12 | 2026-11-26 | C |
| `erincandescent/elfload` | 181 | **2018-01-12** | C（已死） |
| `DnCraptor/murmulator-os2` | 36 | 2026-11-26 | C |
| `toitlang/toit` | 1,519 | 2026-12-01 | Toit（语言 VM） |
| `embox/embox` | 1,606 | 2026-12-01 | C |

---

## 2. UbiqOS —— 真正的对手

`ulso/ubiqos`，Apache-2.0，2026-09 建仓，**只有 1 星**，但它是这条路上唯一
把"模块原地跑在 flash 里"做成主线设计的。

### 2.1 它做到了什么

README 第一句就是答案：

> programs are **position-independent modules**, one copy of the code is shared
> by every process running it, and **a module runs where it lies -- straight out
> of flash**, or from wherever it was loaded off the SD card.

三条关键机制（`docs/writing-modules.md` 讲得极细）：

**① 模块分三档，按代价递增**

| 档 | 属性 | 代价 |
|---|---|---|
| 便宜档 | 无绝对地址、无可写数据 | **零拷贝**，一份 code 服务所有进程 |
| 可放置档 | 只有重定位（如字符串常量） | `make_flash_image.py --base` **在构建时按 flash 落点定好地址**，仍然原地跑 |
| 私有档 | 有可写数据 / `.bss` | 运行期拷一份到 RAM |

原文对第二档的解释很关键：

> A module whose only reason is relocations -- no writable data, no `.bss`,
> re-entrant -- is marked `UBIQOS_ATTR_PLACEABLE`, and `make_flash_image.py
> --base` fixes its addresses for where it will lie in flash and clears `PRIVATE`
> there, so it runs in place after all. **On Arm that is 64 of the 79 programs**;
> on RISC-V the compiler puts small variables in `.sdata`/`.sbss`, which are
> writable, and few qualify.

**② 模块表就是目录**（`kernel/flashmod.c`）

```c
// The image is the directory. There is no need to copy it into another one:
// OS-9 read modules straight out of ROM this way, and the whole point of the
// sync word is that a module can be found where it lies.
```

它用 `sync_code` 魔数在 flash 里顺序扫，`name_offset` 指进模块自己的字符串表，
改成 8.3 名字挂进模块目录。**没有一个字节被搬走。**

**③ 模块目录带引用计数与修订号**

> A module directory with link counts and revisions -- a name exists once,
> and the highest revision of it wins.

这条比 NuttX 的 `binfmt` 强：NuttX 是"加载一个 ELF 到内存"，ubiQOS 是
"维护一个模块空间，同一个模块只存在一份"。

### 2.2 它还顺手解决了 WASM 的定位

`modules/wasm/wasm.c` 的头注释是这几份代码里最清醒的一段：

> Everything `docs/writing-modules.md` teaches -- no writable statics, no tables
> of pointers, `__thread` on every variable that needs to be per-process -- is
> **the price of running native code from flash on a machine with no MMU**.
> A wasm module has its own linear memory and its own globals, so none of that
> reaches the program. **What the machine cannot provide with hardware, the
> sandbox provides with an interpreter.**

也就是说它把"原生模块"和"WASM 模块"当成两条并行的路：
- 原生模块 → 零拷贝、快、但写代码有约束（不能有指针表）
- WASM 模块 → 有沙箱、随便写、但慢（wasm3 解释执行，122 kB 代码）

**这正好对应我们讨论过的"实时域用原生、业务域用托管"。**

### 2.3 但它的问题很明显

| 项 | 实际 |
|---|---|
| stars | **1**，fork 0 |
| 板子 | Fruit Jam、Waveshare 4.3B、Challenger+、NUCLEO-H563/H503、Feather F405 |
| RP2350A 的板子 | 有（Challenger+），但**要求 ESP32-C6 刷它自己的 ESP-Hosted 固件** |
| 成熟度 | "**The framebuffer builds do not work at present**, on Arm or RISC-V" |
| 构建 | 必须 Release（debug 链接溢出 8 KB） |

一个人维护、1 星、framebuffer 还坏着。**技术上是我们见过最贴的方案，工程上不能依赖。**

---

## 3. Zephyr LLEXT —— 有名气，但不是 XIP

Zephyr 的 `subsys/llext/`（3,677 行，官方维护）看着最像答案，但读代码会发现
**它把所有东西都搬进 RAM 堆**：

```c
// subsys/llext/llext_kheap.c
Z_HEAP_DEFINE_IN_SECT(llext_heap, (CONFIG_LLEXT_HEAP_SIZE * KB(1)),
                      __attribute__((section(".llext_heap"))));
```

```c
// subsys/llext/llext_load.c:1055
LOG_DBG("Loaded llext: %zu bytes in heap, .text at %p, .rodata at %p", ...);
```

`llext_heap_init(void *mem, size_t bytes)` 让你自己给一块 RAM，然后
`.text` 和 `.rodata` 都 `k_heap_aligned_alloc` 出来。**没有 flash 指针这条路。**

我们本地 `refs/zephyr-llext/` 里 12 个文件全搜不到 `xip` / `flash_area`。

它解决的是"动态加载"，不是"零拷贝原地执行"。内存紧的板子上，
一个 100 KB 的模块就要 100 KB RAM —— 这正是 NuttX + XIPFS 想避免的。

顺带：它三种二进制格式里，**RISC-V 必须用 relocatable**（`LWP` 那栏也印证
RISC-V 生态对重定位的处理比 ARM 麻烦）：

```
default LLEXT_TYPE_ELF_OBJECT    if ARM || ARM64
default LLEXT_TYPE_ELF_SHAREDLIB if XTENSA
default LLEXT_TYPE_ELF_RELOCATABLE if RISCV
```

---

## 4. RT-Thread LWP —— 大内存才玩得起

RT-Thread 有 `components/lwp/`（light weight process），带 `lwp_elf.c` 加载器、
信号、`futex`、`shm`、`vdso` —— 功能比 NuttX 的 binfmt 还全。

**但它挂在 `components/mm/` 上**，那是完整的地址空间管理（`mm_aspace.c`、
`mm_page.c`、`mm_fault.c`、`ioremap.c`）。Kconfig 里：

```
if ARCH_MM_MMU
rsource "mm/Kconfig"
endif
if RT_USING_SMART
rsource "lwp/Kconfig"
endif
```

`lwp/arch/` 只有 `aarch64`、`arm/cortex-a`、`risc-v/rv64`、`x86` ——
**没有 Cortex-M、没有 RV32。** 这是个给 `STM32MP1`/`i.MX` 这种
几百 MB 内存的 MPU 准备的机制，不是给 520 KB SRAM 的 MCU 的。

这也顺带回答了"uclinux 为什么进不了单片机"：**同一类限制**。
RT-Thread LWP 就是"RT-Thread 版的 uClinux"，要 MMU、要页表、要几百 KB 起。

---

## 5. ThistleOS —— Rust 版，但同样拷进 PSRAM

`wan0net/thistle-os`：21★，BSD-3，**100% Rust 内核（57 模块、51,000+ 行、1,231 个测试）**，
15 个 Rust 驱动，10 块板。工程完成度在这批里最高。

架构图里三层不可变信任链（Recovery → Kernel → 驱动/应用），应用是 `.app.elf`：

> **Apps** (`.app.elf`) → **loaded into PSRAM**, runs via ELF loader
> **Drivers** (`.drv.elf`) → loaded at boot, registers with HAL

**"loaded into PSRAM"** —— 和 Aster 一样的取舍，不是 XIP。

它值得学的是**分发机制**：

> Every download is verified with SHA-256 hash integrity and cryptographic
> signature. Invalid signatures are rejected — the file is deleted.
> Unsigned apps run in restricted mode (limited permissions).
> No server infrastructure needed. The reference catalog is a static JSON file
> on GitHub Pages.

静态 JSON 目录 + GitHub Pages 托管，零服务器成本。这个我们做 SID 播放器的
曲库分发可以直接抄。

---

## 6. 其余几个，逐条排除

### 6.1 CMRX（`ventZl/cmrx`，145★）

**微内核 + MPU 内存隔离**，13 kB flash / 2 kB RAM，支持 Cortex-M0+/M3/M4/M7/M23/M33，
**还有 RP2350 Hazard3 的 RISC-V 初版支持**（CI 里有 `rp2350-riscv-build.yml`）。

但它明确是**全静态**的：

> CMRX RTOS supports **fully static operation** with compile-time configuration
> of all important aspects.

没有动态加载。"进程隔离"靠 MPU 分区，不是加载器。
**它是"效率"那一半的强手，热加载这半完全没做。**

### 6.2 MKRTOS（`lotoohe-space/mkrtos-real`，18★）

自称"首个支持 MCU 的真微内核开源系统"，用户态支持动态加载应用、兼容 POSIX。
架构表：

| 架构 | 板子 | 进度 |
|---|---|---|
| Cortex-M3 | renode/stm32f103、qemu/stm32f2 | done |
| Cortex-M4 | renode/stm32f4 | done |
| Cortex-M33 | swm34s | done |
| ARMv8 | Qemu | done |
| **risc-v** | Qemu | **X** |

全在 QEMU/Renode 上，没有 RP2350，2025-03 之后没动静。**不能用于实机。**

### 6.3 EmbSoft3/Mk（12★）

"Bare-metal RTOS for STM32F7, preemptive kernel, **dynamic ELF loader**, FAT file system"。
方向对，但只 STM32F7 一块板，12 星，2026-11 刚起。可以观察，不能依赖。

### 6.4 erincandescent/elfload（181★）

唯一一个"专门做嵌入式 ELF 加载器"且有星的，但**最后一次提交 2018-01-12**，
无许可证。是个可参考的实现，不是可用的组件。

### 6.5 FRANK OS（265★）

RP2350B 上的 Windows 95 风格桌面，FreeRTOS + DVI 输出，
**`Core 0` 跑 FreeRTOS、`Core 1` 做实时 DVI 扫描线渲染** —— 这个分核和我们一模一样。

应用模型：

> Apps are standalone ARM ELF binaries compiled against `apps/api/frankos-app.h`.
> They call OS services through a **sys_table, a fixed-address array of 50**
> [functions] — binary-compatible across firmware updates.

**固定地址 syscall 表 + 独立 ELF** —— 这正是我们之前定过的方案
（app 固定链接 `0x20020000` + API 表固定 `0x20080000`）。它验证了这条路可行。

但 ELF 是加载到 PSRAM 的（`PSRAM (optional) — used for ELF application memory`），
而且它的前身 Murmulator OS 2 也是同样思路。**没有 XIP。**

### 6.6 Embox（1,606★）

有 `src/lib/elf/elf.c` 和 `src/lib/exec/exec.c`，能 exec ELF。
但它是"可裁剪的通用嵌入式 OS"，不是 MCU 优先；`src/compat/posix` 里连 `dlfcn` 都没有。
**方向不同，不是竞品。**

### 6.7 Toit（1,519★）

`toitlang/toit` + Jaguar：

> With Jaguar you can use Toit to develop, update, and restart your ESP32
> applications in less than two seconds.

**2 秒热更新**，这个数字比我们编 ELF 的 60–90 s 好两个数量级。但它是
**语言 VM 路线**（和 MicroPython/PicoRuby 同类），不是原生代码。
实时域帮不上忙 —— 和 Aster 的 WASM 是同一种取舍。

---

## 7. 把结论摊开

### 7.1 四个象限

```
                原生代码执行
                     ▲
        CMRX ●       │       ● NuttX (XIPFS)
                     │       ● UbiqOS  ★真正两条都占
   ──────────────────┼──────────────────► 热加载
        Aster ●      │       ● Zephyr LLEXT
      (WASM/AOT)     │       ● ThistleOS (PSRAM)
        Toit ●       │       ● FRANK OS (PSRAM)
                     │       ● RT-Thread LWP (要 MMU)
                     ▼
                 托管/解释执行
```

### 7.2 三条路径的真实取舍

| 路线 | 代表 | 代码在哪跑 | 内存代价 | 写代码的约束 |
|---|---|---|---|---|
| **XIP 原地** | NuttX XIPFS、**UbiqOS** | flash | 只占 data+bss | 不能有可写静态/指针表 |
| **拷进 RAM** | Zephyr LLEXT、ThistleOS、FRANK OS、RT-Thread LWP | RAM（或 PSRAM） | 模块大小的 1× | 无（RT-Thread/ThistleOS 还要 MMU） |
| **托管执行** | Aster（WAMR AOT）、Toit、PicoRuby | 解释器/AOT 代码 + 线性内存 | 运行时 + 线性内存 | 无，但慢且要运行时 |

**每一条都是一种"用什么换什么"。** NuttX 换的是"写代码的约束"，
换来"模块大小的 RAM"。这不是"兼顾效率和热加载"——是**用编码纪律换内存**。

### 7.3 对 RP2350A（520 KB SRAM，无 PSRAM）的实际意义

这一条决定了取舍只有一个答案：

- **拷进 RAM 路线直接淘汰**：520 KB 装不下几个模块，而且我们还要留 SID 的缓冲。
- **托管执行路线代价太大**：WAMR AOT 运行时本身就要几十 KB，加线性内存。
- **只剩 XIP**：模块留在 16 MB flash 里，SRAM 只放 data/bss/栈。

所以 NuttX 的 XIPFS 不是"众多选项里比较好的一个"，**在 RP2350A 上是唯一可行的**。
而 ubiqos 证明了这条路还能做得更彻底。

---

## 8. 如果要从 ubiqos 抄，抄什么

按"能不能直接落到我们的树里"排序：

**① 模块三档分类（`UBIQOS_ATTR_PRIVATE` / `PLACEABLE`）**

它的 `check_module.py` 读目标文件的重定位表，判断一个模块该走哪档：

> `check_module.py` still reads the relocations out of the object files, but it
> now counts what the loader will fix and refuses only what it cannot: an
> absolute relocation of a kind the loader does not know.

这个"构建期静态分析 + 拒绝不认识的"比运行期才发现错误好得多。

**② `make_flash_image.py --base` 构建期定址**

对"只有重定位、无可写数据"的模块，构建时就知道它会落在 flash 哪个地址，
直接按那个地址链接，运行期**一个字节都不用改**。实测 ARM 上 79 个程序里 64 个合格。

**③ 模块表即目录（sync word 扫描）**

不维护独立的索引文件，用 `sync_code` 在 flash 里顺序扫。省一次写入、
断电也不会索引和内容不一致。

**④ wasm3 作为"沙箱路线"的并存选项**

122 kB 代码、122 kB 解释器、64 KB 栈上限。如果我们要跑不可信的第三方模块
（比如用户自己写的曲库插件），这比 WAMR 轻。它明确说：

> What the machine cannot provide with hardware, the sandbox provides with an
> interpreter.

---

## 9. 参考

| 路径 | 内容 |
|---|---|
| https://github.com/ulso/ubiqos | 模块原地执行，`docs/writing-modules.md`、`kernel/flashmod.c` |
| https://github.com/ulso/ubiqos/blob/main/modules/wasm/wasm.c | wasm3 作为沙箱路线的设计说明 |
| https://github.com/rh1tech/frank-os | 固定地址 syscall 表 + 独立 ELF（RP2350B） |
| https://github.com/wan0net/thistle-os | Rust 内核 + 静态 JSON 应用目录 |
| https://github.com/ventZl/cmrx | MPU 隔离微内核，RP2350 RISC-V CI |
| https://github.com/zephyrproject-rtos/zephyr/tree/main/subsys/llext | LLEXT（本地副本 `refs/zephyr-llext/`） |
| https://github.com/RT-Thread/rt-thread/tree/master/components/lwp | LWP（需 MMU） |
| https://github.com/lotoohe-space/mkrtos-real | 微内核 + 用户态动态加载（仅 QEMU） |
