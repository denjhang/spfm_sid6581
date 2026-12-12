# NuttX：原地执行是什么、热加载为什么是半成品、NSH 的对手

日期：2026-12-02
全部结论来自 `~/nuttx-ws/nuttx` 与 `~/nuttx-ws/apps` 的实际代码，
不是文档转述。引用都标了 `文件:行号`。

---

## 一、"原地执行"（XIP）到底是什么

### 1.1 一句话

**XIP = 模块的 `.text` 和 `.rodata` 永远不拷贝进 RAM，CPU 直接从 flash 的
地址上取指。** 只有 `.data`/`.bss`/栈进 RAM。

NuttX 里做这件事的是 `fs/xipfs/`（4,602 行），它自己被放在文件头的注释里
把"为什么要单独造一个文件系统"说得最清楚（`fs/xipfs/xipfs_mmap.c:32`）：

> This is what distinguishes xipfs from littlefs, FAT or SPIFFS: the mmap
> operation hands back a direct pointer into memory mapped flash rather than
> a RAM copy, so a module's text and rodata are executed and read where they
> already live.

### 1.2 为什么普通文件系统做不到

因为普通文件系统里，一个文件是**分散的若干块**。`mmap` 没法回答
"这个文件的第 N 个字节在 flash 的哪个地址"，只能拷到 RAM 里再映射。

XIPFS 的做法是**牺牲通用性换连续性**。`fs/xipfs/Kconfig:33` 原文：

> Enable support for XIPFS, a file system that stores each file as a
> **single physically contiguous, erase-block aligned extent** on memory
> mapped flash.
>
> **Files are write once**: a file is created at a known size, written
> sequentially, closed, and is immutable thereafter until it is deleted.
> **Random writes, appends and growth are not supported.**

"写一次、大小固定、之后只读" —— 只有接受这个约束，文件在 flash 里才是
一段连续区间，`mmap` 才能返回真指针。

### 1.3 关键实现：mmap 返回真指针 + pin 计数

`fs/xipfs/xipfs_mmap.c:36` 那段注释值得全文抄下来：

> Two properties make that safe.
>
> First, the mapping takes a **pin** on the extent, and the pin lives on the
> extent object rather than on the file descriptor. Three running instances
> of one module therefore produce a pin count of three, and the extent only
> becomes movable again when the last of them goes away.
>
> Second, the pin is acquired **under the same lock the defragmenter holds**
> while it decides whether an extent is movable. Without that, a new mapping
> could slip in between the compactor observing "pin count zero" and the
> compactor starting the move, and the module would be executing out of
> blocks that were being erased underneath it.

这两条合起来解决了 XIPFS 最麻烦的问题：**文件系统要搬块（碎片整理），
但代码正在那块 flash 上跑**。解法 = 引用计数 + 同一把锁。

碎片整理的实现（`fs/xipfs/xipfs_defrag.c:11`）也写得很有意思：

> Because files are written once at a known size and never grow, a file can
> never fragment internally. The only thing that fragments is free space,
> via the holes deletes leave behind. So this is not a continuous compactor:
> **it is an occasional coalescing pass, invoked explicitly.**
>
> It is structured as a loop of **atomic relocations**. Each relocation copies
> one closed, unpinned extent into free space, commits a new metadata
> generation naming the new location, and only then erases the blocks it
> vacated. **Every iteration boundary is therefore a fully consistent layout,
> merely a less compact one**, and every way of stopping -- a time budget, a
> pinned extent in the way, a media error, a power cut -- lands on one of
> those boundaries. **Nothing is ever left half moved.**

"每次搬完一个 extent 就是一个一致的中间态，断电也只回到某个中间态" ——
这是掉电安全的标准写法，比日志式差一点、比裸写强得多。

### 1.4 加载器怎么接上

`libs/libc/elf/elf_load.c:833`：

