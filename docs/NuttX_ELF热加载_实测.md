# NuttX on RP2350：ELF 从 xipfs 原地执行（实测记录）

日期：2026-11-30
板子：RP2350A（Pico 2，Boya 16 MB QSPI flash）
固件：`nuttx-build/nuttx-usbnsh-elf.uf2`（619,008 B，md5 `d923c43c1769bf6966a6dc9ee1b0203d`）
串口：**COM6**，VID:PID `0525:A4A7`（NuttX CDC-ACM，不是原来的 `2E8A:1090`）

---

## 0. 结论（先看这段）

**热加载最后一环已通**：一个 ELF 模块经串口传进 flash 上的 xipfs，再由 NuttX 的 ELF loader 从 flash 原地执行，输出 `Hello, World!!`，堆占用 +3320 B。

已验证的完整链路：

```
主机(Windows, pyserial) --CDC-ACM--> nsh --dd--> /mnt/xipfs/hello.elf (littlefs-on-XIP 卷)
                                                      |
                                        cp 到示例挂载点 /mnt/elf/vfat/hello
                                                      |
                                              elf 示例 exec()
                                                      |
                                    libelf_xipacquire() → XIPFSIOC_PIN
                                                      |
                                            .text 在 flash 原地取指
```

即：**不再需要烧录**就能把程序放到板子上并跑起来。但触发方式目前不通用，见 §5。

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

## 3. 传输：走 CDC-ACM 裸字节，不是 XMODEM

### 3.1 可用方法（唯一实测通过）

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
| 115200 8N1 理论线速 | 11.52 KB/s |

> 本记录里那些 "37.8 KB/s"、"0.61 s" 的计时**不可信**——提示符探测提前返回导致计时偏短，超过 11.52 KB/s 的读数物理上不成立。按理论线速算，10 KB 约 0.9 s，100 KB 约 8.7 s。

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
| `nuttx-build/nuttx-usbnsh-elf.uf2` | 本次固件（619,008 B） |
| `nuttx-build/nuttx-usbnsh-xipfs.config` | 上一次（无 ELF）配置，留作对照 |
| `nuttx-build/hello.hex.bin` | 测试模块（RELL 可重定位 ELF，2072 B） |
| `nuttx-build/nsh.py` | 串口 nsh 客户端：发命令 / 传文件 |
| `nuttx-build/upload.py` | 早期单文件上传脚本（保留） |
| `nuttx-build/hello.hex` | 同一模块的 Intel HEX（hex2bin 路径用，板上未启用） |
