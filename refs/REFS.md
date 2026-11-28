# 两条参考线的代码（2026-11 拉取）

只拉了与本项目相关的子树，不是完整仓库。用途：给 RP2350 SID 播放器做
「内核 + 可热传 app」的架构参考。

| 目录 | 来源 | 文件数 | 体积 |
|---|---|---|---|
| `nuttx-elf/` | apache/nuttx @ master | 67 | 620 KB |
| `zephyr-llext/` | zephyrproject-rtos/zephyr @ main | 26 | 245 KB |

均为 Apache-2.0（NuttX）/ Apache-2.0（Zephyr），可自由借用。

---

## 一、NuttX `nuttx-elf/`：抄"装载器怎么落地"

### 真正值钱的四个文件

| 文件 | 该抄什么 |
|---|---|
| `libs_libc_elf/elf_load.c` | `libelf_loadfile()`（约 200 行，第 575 行起）是全部装载逻辑：按 `PT_LOAD` 逐段 `libelf_read()` 到目标地址，`p_memsz - p_filesz` 部分 `memset` 清零，`ALIGN_UP(..., sh_addralign)` 对齐。**不依赖任何 OS 概念**，纯 C，可以直接搬。 |
| `libs_libc_elf/elf_verify.c` | `libelf_verifyheader()`：魔数、EI_CLASS、EI_DATA、e_machine、e_type 的校验顺序。抄它对"坏文件应该在哪一步被拒"的判断。 |
| `binfmt/binfmt_loadmodule.c` | 注册表模式：`binfmt_register()` 挂一个 `struct binfmt_s`，按魔数匹配到 ELF handler。抄它的分层，让后面加 `.app`/`.sidvgmpack` 之类格式不用改主干。 |
| `binfmt/binfmt_execmodule.c` | 装载完成后的"造任务/造栈/跳转"——这一段是 NuttX 特有的（依赖 `task_create()`），**不要照搬**，看它的顺序即可：分配栈 → 对齐 → 装 argv → 设优先级 → 启动。 |

### 只看不抄

- `libs_libc_elf/elf_bind.c`（49 KB）、`elf_symbols.c`（24 KB）：符号解析和重定位。
  只有在"app 未固定链接、需要运行时解析符号"时才需要。我们的 SRAM 在
  `0x20000000` 固定不动，Cortex-M33 的 `BL` 有 ±16 MB 跨度，**固定链接后
  不需要重定位**，这两个文件可以不看。
- `libs_libc_elf/elf_addrenv.c`：MMU 地址空间隔离，RP2350 只有 MPU 没有 MMU，无关。
- `elf_depend.c`/`elf_registry.c`：依赖管理和模块注册表，第一版不需要。

### Cortex-M 特有的坑（`arch_arm_common/` + `arch_arm_armv8m/`）

| 文件 | 坑 |
|---|---|
| `arm_task_start.c` | 跳转前必须 `__DSB()` + `__ISB()`；`cpsid i` 关中断的顺序。 |
| `arm_createstack.c` / `arm_usestack.c` | 栈指针必须 8 字节对齐（AAPCS），M33 对齐违规会进 UsageFault。 |
| `arm_registerdump.c` | HardFault 时该抓哪几个寄存器：`PC/LR/PSP/CFSR/HFSR/MMFAR/BFAR`。app 崩了要能定位。 |
| `armv8m/arm_mpu.c` + `mpu.h` | M33 的 8 个 MPU region 怎么配。给 app 代码区设成不可写、给栈加 guard，约 30 行，能防止野指针烧掉内核。 |

### RP2350 移植完成度（已确认，都是现成的）

