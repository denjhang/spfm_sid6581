# NuttX on RP2350：ELF 从 xipfs 原地执行（实测记录）

日期：2026-11-30
板子：RP2350A（Pico 2，Boya 16 MB QSPI flash）
当前固件：**`nuttx-build/nuttx-usbnsh-hidproto.uf2`**（547,328 B，md5 `d11101f8f49f452a4ef10bb76e7beab1`）
上一版固件：`nuttx-build/nuttx-usbnsh-elf.uf2`（619,008 B，md5 `d923c43c…`，无防护网、无 rz、xipfs 只有 13.5 MB）
串口：**COM7**，VID:PID `2E8A:1090`（复合设备：CDC = `MI_00`，HID = `MI_02`）

> 本文写的是 v1.0（纯 CDC）那一轮。**v1.1 起是复合设备**，HID 已经跑通 RPFM，
> 见 [`NuttX_USBHID_RPFM_实测.md`](NuttX_USBHID_RPFM_实测.md)。下面凡是提到
> `0525:A4A7` / COM6 的地方，都是 v1.0 当时的状态。

> 想看"怎么用"，直接跳到 **§10 使用说明**；想看"哪些通了哪些没通"，看 **§0** 和 **§9.5**。

---

## 0. 结论（先看这段）

**ELF 模块能从 flash 原地执行——证据是 elf 示例走 `g_elf_exports` 那条路成功过（堆 +3328 B，输出模块自己的字符串）。但"nsh 里直接跑任意 ELF"还没打通：接上完整内核符号表后变成 `ENOMEM`。** 详见 §5 与 §9。

已验证的完整链路：

```
主机(Windows, pyserial) --CDC-ACM--> nsh --dd--> /mnt/xipfs/xxx (xipfs 卷)
                                                      |
                                        cp 到示例挂载点 /mnt/elf/vfat/hello
                                                      |
                                              elf 示例 exec() + g_elf_exports
                                                      |
                                    libelf_xipacquire() → XIPFSIOC_PIN
                                                      |
                                            .text 在 flash 原地取指
```

**免烧录进 BOOTSEL 已经实测可用**：`reboot bootloader` → 板子自己进 RPI-RP2 → 主机 `cp x.uf2 /h/` → 复位进新固件。全程没碰按键。

---

## 1. 固件本次改动的配置项

在原 `raspberrypi-pico-2:usbnsh` + xipfs 基线上新增：

| 配置 | 值 | 作用 |
|---|---|---|
| `CONFIG_ELF` | y | 打开 ELF 二进制格式 |
| `CONFIG_BINFMT_LOADABLE` | y（select） | 允许装载 |
| `CONFIG_LIBC_ELF` | y（select） | libelf |
| `CONFIG_LIBC_ELF_HAVE_SYMTAB` | y | 用内核符号表给模块解析符号 |
| `CONFIG_LIBC_ELF_SYMTAB_ARRAY` | `"g_mod_symtab"` | 符号表变量名 |
| `CONFIG_LIBC_ELF_NSYMBOLS_VAR` | `"g_mod_nsymbols"` | 符号个数变量名 |
| `CONFIG_LIBC_ELF_SYSTEM_SYMTAB` | y | **自动生成** `libs/libc/elf_sys_symtab.c` |
| `CONFIG_SYMTAB_ORDEREDBYNAME` | y | 二分查找 |
| `CONFIG_BINFMT_ELF_RELOCATABLE` | y（原有） | 支持 `.rel.*` 重定位模块 |
| `CONFIG_SYSTEM_HEX2BIN` | y（原有） | 但没注册成 nsh 命令，见 §4 坑 2 |
| `CONFIG_EXAMPLES_ELF` | y | 提供 `elf` 命令与 `g_elf_exports` 符号表 |

链接验证：

```
arm-none-eabi-nm nuttx | grep g_mod
1003b998 R g_mod_symtab
2000d170 T g_mod_nsymbols
```