```c
static int libelf_xipacquire(FAR struct mod_loadinfo_s *loadinfo)
{
  uintptr_t base = 0;

#ifdef HAVE_LIBC_ELF_PIN
  if (_NX_FILE_IOCTL(&loadinfo->file, XIPFSIOC_PIN,
                     (unsigned long)&base) >= 0)
    { ... loadinfo->xipbase = base; return OK; }
#endif
  if (_NX_FILE_IOCTL(&loadinfo->file, FIOC_XIPBASE,
                     (unsigned long)&base) >= 0)
    { ... loadinfo->xipbase = base; return OK; }
  return -ENOTTY;
}
```

拿到 `xipbase` 之后，分配就变成了纯算术（`elf_load.c:972`）：

```c
if (loadinfo->ehdr.e_type == ET_REL || loadinfo->ehdr.e_type == ET_EXEC)
{
  if (loadinfo->xipbase != 0)
    {
      loadinfo->textalloc = loadinfo->xipbase + loadinfo->shdr[1].sh_offset;
    }
  else if (loadinfo->textsize > 0)
    {
      loadinfo->textalloc = lib_memalign(...);   // 拷进 RAM 的旧路径
    }

  if (loadinfo->datasize > 0)
    {
      loadinfo->datastart = lib_memalign(...);   // data 永远进 RAM
    }
}
```

**注意 `datasize` 那一段没有 `xipbase` 分支** —— 只读段留 flash，可写段必须进 RAM。
这就是"原地执行"的准确边界。

节级别的规则在 `elf_load.c:110`：

```c
else if (loadinfo->xipbase != 0)
{
  loadinfo->sectalloc[idx] = loadinfo->xipbase + shdr->sh_offset;
```

配合 `elf_load.c:683` 的判据：

```c
if ((shdr->sh_flags & SHF_WRITE) == 0 && loadinfo->xipbase != 0)
```

**`SHF_WRITE` 为 0 且拿到了 xipbase → 直接指进 flash；否则 memalign 一份。**

### 1.5 pin 的生命周期怎么跨过加载

这里有个容易忽略的细节（`elf_load.c:790`）：

> The loader closes its file when the load ends, and the unload runs later.
> Hold the pin through a file of its own.

所以 `libelf_pinhold()` 用 `file_dup2()` 复制一个 fd 专门占着 pin，最后
`binp->mod.pinfile = loadinfo.pinfile`（`binfmt/elf.c:305`）交给模块，
任务退出时 `mm_map_destroy` 的 teardown 走 `xipfs_munmap` 释放。

> The second case is the one that matters most -- a module that died without
> calling munmap must not leave its extent pinned forever.

### 1.6 代价清单（说清楚才叫权衡）

| 代价 | 具体 |
|---|---|
| 写一次 | 不能追加、不能改大小、不能随机写 |
| 必须擦除块对齐 | 每个文件占整数个 flash 扇区 |
| 需要 `BIOC_XIPBASE` | 底层 MTD 驱动必须实现这个 ioctl |
| 需要 `MTD` + `!DISABLE_MOUNTPOINT` | `fs/xipfs/Kconfig:27` |
| 碎片会累积 | 删文件留洞，要显式跑 defrag（有 pin 的搬不动） |

---

## 二、热加载为什么只有一半

"半成品"不是主观评价，是**两层缺口**，都有具体证据。

### 2.1 缺口一：加载器能跑，通用入口不通

我们的实测记录（[NuttX_ELF热加载_实测.md](../NuttX_ELF热加载_实测.md) §9.5）：

| 尝试 | 结果 |
|---|---|
| `elf` 示例 + `g_elf_exports` 符号表 | ✅ 加载成功，堆 +3328 B，模块自己的输出出来了 |
| `/mnt/elf/vfat/hello` 直接敲（上一版固件） | ✅ 也跑过 |
| 接上 `EXECFUNCS_HAVE_SYMTAB` 后，`elf` 示例 `exec(hello)` | ❌ `Unknown error 8`（ENOMEM） |
| 接上之后 `/mnt/xipfs/hello.elf` 直接敲 | ❌ `command not found` |

