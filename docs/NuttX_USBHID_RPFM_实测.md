# NuttX USB HID 设备类（RPFM 协议）——实现与实测记录

日期：2026-11-30
板子：RP2350A（Pico 2，16 MB flash）
相关提交：`4d8aebd`

---

## 0. 一句话现状

**HID 类驱动写完了，能编译，也真的枚举成过 HID 设备（Windows 认成"符合 HID 标准的供应商定义设备"，VID/PID `2E8A:1090`）。但把它和 CDC 放进同一个复合设备时，配置描述符对不上，整块枚举失败，板子现在**不响应**，需要按一次 BOOTSEL 才能恢复。**

---

## 1. 为什么必须自己写

NuttX 的 `drivers/usbdev/` 里**没有 HID device 类**：

```
adb.c  cdcacm.c  cdcecm.c  cdcncm.c  composite.c  dfu.c  mtp.c
pl2303.c  rndis.c  usbmsc.c  uvc.c
```

`drivers/usbhost/` 下只有 `usbhost_hidkbd.c` / `usbhost_hidmouse.c`，那是**主机侧**。
"自带 HID"这个说法是错的——我们原来那套 HID 在 `rp2350/src/usb_descriptors.c` 里，
是 TinyUSB 自带的，跟 NuttX 无关。

---

## 2. 新增的三个文件

都是照 `cdcacm.c` 的结构写的（那是同类里最完整的样例，3722 行）。

| 文件 | 行数 | 职责 |
|---|---|---|
| `include/nuttx/usb/hiddev.h` | ~150 | 回调表 + 复合设备模板声明 |
| `drivers/usbdev/hiddev.c` | ~740 | 端点分配、EP0 SETUP、OUT 重装、上下行 |
| `drivers/usbdev/hiddev_desc.c` | ~230 | 接口 / HID / 端点 / 报表描述符 |
| `boards/arm/rp23xx/common/src/rp23xx_hidrpfm.c` | ~330 | RPFM 帧处理 |

### 2.1 报表描述符

34 字节，和 TinyUSB 的 `TUD_HID_REPORT_DESC_GENERIC_INOUT(64)` **逐字节一致**
（`pico-sdk/lib/tinyusb/src/class/hid/hid_device.h:465`）：

```
06 00 ff   Usage Page (Vendor 0xFF00)
09 01      Usage (0x01)
a1 01      Collection (Application)
09 02  15 00  26 ff 00  75 08  95 40  81 02    Input  64×8bit
09 03  15 00  26 ff 00  75 08  95 40  91 02    Output 64×8bit
c0         End Collection
```

**故意不带 Report ID**。这样 Windows 按 "report ID 0" 约定处理：`WriteFile`
送 65 字节、首字节 0 被剥掉，设备正好收到 64 字节帧。主机侧 `rpfm_link.c`
一行都不用改。

### 2.2 上行是"拉"不是"推"

主机用 `GET_REPORT(Input)` 走 EP0 取回复（`HidD_GetInputReport`），
中断 IN 端点保持空闲。好处是不存在"IN 管道被谁占着"的状态，
`hiddev.c` 里就没有第二条并发路径。

### 2.3 RPFM 帧处理（`rp23xx_hidrpfm.c`）

和 `rp2350/src/protocol.h` 完全同一套帧格式：

```
下行  [CMD, SEQ, LEN, payload..(60), CRC8]    64 字节
上行  [ACK, STATUS, BUF_LVL(2), TICK(4), ...] 64 字节
```

已实现：CRC8 校验（Dallas/Maxim 0x31，和固件同表）、SEQ 回显、
STATUS/BUF_LVL/TICK 上行、8192 条事件环、`CMD_SID_WRITE` / `CMD_SID_EVENTS`
解析、`CMD_PHI2` / `CMD_RESET` / `CMD_SID_START` / `CMD_SID_STOP` 状态机。