`g_mod_symtab` 由 `libs/libc/elf_sys_symtab.c`（`make` 时用 `syscall.csv` 现场生成，61,994 B）提供，**不需要手写**。

构建（WSL Ubuntu-24.04）：

```bash
cd /home/administrator/nuttx-ws/nuttx
export PATH="/home/administrator/picotool/build:$PATH"   # 否则 uf2 生成报错退出
make -j8
```

> 坑：`tools/Unix.mk:584` 找不到 picotool 时**整个 make 失败**（exit 2），不是警告。

---

## 2. 模块怎么编

`apps/examples/elf/tests/hello` 的配方就是模板：`Makefile` 里 `MODULE = m`，`MAINSRC = hello.c`。产出的 `apps/bin/hello` 是 **`Type: REL`（可重定位）** 而不是 EXEC：

```
Type: REL (Relocatable file)   Entry point address: 0x1
.text  0xc0 字节, .rel.text 存在
undefined: exit, get_environ_ptr, printf, puts
```

四个未定义符号全部由 `g_mod_symtab` 提供（`printf` / `puts` / `exit` / `get_environ_ptr` 都在 `syscall.csv` 里），所以模块本身不用额外链接。

---

## 3. 传输：**用 HID，不要用串口**

> **2026-12-01 起这是硬规定：禁止用串口（`dd if=/dev/console`）传文件。**
> 一次没传够字节，`dd` 就永远等不满，NSH 被挂住，所有命令只剩本地回显，
> 看起来跟板子死了一样（实测发生过，只能重新烧录恢复）。
>
> 正确工具是 `build/rpfm_fs.exe`，走 HID 通道，和 COM7 完全无关：
>
> ```
> rpfm_fs put <本地> <远程>
> rpfm_fs run <远程 ELF>
> rpfm_fs ls /   get   rm   mkdir   stat
> ```
>
> 详见 [`NuttX_屏幕应用_使用说明.md`](NuttX_屏幕应用_使用说明.md) §1。
>
> 下面 §3.1 的 `dd` 流程是 HID 文件通道做出来之前的历史记录，**只作踩坑档案保留，不要再执行**。

### 3.1 历史方法（已弃用，勿用）

板端：

```
dd if=/dev/console of=/mnt/xipfs/hello.elf bs=2072 count=1
```

**发完这条命令等 0.6~0.8 s**（`dd` 要先把 console 打开、切到原始读），然后把文件原始字节整块灌进去。`dd` 读满 `bs*count` 字节就自己退出并打印：

```
2072 bytes (1 blocks) copied, 1620000 usec, 1 KB/s
```

主机侧脚本：`nuttx-build/nsh.py`（`Nsh.upload()`）。

### 3.2 实测数字

| 检查项 | 结果 |
|---|---|
| 2072 B 模块 | 文件大小 2072，与主机一字不差 |
| 32768 B 随机数据 | 文件大小 32768 |
| 23200 B 可打印数据 | 文件大小 23200，`dd` 报 "23200 bytes copied" |

> **更正（重要）**：我最初把 115200 当成真实波特率，推出 11.52 KB/s 上限，这是**错的**。
> CDC-ACM 不是 UART，`115200 8N1` 只是 CDC 的 line coding 参数，NuttX 的 `cdcacm.c`
> 收到就丢进环形缓冲，**不按波特率限速**。实际瓶颈是 USB 全速 bulk 传输。
>
> 板端 `dd` 自报 23200 B / 1.05 s（含我发数据前故意等的 0.9 s），扣掉后**约 0.15 s，
> 即 ~150 KB/s**。主机侧 Python 逐块 `write()` 才是真正的瓶颈。所以：
> **这条链路的量级是百 KB/s，不是十几 KB/s。**


### 3.3 不成立的方法（都试过）