**关键**：`free` 显示还有 454 KB，不是真没内存。ENOMEM 来自
`elf_load.c:994/1012/1069` 的 `lib_memalign` 或 `binfmt_execmodule.c:233`
的 TCB 分配。也就是说**示例路径（自带小型导出表）能过，通用路径（全量内核符号表）
过一次失败一次**。

这不是"没实现"，是"实现了一条特殊路径、没打通通用路径"。

### 2.2 缺口二：整棵 NSH 的链路本身就是拼起来的

要"在 nsh 里敲一个文件就跑"，得同时满足四件事，看 Kconfig 的依赖链
（`apps/nshlib/Kconfig:298`）：

```
NSH_FILE_APPS  depends on LIBC_EXECFUNCS
LIBC_EXECFUNCS → EXECFUNCS_HAVE_SYMTAB depends on !BUILD_KERNEL
```

也就是：文件执行 → exec/posix_spawn → **必须有一张内核符号表**。
而符号表要么用 `EXECFUNCS_SYSTEM_SYMTAB`（自动生成全量，`libs/libc/unixd/Kconfig:107`：
"makes system significantly larger"），要么板级自己调 `binfmt_setsymtab()`。

**这就是为什么 `elf` 示例能跑而 nsh 不能**：示例自己带了一张小表（`g_elf_exports`），
绕过了"全量内核符号表"这一环。一接全量表，就撞上 ENOMEM。

### 2.3 缺口三：RP2350 上连"完整可执行 ELF"这个选项都没有

`binfmt/Kconfig:172`：

```
config BINFMT_ELF_EXECUTABLE
	bool "Executable ELF"
	depends on ARCH_HAVE_ELF_EXECUTABLE
```

查 `arch/arm/src/rp23xx/` —— **没有 `ARCH_HAVE_ELF_EXECUTABLE`**。
所以 RP2350 上只能走 `BINFMT_ELF_RELOCATABLE`（可重定位对象，`.rel.*`），
这条路比"链接好的可执行文件"复杂得多：要做重定位、要处理 GOT、符号解析必须成功。

### 2.4 缺口四：xipfs 本身要求"写一次"

即使加载器全通了，工作流也是：

```
主机编译 → 通过 CDC/HID 传进 /mnt/xipfs/foo.elf → 删除旧的 → 装新的
```

因为 xipfs 不支持追加/覆写。我们**目前连"可靠的传文件"都没有**
（[实测记录](../NuttX_ELF热加载_实测.md) §9.6：`dd` 没有校验，36 字节传成 35 字节；
`rz` 注册了但主机没 `sz`）。

### 2.5 所以"半成品"的准确含义

| 层 | 状态 |
|---|---|
| xipfs 文件系统 | ✅ 完整、有掉电安全、有 fault injection 测试钩子 |
| ELF 重定位与段分配 | ✅ 完整（7,082 行 `libs/libc/elf/`） |
| XIP 取指 | ✅ 已验证（`elf` 示例那条路） |
| **通用入口（nsh 敲路径就跑）** | ❌ **ENOMEM** |
| 全量内核符号表导出 | ⚠️ 能生成，但一用就失败 |
| **可靠的传文件链路** | ❌ 无（`dd` 不可靠，rz/sz 没齐） |

**前四层是 NuttX 的，后两层是我们的坑。** 诚实地说：NuttX 给了一套完整的
**机械件**，但"装上一个应用"这个端到端动作，在 RP2350 上没人跑通过。

---

## 三、NSH 的"Linux 开发体验"有对手吗

先说 NSH 到底提供了什么（全部实测）。

### 3.1 NSH 的体量

`apps/nshlib/`，38 个 `.c`，**106 个内建命令**：