上行额外带两个诊断字（偏移 8..15）：**已接受的写次数**、**丢弃的事件数**，
这样没有示波器也能看出链路通没通。

**还没做的**：`bus_sink` / `sid_hw` 那套 11 根并行总线的 PIO 驱动。
NuttX 目前没有等价物，所以寄存器写只入队、计数、上报，不真的打到 SID 上。

---

## 3. 实测过程（两次烧录）

### 3.1 第一次：不开 IAD

配置：`USBDEV_COMPOSITE` + `CDCACM_COMPOSITE` + `USBHIDDEV_COMPOSITE`，
`COMPOSITE_IAD` **关**。

结果：**HID 成功**。

```
OK    | USB 输入设备                          | USB\VID_2E8A&PID_1090&MI_02
OK    | 符合 HID 标准的供应商定义设备          | HID\VID_2E8A&PID_1090&MI_02
OK    | USB Composite Device                  | USB\VID_2E8A&PID_1090
Error | USB 串行设备 (COM7)   FAILED_START    | USB\VID_2E8A&PID_1090&MI_00
Error | RPFM SPFM Controller  FAILED_INSTALL  | USB\VID_2E8A&PID_1090&MI_01
```

**这是 NuttX 的已知要求**：CDC 在复合设备里是**两个**接口（控制 + 数据），
不配 IAD，Windows 会把它们当成两个无关设备，`usbser` 绑不上，
控制接口 `FAILED_START`、数据接口（类 0x0A）`FAILED_INSTALL`。

**含义很重要**：HID 这一半是通的——描述符、端点、枚举全对。
坏的只是 CDC 那一半的 IAD。

### 3.2 第二次：开 IAD

加 `CONFIG_COMPOSITE_IAD=y` 重编重烧。

结果：**整块枚举失败**，Windows 只见一个
`未知 USB 设备(设备描述符请求失败)`（`VID_0000&PID_0002`，`CM_PROB_FAILED_POST_START`），
之后 30 秒内没有任何 `2E8A` 设备再出现。板子不再响应 COM 口。

---

## 4. 我判断的原因（未验证）

`COMPOSITE_IAD` 会让 `cdcacm_mkcfgdesc()` 在 CDC 段前面插一个 8 字节 IAD
（`cdcacm_desc.c:566`），并且 `length += sizeof(struct usb_iaddesc_s)` 也算进去了
（`:584`）。`composite_initialize()` 用
`devobj->compdesc.cfgdescsize` 累加出 `priv->cfgdescsize`（`composite.c:1072`），
而 `cfgdescsize` 来自 `cdcacm_mkcfgdesc(NULL, NULL, ...)` 的返回值——**理论上自洽**。

所以嫌疑按顺序：

1. **`devinfo->ninterfaces` 与 IAD 的 `nifs` 不一致**。CDC 报 2，HID 报 1，
   合计 3，配置描述符 `bNumInterfaces=3`。若 IAD 的 `nifs` 写成别的值，主机直接拒。
2. **HID 接口的 `iif`**。我写的是 `devinfo->strbase + 1`，而
   `composite_mkstrdesc()` 的匹配条件是 `id > strbase && id <= strbase + nstrings`
   （`composite.c:408`）。`nstrings = 1` 时刚好命中，但只要 CDC 的 `nstrings`
   把 `strbase` 推错一位，这个字符串索引就指向一个不存在的串，主机在
   `GET_DESCRIPTOR(String)` 阶段失败 → 整体枚举失败。
3. **端点号 9 / 10**。CDC 用 3/4/5，我放在 9/10。rp23xx 支持到 EP15，
   DPSRAM 也够（7 个 64 字节缓冲 = 448 B，池是 4 KB），但仍应确认
   `rp23xx_allocep()` 对 EP≥9 的 `used` 位图没有暗坑。

**最省事的验证办法**：把 HID 的 `iif` 临时改成 0（"没有接口名字符串"），
再烧一次。如果这样就枚举成功，原因就是第 2 条。