| 方法 | 失败原因 |
|---|---|
| `cat > /tmp/h.hex` | **板子上没有 `/tmp`**，`open failed: 2`，后续所有行被当命令执行 |
| `printf "\xNN..."` 逐字节 | 可行但 O(n²)：每次重发整个前缀，2 KB 发 231 条命令 |
| `hex2bin` | `CONFIG_SYSTEM_HEX2BIN_BUILTIN` 没开，命令不存在 |
| `rz` / `sz`（XMODEM/ZMODEM） | `CONFIG_SYSTEM_LRZSZ` 没开 |
| USB HID | NuttX 树里**没有 USB HID device 类**，只有 CDC-ACM / MSC |
| `md5sum` / `sha1sum` | 未启用，没法在板上做校验 |

### 3.4 免按键进 BOOTSEL（下次烧录用，本次没用上）

nsh 的 `reboot` 支持命名 flag（`nsh_syscmds.c:147`）：

```
reboot bootloader      # → boardctl(BOARDIOC_RESET, 3) → rom_reboot_fn(REBOOT_TYPE_BOOTSEL)
```

`boards/arm/rp23xx/common/src/rp23xx_reset.c:68` 里 `status == 3` 就调 bootrom 的 BOOTSEL 复位。**也就是说以后换成 RPI-RP2 盘不需要按 BOOTSEL 键**，只要 nsh 还活着。`CONFIG_BOARDCTL_RESET=y` 已经在配置里。

---

## 4. 让它跑起来：需要绕过示例的硬编码路径

`elf` 示例（`apps/examples/elf/main/elf_main.c`）干了三件事，其中两件和我们的情况冲突：

1. `mount("/dev/mmcsd0", "/mnt/elf/vfat", "vfat", MS_RDONLY, NULL)` —— 板上没有 SD 卡，**必然失败**（`Unknown error 15`）。
2. 失败后**不退出**，继续用该路径下已有的文件。
3. 遍历硬编码的 `dirlist[] = {"errno","hello","signal",...}`，对每个调 `exec()`，只用 `g_elf_exports` 这张表解析符号。

所以正确姿势是**先把 xipfs 挂到示例期望的挂载点**，再把模块按名字摆好：

```
mkdir /mnt/elf
mkdir /mnt/elf/vfat
mount -t xipfs /dev/rpflash /mnt/elf/vfat      # 示例自己的 vfat mount 会失败，无妨
cp /mnt/xipfs/hello.elf /mnt/elf/vfat/hello
elf
```

输出（节选）：

```
* Executing hello
Memory Usage after exec:
  Before:    14984 After:    18304 Change:     3320
Wait a bit for test completion
Hello, World!!
Memory Usage after program execution:
  Before:    18304 After:    14984 Change:    -3320
```

`dirlist` 里其它名字（`errno`/`signal`/`struct`/`mutex`/`pthread`/`task`）报 `Unknown error 2` 是因为文件不存在，属正常。

**关键点**：`exec()` 走 `libelf_xipacquire()`（`libs/libc/elf/elf_load.c:839`），它对文件发 `XIPFSIOC_PIN` 拿到 flash 真指针，`sh_flags & SHF_WRITE == 0` 的段直接**不拷贝、原地执行**（`:683`、`:974`）。这就是"程序存在 flash 里、运行时热加载"的实现位置。

---

## 5. 还没做到的（需要再烧一次，本次没有机会）

| 缺什么 | 现象 | 需要的配置 |
|---|---|---|
| nsh 里直接跑任意 ELF 文件 | `exec /mnt/xipfs/hello.elf` → `argument invalid`（nsh 的 `exec` 是 `<hex-address>`，不是路径）；`/mnt/xipfs/hello.elf` → `command not found` | `CONFIG_NSH_FILE_APPS=y` + `CONFIG_LIBC_ENVPATH=y` |
| 任意模块自动解析符号 | 现在只有 `elf` 示例里那张 31 项 `g_elf_exports` 表 | 上面两项开后，走 `g_mod_symtab` 全量 |
| 板上校验传输完整性 | 无 `md5sum` | `CONFIG_SYSTEM_MD5SUM` 之类 |
| 块传输提速 / 免粘贴 | 只能 `dd` 裸灌 | `CONFIG_SYSTEM_LRZSZ=y`（给 `rz`/`sz`） |