```
arch/arm/src/rp23xx/  rp23xx_pio.c          PIO 驱动，支持自定义 pio_program
                      rp23xx_flash_mtd.c    flash MTD（LittleFS/SmartFS 的底层）
                      rp23xx_ws2812.c/.pio  WS2812 已经在里面了
                      rp23xx_usbdev.c       USB device（CDC/MSC 等都能挂）
                      rp23xx_i2c.c/spi.c/adc/pwm/rtc/watchdog 全有
boards/arm/rp23xx/    raspberrypi-pico-2 / pico-2-w / pimoroni-pico-2-plus / xiao-rp2350
drivers/mmcsd/        mmcsd_spi.c          SPI 模式的 SD 卡，你要的那个
drivers/display/      display_ili9341.c    ILI9341 屏驱动
drivers/input/        ads7843e.c / tsc2007.c  触摸屏（XPT2046 是 ads7843e 兼容系）
apps/graphics/lvgl                         LVGL 官方移植
```

**没有的：USB HID device 类。** `drivers/usbdev/` 里只有 CDC/ECM/NCM/MSC/DFU/MTP，
HID 只在 `usbhost/` 里（主机侧）。所以现在的 RPFM HID 协议在 NuttX 上要自己写一个
`usbdev_hid.c`（约 400 行），或者换一条上行/下行通道（CDC-ACM 或 MSC 拖文件）。

---

## 二、Zephyr `zephyr-llext/`：抄"app 和内核的契约"

NuttX 的 binfmt 解决"怎么把 ELF 放进去"，但**没有解决"app 调用内核函数"的约定**。
Zephyr LLEXT 解决的是这个。

### 该抄的三个设计

| 文件 | 该抄什么 |
|---|---|
| `subsys_llext/llext.c:340` `call_fn_table()` | 生命周期：装载后遍历调用所有 `init`/`bringup` 函数，卸载前遍历调用 `fini`/`teardown`。用段（`.exported_sym` / fn_table）而不是写死名字，所以一个 app 可以有多个初始化函数。 |
| `include_llext/llext.h` `struct llext` | 内存分区模型：`mem[LLEXT_MEM_COUNT]` 把 ELF 拆成 text/rodata/data/bss 几块，每块单独记 `mem_size` 和 `mem_on_heap`。抄这个结构，不要自己发明。 |
| `subsys_llext/llext_link.c` + Kconfig 的 `LLEXT_VENEERS` | **最值钱的一条**：扩展装在 SRAM、内核符号在 flash，`BL` 超出 ±16 MB 范围时自动生成跳板（veneer）。RP2350 上 520 KB SRAM 全在范围内，这条用不上，但它的存在说明"app 和内核分处两个地址区间"是必须提前设计的。 |

### 只看不抄

- `llext_load.c`（29 KB）：主体是围绕 `k_heap`/`sys_snode_t` 写的，剥不出来。
- `llext_mem.c`/`llext_memblk.c`：Zephyr 的堆管理，NuttX 上换成 `kmm_*` 或自己的固定分区。
- `buf_loader.c`/`fs_loader.c`/`semihost_loader.c`：loader 抽象（read/seek/prepare/finalize）。
  这个**抽象值得抄**——它让"从 SD 卡读"和"从 USB 缓冲区读"共用一套装载代码。
  `fs_loader.c` 只有 4 个函数、90 行，是全目录最干净的一份。

### 已确认的事实

- `subsys/llext/Kconfig:15`：`default LLEXT_TYPE_ELF_OBJECT if ARM || ARM64` —— Cortex-M 是一等公民。
- `subsys/llext/Kconfig:229`：`LLEXT_VENEERS` 依赖 `ARCH_HAS_LLEXT_VENEERS`。
- Zephyr 有 `boards/raspberrypi/rpi_pico2`（含 `m33_0`/`m33_1`/`hazard3` 变体）。
- Zephyr 的 PIO 驱动只有 **2494 字节**（`drivers/misc/pio_rpi_pico/pio_rpi_pico.c`），
  只有一个 `pio_rpi_pico_allocate_sm()`，别的什么都不做——PIO 程序得自己调 SDK。
- Zephyr 有 `display_ili9341.c`、`sdhc_spi.c`、west 里的 `lvgl` 和 `littlefs` 模块。