```
文件       ls cat cp mv rm mkdir rmdir ln readlink chmod chown truncate
           df mount umount mkfatfs mksmartfs mkfifo mkrd losetup du cmp
           cp 基名 dirname basename source
进程       ps pidof kill pkill sleep usleep top free memdump uptime
           exec wait watch break
网络       ifconfig ifup ifdown get put wget nslookup arp route addroute delroute
           ping telnetd(可选)
系统       uname ulimit date time timedatectl dmesg irqinfo irq_affinity
           shutdown poweroff reboot reset_cause switchboot boot pmconfig
           rpmsg rptun virtio vhost chroot
用户       useradd userdel passwd su id whoami
调试       xd hexdump md5 base64encode base64decode urlencode urldecode
           printf test lbracket
模块       insmod rmmod lsmod
脚本       alias unalias env set unset export
```

外加：`> >> 2> 2>>` 重定向、`|` 管道（需 `CONFIG_NSH_PIPELINE` + `PIPES`）、
`while/until/if-then-else` 脚本、`&` 后台、history、wildcard。

底层是 **31 个文件系统**（`fs/`）：`fat littlefs nxffs romfs smartfs spiffs
tmpfs unionfs zipfs cromfs mnemofs v9fs nfs hostfs rpmsgfs procfs xipfs`
+ `mmap/mqueue/socket/shm`。

加 **7,082 行 `libs/libc/elf/`**、`dlfcn`、`posix_spawn`、`pthread`、`aio`、
54 个 libc 子目录。

### 3.2 逐个对手核

#### Zephyr Shell（17,230★，最大对手）

`subsys/shell/` 21 个文件，`shell_cmds.c` 里 **21 个 `SHELL_CMD`**。

- 有 history、wildcard、VT100、远程传输（`shell_remote.c`）
- **没有 `ls/cat/cp` 这类文件命令** —— 那些在 `subsys/fs` 里，shell 本身不管
- **没有管道、没有重定向**（全文搜 `pipe` / `>` 只命中 metakeys 和 help 文本）

Zephyr 的 shell 是"调参台"：`shell> kernel threads`、`device list`。
**它不是 Unix 命令行。** 这是设计取向不同，不是缺陷——但如果要的是
"Linux 开发体验"，它给不了。

#### RT-Thread MSH/FINSH

`components/finsh/`。有 history（5 行）、`MSH_CMD_EXPORT` 注册机制。
`msh_file.c` 里 **搜不到 `pipe`/`>`/`redirect`**。

命令数量靠 `MSH_CMD_EXPORT` 分散在各包，不像 NSH 那么集中。
`ls`/`cat` 在 `dfs` 的 `posix` 兼容层里。功能上介于 Zephyr 和 NSH 之间。

#### UbiQOS（1★，但最接近）

README 原文：

> **Shell**: arguments, pipes, redirection with `>` and `>>`, and `&`

外加 `sshd`、`httpd`、`netcon`（shell over TCP）、`fetch`（带证书校验的 TLS 客户端）、
FAT32 长文件名、POSIX 风格 fd、`ls cat cp mv rm ps kill`、约 90 个模块、
`mcpd` 把板子上的程序通过 MCP 暴露给 AI agent。

**这是唯一在"Linux 开发体验"上也追平 NuttX 的项目**，而且它的模块系统比 NuttX 的
binfmt 更完整（见 [NuttX热加载的竞争对手.md](NuttX热加载的竞争对手.md) §2）。

问题还是那两条：1 星、一个人、framebuffer 坏着。

#### Embox（1,606★）

**"use Linux software without Linux"** —— 定位就是"在 MCU 上跑 Linux 软件"。
实测成就：STM32F7 上跑 PJSIP、Qt、OpenCV、Dropbear sshd、Quake3、
Python/Lua/Ruby/JS/Lisp/Java 解释器。