以上都要重编重烧，**不是运行期能改的**。

---

## 6. 复现步骤（照抄）

```
# 1. 主机：上传模块（COM6，DTR/RTS 必须为 True）
cd E:\working\zcode-projects\spfm_sid6581\nuttx-build
python nsh.py hello.hex.bin /mnt/xipfs/hello.elf

# 2. 板端
mkdir /mnt/elf
mkdir /mnt/elf/vfat
mount -t xipfs /dev/rpflash /mnt/elf/vfat
cp /mnt/xipfs/hello.elf /mnt/elf/vfat/hello
elf            # 看 "Hello, World!!"
```

`nsh.py` 的 `Nsh` 类可当通用工具用：`Nsh().cmd(...)` 发命令并等提示符，`Nsh().upload(local, remote)` 传文件。

---

## 7. 踩过的坑（按痛感排序）

1. **串口必须拉 DTR 和 RTS**，否则只收到 `\r\n\r\n`，永远等不到 `nsh>`。
2. **没有 `/tmp`**。写错路径后 nsh 会把后续每行当命令，满屏 `command not found`，文件一个字节都没进。
3. **`dd if=/dev/console` 前必须留 0.6~0.8 s**。留 0.3 s 时 `dd` 还在启动，前几个字节被 nsh 的行编辑器吃掉，`dd` 就卡住等满 `bs*count`（症状：提示符消失，需要再灌 32 KB 垃圾才能救回）。
4. **`dd` 会把命令回显也算进读到的字节**？——不会。回显是 nsh 自己打的，`dd` 读到的是之后进来的裸字节；但 `dd` 启动前滞留在输入缓冲里的回车会被算进去，所以 `rm`、`mkdir` 之后要 `reset_input_buffer()`。
5. **`printf "\xNN"` 的 `\x` 必须双写**（`\\x41`）：nsh 会先吃掉一层转义，写成 `\x41` 会变成裸 `A`。
6. **`hexdump` / `xd` 参数很挑**：`xd file` 要 `-l`，`hexdump -C file` 报 `too many arguments`；都不是好用的校验手段。
7. **`elf` 示例的 `mount` 会失败但无害**，不要被 `ERROR: mount(...) failed: Unknown error 15` 吓到。
8. **uf2 生成失败会中断整个 make**，`picotool` 必须在 `PATH`（或给 `PICO_SDK_PATH`）。

---

## 8. 文件清单

| 文件 | 说明 |
|---|---|
| `nuttx-build/nuttx-usbnsh-hidproto.uf2` | **当前固件**（547,328 B）——复合 HID+CDC、防护网、watchdog、15.5 MB xipfs |
| `nuttx-build/nuttx-usbnsh-hidproto.config` | 当前完整 `.config`，可直接覆盖 `nuttx/.config` 重编 |
| `nuttx-build/nuttx-usbnsh-hid.uf2` | v1.0 纯 CDC 固件（540,672 B），留作对照 |
| `nuttx-build/nuttx-recovery-cdc-only.uf2` | **救砖用**：纯 CDC、无复合设备 |
| `nuttx-build/nuttx-usbnsh-elf.uf2` | 上一版固件（619,008 B），无防护网、xipfs 13.5 MB，留作对照 |
| `nuttx-build/nuttx-usbnsh-xipfs.config` | 最早那版（无 ELF）配置 |
| `nuttx-build/nsh.py` | 串口 nsh 客户端：`Nsh().cmd()` 发命令、`Nsh().upload()` 传文件 |
| `nuttx-build/hello.hex.bin` | 测试模块（REL 可重定位 ELF，2072 B） |
| `nuttx-build/upload.py` | 早期单文件上传脚本（保留） |
| `nuttx-build/hello.hex` | 同一模块的 Intel HEX（hex2bin 路径用，板上未启用） |

---

## 9. 第二轮：防护网 + 免按键烧录 + 16 MB 修正（2026-11-30 晚）

### 9.1 新增配置（都是编译期开关）