---

## 5. 现在的板子状态与恢复

**板子现在不枚举，必须按一次 BOOTSEL 键**（RPI-RP2 盘出现后）：

```powershell
cp nuttx-build\nuttx-recovery-cdc-only.uf2 H:\nuttx.uf2
```

或者回到上一个已发布的可用固件：

```powershell
cp nuttx-build\nuttx-usbnsh-hid.uf2 H:\nuttx.uf2
```

`nuttx-recovery-cdc-only.uf2` 是刚从同一个 NuttX 树编出来的纯 CDC 版本
（540,672 B，md5 `5b121c26cf33903c4a5be44f5fbe2e37`），
`CONFIG_USBDEV_COMPOSITE` / `CDCACM_COMPOSITE` / `USBHIDDEV*` / `COMPOSITE_IAD` 全关，
行为和 v1.0 那版一样。

**为什么这次免按键烧录不管用**：`reboot bootloader` 要靠 NSH 活着。
枚举失败意味着 CDC 控制台从来没起来，主机也就无从发送命令。
这是复合设备开发阶段的固有风险，不是 `reboot bootloader` 本身的问题。

> 教训：以后改 USB 描述符，先用"只有 HID、没有 CDC"的配置验证描述符本身，
> 再往复合设备里塞。单类设备坏了还有 HID 或 CDC 一条活路，复合设备坏了就是全黑。

---

## 6. 补丁怎么打

驱动不在仓库里（NuttX 树在 WSL 的 `/home/administrator/nuttx-ws`），
所以放了一套幂等的补丁脚本：

```
nuttx-build/nuttx-patch/
  include/nuttx/usb/hiddev.h
  drivers/usbdev/hiddev.c
  drivers/usbdev/hiddev_desc.c
  drivers/usbdev/Kconfig.hiddev
  boards/arm/rp23xx/common/src/rp23xx_hidrpfm.c

nuttx-build/apply_hiddev.sh        # 复制 + 注册 Make.defs/Kconfig + 挂 bringup
```

```bash
# 只打补丁
wsl -d Ubuntu-24.04 bash /mnt/e/.../nuttx-build/apply_hiddev.sh

# 打补丁并编译
wsl -d Ubuntu-24.04 bash /mnt/e/.../nuttx-build/apply_hiddev.sh --build
```

脚本对每一步都先 `grep` 再改，重复执行安全。

---

## 7. 编译期踩到的两个坑

1. **`HIDDEV_IFDESC_LEN` 未定义**——我把宏写在 `hiddev_desc.c` 里但漏了定义，
   编译器落在"未声明标识符"而不是"缺头文件"，容易误判成 include 问题。
2. **`MIN` 未定义**——`nuttx/clock.h` 里只有 `MIN_PER_HOUR`，真正的 `MIN`
   在 `sys/param.h`。`cdcacm.c` 能用是因为它间接包含了 `<sys/param.h>`。

---

## 8. 下一步（按顺序）

1. **恢复板子**：按 BOOTSEL，写 `nuttx-recovery-cdc-only.uf2`。
2. **单独验证 HID**：只开 `USBHIDDEV`（`USBDEV_COMPOSITE` 关），
   确认 Windows 里 HID 设备正常、`hidbench.exe` 能打开它。
   这一步不需要 CDC，也就没有 IAD 问题。
3. **再复合**：把 HID 的 `iif` 设为 0 重试；成功就说明是字符串索引，
   失败就往端点号 / IAD 长度上查。
4. **接 SID 总线**：把 `rp2350/src/sid_hw.c` + `bus_sink.c` + `phi2.pio` 移植成
   NuttX 的 PIO 驱动（`rp23xx_pio.c` 已存在，但要加 PIO 程序的装载接口），
   然后把 `rp23xx_hidrpfm.c` 里的入队改成真正的总线写。
5. **跑 `hidbench.exe`**：目标是接近裸机那套的 6846 帧/s。