`src/cmds/` 里 33 个目录，包括 `forkexec`、`load_app`、`module`、`readelf`、`gdbserver`。
文件系统 FAT/ext2/3/4。POSIX 兼容。

架构支持面很宽（aarch64/arm/mips/ppc/riscv/sparc/x86…），但
**`templates/riscv/` 只有 `minimal qemu sifive_e sifive_u smp test` —— 没有 RP2350**。
`src/compat/posix` 里也没有 `dlfcn`。

**它是"在带外部 RAM 的 MCU 上跑 Linux 软件"的强者，不是"小 SRAM MCU 上的
Linux 体验"**。520 KB + 无 PSRAM 的 RP2350A 装不下 Qt/OpenCV 那一套。

#### FRANK OS（265★）

RP2350B 上的 Windows 95 风格桌面。有终端、文件管理器、14 个内建应用、
ELF 应用从 SD 加载。**但这是 GUI 优先，不是命令行优先**：`/fos/` 扫出应用图标
放桌面，shell 是次要入口。

#### MiniOS-ESP（168★）

ESP32 上的 Unix-like shell：文件管理、网络、NTP、计算器、主题、屏保。
"Unix-like command aliases for familiar shell experience"。
但只 ESP32 + SPIFFS，没有 FAT/xipfs 那种 fs 深度，也没有模块系统。

#### letter-shell（1,949★）/ microrl（297★）

轻量 CLI 库，不是 OS。给裸机加命令行用，没有文件系统、没有进程。

### 3.3 结论表

| 项目 | 命令数 | 重定向 | 管道 | 脚本 | FS 种类 | 模块/ELF | RP2350 |
|---|---|---|---|---|---|---|---|
| **NuttX NSH** | **106** | ✅ `> >> 2>` | ✅ | ✅ while/if | **31** | ⚠️ 半通 | ✅ |
| Zephyr shell | 21 | ❌ | ❌ | ❌ | 少量 | ✅ LLEXT | ✅ |
| RT-Thread MSH | 分散 | ❌ | ❌ | ⚠️ | 中 | ❌ 要 MMU | ⚠️ BSP 薄 |
| UbiQOS | ~90 模块 | ✅ | ✅ | ⚠️ | FAT32 | ✅✅ | ✅ |
| Embox | 33 组 | ⚠️ | ⚠️ | ✅ | FAT/ext | ✅ | ❌ |
| FRANK OS | GUI 优先 | — | — | — | FAT | ✅ PSRAM | ✅ RP2350B |
| MiniOS-ESP | 中 | ❌ | ❌ | ❌ | SPIFFS | ❌ | ❌ |
| Aster | 自定义 | — | — | — | FAT | ✅ WASM | ❌ ESP32 |

**"Linux 开发体验"这一项，NuttX 第一，UbiQOS 第二，其他都不是同一类东西。**

---

## 四、三件事连起来看

1. **原地执行**是 NuttX 最稀缺的能力：它的价值不在"快"，在于
   **模块不占 RAM**。520 KB 的 RP2350A 上这是唯一能装下多个应用的方案。
2. **热加载半成品**不是因为设计错，是因为它依赖四个独立子系统
   （xipfs / libelf / binfmt / 符号表）同时对上，而 RP2350 这条路没人跑通过。
   缺口在"通用入口 + 全量符号表 + 可靠传输"三处。
3. **NSH 的开发体验没有对手**——但这句话有一半功劳属于 `libs/libc`（54 个目录）
   和 31 个文件系统，不只是 `nshlib` 自己。想复刻这个体验，等于要把
   NuttX 的 VFS + libc + 106 个命令一起搬过来。

**所以"要不要 NuttX"这个问题的真实形状是：**
你要的是 NSH 那套开发体验吗？如果是，没有替代品，只能接受它的体量。
你要的是"模块原地执行"，那 ubiqos 值得读，但只有 1 星。
你要的是"业务热加载 + 实时域"，Aster 证明了 WASM 那条路，但实时仍要自己写。