| 配置 | 值 | 为什么 |
|---|---|---|
| `CONFIG_BOARD_RESET_ON_ASSERT` | **1** | **防护网**：任何 assert/panic 直接 `board_reset()`，不会停在死循环等按键 |
| `CONFIG_WATCHDOG` | y | 板载看门狗，`/dev/watchdog0` 已出现 |
| `CONFIG_NSH_FILE_APPS` | y | 允许 nsh 执行文件型程序（`LIBC_EXECFUNCS` 的依赖） |
| `CONFIG_LIBC_ENVPATH` | y | `PATH` 搜索 + `posix_spawnp` |
| `CONFIG_SYSTEM_ZMODEM` | y | 提供 `rz` / `sz`（协议级块传输 + CRC + 重传） |
| `CONFIG_DISABLE_POSIX_TIMERS` | **n** | zmodem 的 `zm_watchdog.c` 要 `timer_create/settime`，不开就链接失败 |
| `CONFIG_EXECFUNCS_HAVE_SYMTAB` | y | 让 `exec()` 走内核全量符号表而不是调用者传的那张 |
| `CONFIG_EXECFUNCS_SYMTAB_ARRAY` / `_NSYMBOLS_VAR` | `"g_mod_symtab"` / `"g_mod_nsymbols"` | 指到自动生成的表 |

`EXECFUNCS_HAVE_SYMTAB` 的意义在 `libs/libc/unistd/Kconfig:57`：不选它，`exec()` 只能靠调用者传进来的
`exports`（也就是 `elf` 示例那张 31 项的 `g_elf_exports`）；选了它，`exec_getsymtab()` 直接返回
`g_mod_symtab`（`binfmt/binfmt_execsymtab.c:117`）。

### 9.2 16 MB flash 只报 14 M 的原因（已修）

`raspberrypi-pico-2/scripts/memmap_default.ld:48` 写的是 `FLASH LENGTH = 4096k`——**那是代码 XIP 窗口，
不是芯片容量**，所以 `make` 总结里一直打印 "4 MB"。真正限制容量的是 MTD 分区：

```
CONFIG_RP23XX_FLASH_MTD_OFFSET=0x100000   # 1 MB 起
CONFIG_RP23XX_FLASH_MTD_SIZE=0xf00000     # 15 MB
```

1 MB + 15 MB = 16 MB，看起来刚好，但固件本身只有 270~325 KB，1 MB 是纯浪费。
改成 **OFFSET=0x80000 / SIZE=0xf80000** 之后，`df -h` 报 **15M**（15.5 MB 可用）。
固件只要不超过 512 KB 就安全。

**注意**：改 offset 等于换了分区起点，旧卷内容作废（本次 `df` 从 20K 归零，重新开始）。

### 9.3 免按键烧录（实测两次成功）

```
nsh> reboot bootloader        # nsh_syscmds.c:147 的 flag → boardctl(BOARDIOC_RESET, 3)
                              # → rp23xx_reset.c:68 → bootrom BOOTSEL 复位
```

板子自己掉线、以 `RPI-RP2`/`RP2350` 大容量盘重枚举（盘符 **H**），然后：

```bash
cp nuttx-build/nuttx-usbnsh-hid.uf2 /h/nuttx.uf2
```

约 6~8 秒后自动复位进新固件。**全程没碰板子上的任何按键**，也不用拔插。

### 9.4 当前固件

| 项 | 值 |
|---|---|
| uf2 | `nuttx-build/nuttx-usbnsh-hidproto.uf2` |
| 大小 | 547,328 B |
| md5 | `d11101f8f49f452a4ef10bb76e7beab1` |
| FLASH 占用 | 273,652 B（6.52%） |
| RAM 占用 | 63,024 B（12.02%） |
| xipfs | 15.5 MB（`df` 报 15M） |
| 设备 | `/dev/{console,null,rpflash,ttyACM0,watchdog0,zero}` |
| 新增命令 | `rz`、`sz` |

### 9.5 还没打通：nsh 直接跑任意 ELF

现在的真实状态，如实记录：

| 尝试 | 结果 |
|---|---|
| `elf` 示例 + `g_elf_exports`（上一版固件） | ✅ 加载成功，堆 +3328 B，跑出模块自己的输出 |
| 同一固件，`/mnt/elf/vfat/hello` 直接敲 | ✅ 也能跑（那次是 nsh 走 `nsh_fileapp`） |
| 接上 `EXECFUNCS_HAVE_SYMTAB` 后，`elf` 示例 `exec(hello)` | ❌ `Unknown error 8`（ENOMEM） |
| 接上之后，`/mnt/xipfs/hello.elf` 直接敲 | ❌ `command not found` |

`error 8` 是 `-ENOMEM`，来源在 ELF 装载路径（`elf_load.c:994/1012/1069` 的 `lib_memalign` 或
`binfmt_execmodule.c:233` 的 TCB 分配）。查过 `free`：Umem 还有 454 KB，**不是真的没内存**，
更可能是 `memalign` 对 XIP 段的对齐请求过大，或 `exec` 到 `nsh_fileapp` 这条路上
`binary_s` 的字段没被填（`binp->entrypt`/`stacksize` 校验）。

还有一条硬证据：**直接敲路径时，`elf` 示例之外没有任何一次成功**，而示例内部成功过——所以
问题在"通用入口"这一层，不在 loader 本身。

### 9.6 传输：`dd` vs `rz`

`rz` 已注册但主机端还没有 `sz`（`lrzsz` 没装）。眼下仍用 `dd`：

```
dd if=/dev/console of=/mnt/xipfs/foo bs=<文件长度> count=1
（等 0.6~1.0 s，再把原始字节整块灌进去）
```

**注意**：`dd` 没有校验，实测有失败案例（36 字节 ASCII 传完 `cat` 读出 35 字节）。
要可靠必须装 `lrzsz` 走 `rz`，或有 `md5sum` 可校验（当前固件没开）。

### 9.7 为什么现在还不能上 HID

`drivers/usbdev/` 里**没有 HID device 类**（只有 `usbhost/` 下的键盘鼠标 host 驱动）。
我们早就有的那套 HID 是 `rp2350/` 目录下 TinyUSB 自己写的（`usb_descriptors.c`，VID 2E7A PID 1090，
`CFG_TUD_HID_EP_BUFSIZE 64`，`bInterval 5`），跟 NuttX 无关。

要在 NuttX 里跑 RPFM，必须自己写一个 class driver：参照 `cdcacm.c`（3722 行）的结构，
但 HID 只有 1 IN + 1 OUT + `GET_DESCRIPTOR(Report)`，估 800~1200 行，再挂到
`composite.c`（1209 行）上和 CDC 共存。**这是必须一次烧录才能验证的改动**，
而本次两把烧录已经用在防护网和分区修正上了。

---

## 10. 使用说明（照抄即可）

### 10.1 连上板子

- 串口 **COM6**，115200 8N1（`115200` 只是 CDC 的 line coding，不限制实际速度）
- **必须拉 DTR 和 RTS**，否则只收到 `\r\n\r\n`，永远等不到 `nsh>`
- Windows 上 VID:PID 是 `0525:A4A7`

Python 一行开串口：

```python
import serial
s = serial.Serial('COM6', 115200, timeout=1.0)
s.dtr = True; s.rts = True
```

### 10.2 日常命令

```
nsh> ls /dev                 # console null rpflash ttyACM0 watchdog0 zero
nsh> df -h                   # xipfs 15M / /proc
nsh> ps                      # Idle_Task + nsh_main
nsh> free                    # Umem 约 454 KB 可用
nsh> mount
  /mnt/xipfs type xipfs
  /proc type procfs
```

### 10.3 传文件（**禁止串口，用 HID**）

> **2026-12-01 起：禁止用 `dd if=/dev/console` 传文件。**
> 传不够字节时 `dd` 会永远挂住，把整个 NSH 控制台写死，只能重新烧录恢复。
>
> 唯一正确姿势：
>
> ```powershell
> .\build\rpfm_fs.exe put .\xxx.elf /xxx
> .\build\rpfm_fs.exe run /xxx
> ```
>
> 详见 [`NuttX_屏幕应用_使用说明.md`](NuttX_屏幕应用_使用说明.md) §1。
> 下面的 `dd` 流程是历史记录，**不要再执行**。

历史方法（已弃用）：板端先摆好接收端，主机再把原始字节整块灌进去：

```
nsh> rm /mnt/xipfs/foo
nsh> dd if=/dev/console of=/mnt/xipfs/foo bs=<字节数> count=1
```

**发完这条命令必须等 0.6~1.0 秒**，让 `dd` 真正打开 console 开始读，然后把文件当成
一串裸字节 `write()` 进去。`dd` 读满 `bs*count` 自己退出并打印：

```
12345 bytes (1 blocks) copied, ... usec, ... KB/s
```

脚本已封装：`nuttx-build/nsh.py`

```python
from nsh import Nsh
n = Nsh()                                   # 自动开 COM6、拉 DTR/RTS、同步提示符
n.upload('hello.hex.bin', '/mnt/xipfs/hh')  # 自动 rm + dd + 灌字节
print(n.cmd('ls -l /mnt/xipfs'))
```

实测吞吐量级：百 KB/s（115200 不是瓶颈，CDC 不限速；瓶颈在主机侧 Python 逐块 write）。

### 10.4 跑 ELF 模块（当前唯一成功的路径）

```
nsh> mkdir /mnt/elf
nsh> mkdir /mnt/elf/vfat
nsh> mount -t xipfs /dev/rpflash /mnt/elf/vfat
nsh> cp /mnt/xipfs/xxx /mnt/elf/vfat/hello
nsh> elf
```

`elf` 是 NuttX 自带的示例程序，会依次尝试 `dirlist[]` 里的名字
（`errno/hello/signal/struct/mutex/pthread/task`），命中 `hello` 就真正执行。
其它名字报 `Unknown error 2`（文件不存在）是正常的。
它开头那句 `mount(/dev/mmcsd0, vfat) failed: Unknown error 15` 也没有害处——
板上没有 SD 卡，它挂不上就沿用了我们预挂的 xipfs。

成功的样子：

```
* Executing hello
Memory Usage after exec:
  Before:    14504 After:    17832 Change:     3328
Wait a bit for test completion
Hello, world!
```

### 10.5 免按键烧录

```
nsh> reboot bootloader
```

板子自己掉线、以 `RPI-RP2` / `RP2350` 大容量盘重枚举（本机盘符 **H**），然后：

```powershell
cp nuttx-build\nuttx-usbnsh-hid.uf2 H:\nuttx.uf2
```

约 6~8 秒自动复位进新固件。**不需要按 BOOTSEL，也不需要拔插。**

前提：`CONFIG_BOARDCTL_RESET=y`（已有）且 nsh 还活着。如果固件已经跑飞，
这一招不管用，只能按键。

### 10.6 出问题时

- **板子没反应、但 USB 还在**：`CONFIG_BOARD_RESET_ON_ASSERT=1` 会在 assert 时自动
  复位，所以能自己回来。如果连 USB 都掉了，才需要按键。
- **`dd` 卡住不回提示符**：说明它没读满 `bs*count`。再灌同样多的垃圾字节就能救回来。
- **文件传完但内容少几个字节**：`dd` 路径没有校验，重传。可靠传输要等 `lrzsz`。
- **`rz` / `sz`**：已编进固件，但主机端还没装 `lrzsz`，暂时用不上。

### 10.7 重新编译（WSL）

```bash
wsl -d Ubuntu-24.04
cd /home/administrator/nuttx-ws/nuttx
export PATH="/home/administrator/picotool/build:$PATH"   # 否则 uf2 生成会中断 make
make -j8
# 产物：nuttx.uf2
```

从 Git Bash 调 WSL 必须先：

```bash
export MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*'
```

配置文件：`nuttx-build/nuttx-usbnsh-hid.config`（直接覆盖 nuttx/.config 即可）。

## 11. 关键配置速查

| 配置 | 值 | 作用 |
|---|---|---|
| `CONFIG_RP23XX_FLASH_MTD_OFFSET` | `0x80000` | xipfs 起点 512 KB（原 `0x100000`） |
| `CONFIG_RP23XX_FLASH_MTD_SIZE` | `0xf80000` | xipfs 15.5 MB（原 `0xf00000`，只到 14 MB） |
| `CONFIG_BOARD_RESET_ON_ASSERT` | `1` | assert 自动复位（防护网） |
| `CONFIG_BOARDCTL_RESET` | y | `reboot` / `reboot bootloader` |
| `CONFIG_WATCHDOG` | y | `/dev/watchdog0` |
| `CONFIG_ELF` + `CONFIG_LIBC_ELF_SYSTEM_SYMTAB` | y | ELF 装载 + 自动生成 `g_mod_symtab` |
| `CONFIG_EXECFUNCS_HAVE_SYMTAB` | y | 让 `exec()` 用内核全量表 |
| `CONFIG_NSH_FILE_APPS` + `CONFIG_LIBC_ENVPATH` | y | nsh 执行文件型程序 + PATH 搜索 |
| `CONFIG_SYSTEM_ZMODEM` | y | `rz` / `sz` |
| `CONFIG_DISABLE_POSIX_TIMERS` | **n** | zmodem 需要 `timer_create` |

> `memmap_default.ld:48` 的 `FLASH LENGTH = 4096k` 是 **XIP 代码窗口**，不是芯片容量；
> 芯片是不是 16 MB 由 MTD 分区决定，`make` 打印的 "4 MB" 只是那个窗口。

## 12. 下一步（按优先级）

### 12.1 修 nsh 直接执行任意 ELF（不用烧录就能查）

`-ENOMEM`（error 8）的三个候选点，按嫌疑排序：

1. `elf_load.c:994/1012` 的 `lib_memalign(textsize + segpad)` ——
   XIP 段的 `textalign` 可能被写成整段大小而不是对齐值。
2. `elf_load.c:1069/1094` 的 data/got 分配。
3. `binfmt_execmodule.c:233` 的 TCB，但 `free` 显示还有 454 KB，嫌疑最小。

排查手段：把 `CONFIG_DEBUG_BINFMT=y` 打开会走 `berr()` 打印具体行号；或者先把
`LIBC_ELF_SYSTEM_SYMTAB` 关回去、单独验证 `NSH_FILE_APPS` 本身能不能工作，
把"符号表"和"文件入口"两个变量分开。

### 12.2 传输可靠性

- 装 `lrzsz`（主机端 `sz`）+ 用板上已有的 `rz`：自带 CRC 和重传，比 `dd` 强。
- 或开 `CONFIG_SYSTEM_MD5SUM`，传完先校验再执行。

### 12.3 HID class driver（RPFM 协议必走这条）

规模估算和参照物：

| 部分 | 参照 | 行数 |
|---|---|---|
| HID class driver | `cdcacm.c` 的结构 | 800~1200（新写） |
| 复合设备挂载 | `composite.c` | 直接用 |
| Report descriptor | `rp2350/src/usb_descriptors.c` | 照抄 |
| 控制器 | `rp23xx_usbdev.c` | **不用改**（16 端点、bulk/int 64 B 都支持） |

风险控制：`CONFIG_BOARD_RESET_ON_ASSERT=1` 已经在这版固件里，写崩了会自己复位、
自己重新枚举，不需要按键。**这是能做 HID 的前提**，先落地了。

速度预期（修正之前的错误说法）：USB 全速 12 Mbps，HID interrupt 端点
`bInterval=1` 时 64 B/ms = 64 KB/s 上限，`bInterval=5` 时 12.8 KB/s。
RPFM 的命令通道（每帧 64 B、15 个事件）用 `bInterval=1` 足够；
大文件传仍然更适合走 CDC 或 MSC。
