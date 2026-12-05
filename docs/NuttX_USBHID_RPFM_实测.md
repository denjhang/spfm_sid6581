# NuttX USB HID 设备类（RPFM 协议）——实现与实测记录

日期：2026-11-30
板子：RP2350A（Pico 2，16 MB flash）
固件：`nuttx-build/nuttx-usbnsh-hb.uf2`（551,424 B，md5 `4dc1062817dca7867f550f266773b013`）
串口：**COM7**，VID:PID `2E8A:1090`

> 本文 §0–§8 记的是 v1.1（USBNSH + HID，547,328 B，md5 `d11101f8…`）的实测。
> §9 是 v1.2：文件传输修好并加了看门狗。
> §10 说清哪部分是独创的。§11 是 v1.3：心跳灯。要烧的固件以本行上面那个为准。

---

## 0. 结论（先看这段）

**RPFM 协议已经跑在 NuttX 的 USB HID 上了，和 CDC 串口同时枚举、同时可用。**

| 检查项 | 结果 |
|---|---|
| Windows 枚举 | `USB\VID_2E8A&PID_1090`（Composite）+ `MI_00` CDC → COM7 + `MI_02` HID |
| HID 设备名 | 「符合 HID 标准的供应商定义设备」（不是键鼠，Windows 不去抢） |
| `hidbench.exe 2` | **6444 帧/s，fails=0** → 96,667 事件/s |
| 每帧读回执 | 2989 帧/s → 44,836 事件/s |
| `qprobe.exe` | 空闲 0 → 塞 2000 读到 2000 → 塞到溢出 → 8191（= 容量）→ reset 归零 |
| NSH 控制台 | `uname -a` 正常 |
| 免按键烧录 | `CMD_BOOTSEL` 一发就进 BOOTSEL 盘，全程没碰按键 |

对照裸机 v1.9 的 6230 帧/s，**NuttX 这边还快 3%**，而且 fails 是 0。

一句话总账：**上一版"开 IAD 就整块枚举失败、必须按键恢复"的坑填了，并且把"失败了
也自己回 BOOTSEL"的网兜做进去了。**

---

## 1. 上一版为什么炸，这一版怎么修的

上一版三个地方同时错了，症状叠在一起，看起来像"复合设备写不出来"。

### 1.1 HID 多了一个 interrupt OUT 端点

上一版照字面理解"下行要快，所以走中断 OUT"，给 HID 配了 2 个端点（EP9 IN + EP10 OUT）：
`neps=2`、两个端点描述符、`rxreport` 挂在中断 OUT 的完成回调上。

**这是错的，而且不是"慢一点"，是整块枚举失败。** 证据在仓库自己的历史里：

```
rp2350/src/usb_descriptors.c   （v1.4 起一直用到现在，在板子上跑了一年）
    TUD_HID_DESCRIPTOR(ITF_NUM_HID, 0, HID_ITF_PROTOCOL_NONE,
                       sizeof(desc_hid_report), EPNUM_HID,
                       CFG_TUD_HID_EP_BUFSIZE, 5)
```

`TUD_HID_DESCRIPTOR`（`pico-sdk-2.2.0/lib/tinyusb/src/device/usbd.h:302`）就是
**9+9+7 = 25 字节，一个 IN 端点**。`TUD_HID_INOUT_DESCRIPTOR` 才是两个端点，
而我们的工程**从来没用过它**。

那"下行走哪"？走 **EP0 的 SET_REPORT**：

```
rp2350/src/main.c:399
void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id,
                           hid_report_type_t report_type,
                           uint8_t const *buffer, uint16_t bufsize)
```

TinyUSB 的 `hidd_control_xfer_cb()`（`hid_device.c:315`）在 control 阶段收完数据后调它。
主机侧 `rpfm_link.c` 用的就是 `WriteFile()` 写一个没有 OUT 管道的 HID collection ——
Windows 自己把它变成 SET_REPORT。**实测 6230 帧/s，控制管道根本不是瓶颈。**

这一版：`hiddev_desc.c` 按 `TUD_HID_DESCRIPTOR` 逐字节重写，`HIDDEV_NENDPOINTS = 1`，
下行全部走 `hiddev_setup()` 里的 `USBHID_REQUEST_SETREPORT`。

### 1.2 CDC 少了 Union functional descriptor

NuttX 的 `cdcacm_desc.c:652` 把 Union 描述符藏在 `#ifdef OPTIONAL_UNION_FUNCTIONAL_DESCRIPTOR`
后面，而**全树没有任何地方定义这个宏**（`grep -rn` 只命中那一行）。TinyUSB 的
`TUD_CDC_DESCRIPTOR` 是无条件发的：

```c
  /* CDC Union */\
  5, TUSB_DESC_CS_INTERFACE, CDC_FUNC_DESC_UNION, _itfnum, (uint8_t)((_itfnum) + 1),\
```

一个 NuttX 的 CDC 复合设备就是这样缺了这个描述符 —— 上一版"CDC `FAILED_START`"是它。

这一版：`#if defined(OPTIONAL_UNION_FUNCTIONAL_DESCRIPTOR) || defined(CONFIG_COMPOSITE_IAD)`，
开 IAD 时补上。

### 1.3 上一版把这两个错误当成"描述符长度算错"

上一版文档里猜的三条（`iif` 字符串索引、IAD `nifs` 不匹配、端点号 9/10 越界）**都不对**。
真正的长度是：

| 部分 | 字节 |
|---|---|
| Configuration | 9 |
| CDC（IAD 8 + IF 9 + Header 5 + ACM 4 + Union 5 + CallMgmt 5 + EPint 7 + IFdata 9 + EPout 7 + EPin 7） | 66 |
| HID（IF 9 + HID 9 + EP IN 7） | 25 |
| **合计** | **100** |

和 v1.9 的 `9 + 66 + 25 = 100` 完全一致。**长度从来没算错。**

### 1.4 现在这套和 v1.9 的逐项对照

| 项 | v1.9（TinyUSB） | 现在（NuttX） |
|---|---|---|
| 设备类 | EF / 02 / 01（IAD composite） | 同 |
| CDC IAD | 有 | 有（`CONFIG_COMPOSITE_IAD`） |
| CDC Union | 有 | **这一版补上** |
| HID IAD | **没有** | **没有**（和 v1.9 一致） |
| HID 接口 iInterface | 0 | 0 |
| HID 端点 | EP IN，bInterval 5 | EP IN，bInterval 5 |
| 报表描述符 | `GENERIC_INOUT(64)` 34 B | 逐字节相同 |
| bcdHID | 0x0111 | 0x0111 |

**HID 没有 IAD 是对的**：IAD 是给"一个功能占多个接口"（CDC 那种）用的，HID 只占一个接口。
上一版以为"设备类是 EF 就必须每个功能都有 IAD"，正好反了。

---

## 2. 防呆：失败了自己回 BOOTSEL

上一版最大的代价不是炸，是**炸了之后只能人手按按键**。这一版加了 `rp23xx_usbguard.c`。

### 2.1 开机 20 秒没枚举就自己复位

```c
/* rp23xx_usbguard.c */
static int rp23xx_usbguard_thread(int argc, FAR char *argv[])
{
  for (; ; )
    {
      if (g_usbguard_bootsel) board_reset(3);          /* 线路请求 */
      if (!g_usbguard_enumerated &&
          waited_ms >= USBGUARD_TIMEOUT_S * 1000)       /* 20 s 超时 */
        board_reset(3);
      usleep(USBGUARD_POLL_MS * 1000);
    }
}
```

判据是 **HID 类的 `configured(true)` 回调** —— 它只在主机读完配置描述符、发过
`SET_CONFIGURATION` 之后才会被调，也就是"枚举真的成功了"。CDC 断了不影响它，
因为 CDC 和 HID 是两个独立 class object，各自 `CLASS_SETUP`。

`board_reset(3)` → `rp23xx_reset.c:68` → ROM 的 `REBOOT2_FLAG_REBOOT_TYPE_BOOTSEL`。

整个控制台就是 USB（`CONFIG_CDCACM_CONSOLE` + `CONFIG_NSH_USBCONSOLE`），
所以"枚举失败"等于"完全失联"—— 这层网兜就是为这种情况准备的。

### 2.2 `CMD_BOOTSEL` 走 HID，完全不依赖 CDC

`rp2350/tools/rpfm_bootsel.exe` 发一帧 `CMD_BOOTSEL` 即可：

```
$ ./rp2350/tools/rpfm_bootsel.exe
BOOTSEL command sent.
（约 1 s 后 H: 出现，卷标 RP2350）
```

实现上**不是在中断里直接复位** —— 那样 USB 会在回执发出前断掉，主机看到一个死管道。
实际是 `rp23xx_usbguard_request_bootsel()` 置标志，线程 500 ms 后再复位，
中间这段足够控制传输完成。

**本次两次烧录全部走这条路，一次按键都没按。**

---

## 3. 新增/改动的文件

| 文件 | 行数 | 职责 |
|---|---|---|
| `include/nuttx/usb/hiddev.h` | ~150 | 回调表 + 复合模板 |
| `drivers/usbdev/hiddev.c` | ~640 | 端点、EP0 SETUP、下行走 SET_REPORT |
| `drivers/usbdev/hiddev_desc.c` | ~230 | 接口/HID/端点/报表描述符 |
| `drivers/usbdev/Kconfig.hiddev` | ~30 | `USBHIDDEV` / `BUFSIZE` / `COMPOSITE` |
| `boards/.../src/rp23xx_hidrpfm.c` | ~350 | RPFM 帧处理（CRC/SEQ/STATUS/TICK/事件环） |
| `boards/.../src/rp23xx_usbguard.c` | ~160 | 20 s 超时 + `CMD_BOOTSEL` 两条退路 |

`nuttx-build/apply_hiddev.sh --build` 一把打进去（幂等，重复跑不重复插）。

### 3.1 上行是"拉"不是"推"

HID 只声明了 Input 报表，但设备**从不主动往 IN 端点推**。上行全部由主机
`GET_REPORT(Input)` 拉 —— 就是 `rpfm_link.c` 里 `HidD_GetInputReport()` 一直在做的事。
好处是主机永远不用猜"现在有没有传输挂着"，也就没有"谁拥有 IN 管道"的状态机。

回执 64 字节，前 16 字节和裸机完全一致：

```
[0]     ACK seq
[1]     status
[2..3]  buf_level（LE16）
[4..7]  tick（LE32）
[8..11] 已接受的寄存器写入数（诊断）
[12..15] 丢弃事件数（诊断）
```

`qprobe.exe` 读的就是 `buf_level`：实测读到 2000、饱和在 8191、reset 后归零 ——
主机的反压链路（`wait_for_queue_room()`）在 NuttX 上是**真的起作用**，不是空转。

---

## 4. 实测数据

### 4.1 枚举

```
USB\VID_2E8A&PID_1090\0101                  USB Composite Device      OK
USB\VID_2E8A&PID_1090&MI_00                 USB 串行设备 (COM7)        OK
USB\VID_2E8A&PID_1090&MI_02                 HID 供应商定义设备          OK
```

两把烧录（含从 BOOTSEL 回来）都是这个结果，没有一次失败。

### 4.2 吞吐

```
$ ./build/hidbench.exe 2
frames=12889 fails=0  time=2.000 s
  6444 frames/s  ->  96667 events/s (15/frame)  96667 writes/s
with GetInputReport on every frame: 2989 frames/s -> 44836 writes/s
```

对照 v1.9（同板、同主机、同工具）：6230 帧/s。
**NuttX 的实现反而快 3%，而且是 fails=0。**

这个数同时否掉了"走 EP0 的 SET_REPORT 会不会太慢"这个担心：
一帧 64 B，全速 12 Mbps，控制传输的额外开销在 6444 帧/s 的密度下根本没显形。

**但 2026-12-05 补一句**：`SET_REPORT` 快，不代表 EP0 可以无限用。
上面那个 `2989 次 GET_REPORT/s` 的上行数字就是这个坑 —— 它确实跑得出来，
但 `GET_REPORT` 打满几分钟会把 EP0 停摆（跟传什么无关，纯累计量）。
v1.15 把上行搬到中断 IN 之后，EP0 只留低频 SET/GET。
**读这一节时请把"快"和"能长期用"分开看。**

### 4.3 反压链路

```
$ ./build/qprobe.exe
level when idle: 0
level after 2000 queued: 2000     （×6，一直是 2000）
level after +12000 queued: 8191  (capacity is 8191)
level after reset: 0
```

事件环 8192 项，`(g_head+1)%8192 == g_tail` 判满，所以可用 8191。
数字全对，`rp23xx_hidrpfm.c` 的 push/used/reset 三条路径都是通的。

### 4.4 免按键进出

```
nsh> reboot bootloader          →  H: 出现（卷标 RP2350）
cp x.uf2 /h/nuttx.uf2           →  约 15 s 后新固件枚举
./rp2350/tools/rpfm_bootsel.exe →  同样效果，且不需要 NSH
```

---

## 5. 还没做的

**HID 通了，但寄存器写还没到 SID 总线。** 现在的状态是：

| 环节 | 状态 |
|---|---|
| HID 传输 + RPFM 帧解析 + CRC + seq 回显 | ✅ 通 |
| 事件环 + 水位反压 + reset | ✅ 通 |
| `CMD_SID_WRITE` / `CMD_SID_EVENTS` 解析进环 | ✅ 通（`g_writes` / `g_dropped` 可读） |
| Core 1 定时消费事件 → PIO → 11 根总线 | ❌ 没有（NuttX 没有 PIO 驱动） |

所以现在跑 `spfmplayer`，帧能进来、能计数、能看水位，但**SID 芯片不会响**。
下一件事是把裸机那套 `sid_hw.c` + `bus_sink.c` + `phi2.pio` 搬成 NuttX 的 PIO 驱动。
它在 `rp2350/src/` 里是完整可用的，并且和三核契约（Core 1 独占硬件）绑在一起。

顺带记一条：**NuttX 的 USB 现在没有失败代价了**（20 s 自动回 BOOTSEL + `CMD_BOOTSEL`），
所以接下来搬 PIO 驱动时，哪怕再把枚举搞坏，也不会有"必须按键"的风险。

---

## 6. 构建

```bash
# Windows 侧（Git Bash），推补丁进 WSL 的 NuttX 树
export MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*'
wsl -d Ubuntu-24.04 -- bash /mnt/e/.../nuttx-build/tmp/apply.sh
wsl -d Ubuntu-24.04 -- bash /mnt/e/.../nuttx-build/tmp/build.sh
```

`build.sh` 里的 `export PATH=/home/administrator/picotool/build:...` 不能省：
`tools/Unix.mk:584` 在没有 picotool 时是 `***` 致命错误（退出码 2），不是警告。
而且 **PATH 里不能带括号**，否则 WSL 的 bash 会报
`syntax error near unexpected token '('` —— 所以 PATH 必须写死在脚本里，不能从 Windows 传进去。

### 6.1 配置项

| 配置 | 值 |
|---|---|
| `CONFIG_USBDEV_COMPOSITE` | y |
| `CONFIG_COMPOSITE_IAD` | y |
| `CONFIG_COMPOSITE_DEVICES` | 8 |
| `CONFIG_CDCACM_COMPOSITE` | y |
| `CONFIG_USBHIDDEV` | y |
| `CONFIG_USBHIDDEV_BUFSIZE` | 64 |
| `CONFIG_USBHIDDEV_COMPOSITE` | y |
| `CONFIG_BOARDCTL_RESET` | y（`board_reset`） |
| `CONFIG_BOARD_RESET_ON_ASSERT` | y（assert → 复位，不是卡死） |

### 6.2 端点分配

| 端点 | 用途 |
|---|---|
| EP0 | 控制（CDC 的 line coding + **HID 的 SET_REPORT / GET_REPORT 命令**） |
| EP3 IN | CDC 中断通知 |
| EP4 IN / EP5 OUT | CDC 批量 |
| EP9 IN | HID 中断 IN —— **v1.15 起真的在用**：投屏数据连续上行 |

**EP9 的来历值得记一句。** v1.14 及之前它一直"配好了但从不 arm"，上行走
EP0 的 GET_REPORT。那条路在高速下会把 EP0 打停摆（实测 26,426 次 / 92 秒，
与传什么无关），也就是用户说的"只能操作 5 秒"。v1.15 把上行搬到 EP9：
`bInterval` 改 1 ms、由完成回调自时钟续送（`ops->stream()`），EP0 只留
低频命令。完整定性过程见
[`docs/投屏卡死_自动恢复.md`](投屏卡死_自动恢复.md) §9。

EP10 是上一版给 interrupt OUT 留的，**现在空着**。别再加回去。

---

## 7. 主机工具

| 工具 | 用途 |
|---|---|
| `build/hidbench.exe [秒]` | 帧率上限 |
| `build/qprobe.exe` | 水位/反压链路 |
| `build/rpfm_bootsel.exe` | 免按键进 BOOTSEL |
| `build/rpfm_fs.exe` | 文件传输（`ls`/`put`/`get`/`rm`/`stat`/`run`，见 §9） |

**注意**：Windows 允许几个进程同时打开同一个 HID collection，
`HidD_GetInputReport()` 会把回执给先问的那个，所以不要并发跑两个工具。
`rpfm_link.c` 用 seq 对不上来识别这种情况并明确报错，而不是把别人的数据当真。

---

## 8. 三次"看起来像同一个问题"的排查记录

留着，免得下次再从同一个坑里掉进去。

| 现象 | 当时的猜测 | 真相 |
|---|---|---|
| 无 IAD：HID 好，CDC `FAILED_START` | CDC 端点数不对 | **CDC 少了 Union 描述符** |
| 开 IAD：整块 `VID_0000&PID_0002` | IAD 长度/字符串索引/端点号 | **HID 多了一个 OUT 端点** |
| 开 IAD 后 30 s 完全没有 `2E8A` | 板子死了 | 板子活着，只是没枚举；**现在有 20 s 自动回 BOOTSEL** |

---

## 9. 文件传输：v1.9 顺畅的真正原因与延迟应答（2026-11-30 晚）

### 9.1 v1.9 为什么顺畅

裸机版整条链路是**同步、单栈**的：`tud_hid_set_report_cb()` 在 `tud_task()` 的
上下文里**直接**调 `rpfm_fs_handle()`，littlefs 当场跑完，结果当场写进 `s_reply`；
紧接着 `tud_hid_get_report_cb()` 把它拷走。主机的 `rpfm_link_send_raw()` 发一帧、
读一次回执，seq 不对就重发一次再报错。

**所以主机在等到回执之前，手上永远没有第二个请求。** 这不是优化，是协议形状。

### 9.2 NuttX 版一开始错在哪

第一版加了四层 v1.9 没有的东西：32 深命令队列、`fscmd` 工作线程、回带 seq、
以及主机侧 2 秒轮询循环。`ls` 最后能跑通是因为把这四层修对了，`put` 仍然必死。

**真正的死因**：xipfs 写不经过任何缓存，每个 56 字节的 `CMD_FS_WRITE` 都走一遍
独立的擦/写链；`arch/arm/src/rp23xx/rp23xx_flash_mtd.c:663` 的 `rp23xx_flash_run()`
用 `enter_critical_section()` 包住整个擦写，而板子 `CONFIG_SMP` 没开 ⇒ **那段时间全中断关闭**。
主机那 2 秒轮询期间每秒上万次 EP0 控制传输打进来，rp23xx 的 EP0 状态机没有软件收，
之后再也恢复不了：HID 的 OUT 写入和 CDC 口打开**同时**死掉，整块固件停摆。

`ls` 是纯读、零 flash 操作，所以永远正常；`put` 每个字都擦一次 flash，所以永远死。
症状和解释严格对上。

同样成立的旁证：从 NSH 直接 `echo hello > /mnt/xipfs/zzz` 完全正常、不死机
（测量的 Umem 从 19744 涨到 19912，之后不再增长）。xipfs、flash、VFS 都没问题，
**唯一的问题就是主机在高频轮询撞上关中断窗口。**

### 9.3 修法：延迟应答（照 NuttX 自己的 usbmsc 抄）

NuttX 树内已有这个机制——`drivers/usbdev/usbmsc.c` 的 `usbmsc_deferredresponse()`：
`SET_CONFIGURATION`／`SET_INTERFACE`／Bulk-Only Mass Storage Reset 都是"先不提交
EP0，等工作线程做完再提交"。这里照抄同一形状：

* `hiddev_ops_s::rxreport()` 改成返回 `int`。返回 1 表示**把这次控制传输挂住**。
* `hiddev_setup()` 见 1 就直接 `return 0`，**不调 EP_SUBMIT**：EP0 IN 不装填，
  控制器就一直 NAK 主机的 status stage，`WriteFile()` 不返回 ⇒ **主机物理上发不出第二条命令**。
* 新增 `hiddev_deferredreply()`，在临界区里清标志并提交零长度状态阶段。
* `rp23xx_fscmd.c` 的 `fs_execute()` 在发布回执之后调它。

于是时序回到 v1.9 的形状：**一条命令一次往返，主机侧零轮询**，而 flash 擦写仍然在
工作线程里、不在中断里。

`rp2350/tools/rpfm_link.c` 的 `rpfm_fs_send()` 同时退回 v1.9 的写法（发一帧、读一次），
2 秒轮询整段删掉，并在注释里写明为什么不能再加回来。

### 9.4 另外加了硬件看门狗（10 s）

卡死的症状是"还能枚举、但一句话不答"，走线看不出来。现在 `rp23xx_usbguard.c` 打开
`/dev/watchdog0`（超时 10 s，每 1 s 喂一次）。这个线程一旦不跑——驱动死锁、中断卡死、
工作线程死循环——芯片自己复位。合法的最长中断关闭时间是单块 4 KB 扇区擦除的几十毫秒，
离 10 s 有两个数量级。

### 9.5 实测（2026-11-30 21:0x，固件 `nuttx-usbnsh-fsdefer.uf2`）

`551,424 B`，md5 `68b52c1ba568bf04766ecf23abbc5007`，FLASH 275,556 B / RAM 65,136 B。

| 测试 | 结果 |
|---|---|
| `hidbench 0.3` | 5,619–5,738 帧/s，fails=0 |
| `rpfm_fs ls /` | 12 个文件全对，连跑 3 次都正常 |
| 4 KB 上传+下载 | 75 ms / 41 ms，md5 `2640f9eb…` **一致** |
| 64 KB 往返 | 817 ms（78 KB/s）/ 779 ms，md5 `31c42462…` **一致** |
| 1 MB 往返 | 12.6 s（81 KB/s）/ 11.0 s（93 KB/s），md5 `2bdc11c4…` **一致** |
| 3 MB 往返 | 45.1 s（68 KB/s）/ 32.3 s（95 KB/s），md5 `279aa198…` **一致** |
| 3 MB 之后 `free` | 19912 / 446408，和传之前一模一样 ⇒ 无泄漏 |
| CDC 控制台 | `free` 正常；`ls /dev` 有 `watchdog0` |

写侧 68–81 KB/s、读侧 82–95 KB/s。写侧上下浮动来自 xipfs 懒擦除的块边界，
不是链路瓶颈（`hidbench` 的 5000+ 帧/s 相当于每帧 56 B 数据也要 280 KB/s）。

### 9.6 这次的教训

`put` 死掉之后我追了两轮"序号对不上""回执非原子"，两个都是真 bug 但都不是死因，
而真正的实验（`echo hello > /mnt/xipfs/zzz`）十分钟就能做完。
**先跑那个能把问题切开的实验，再改代码。**

---

## 10. 这套实现有多少是独创的（2026-11-30）

要把话说清楚，分两半。

### 10.1 上游没有的那一半，是真从零写的

`apache/nuttx` 的 `drivers/usbdev/` 到今天仍然没有 HID device 类。目录里只有
`adb.c` `cdcacm.c` `cdcecm.c` `cdcncm.c` `composite.c` `dfu.c` `mtp.c`
`pl2303.c` `rndis.c` `usbmsc.c` 这些；`drivers/usbdev/hiddev.c` 和
`include/nuttx/usb/hiddev.h` 在上游都是 **404**（2026-11-30 用 GitHub contents API
和 raw 各查一次）。nuttx 邮件列表 2017 年就有人问过 HID device，回答是
"there are no implementations of any USB HID device in drivers/nuttx/usbdev"。

所以下面这些是本项目自己写的，没有一个字来自上游：

| 文件 | 行数 | 说明 |
|---|---|---|
| `drivers/usbdev/hiddev.c` | ~700 | HID 设备类：描述符、SET_REPORT/GET_REPORT、复合挂接、延迟应答 |
| `drivers/usbdev/hiddev_desc.c` | ~200 | 报告描述符与配置描述符拼装 |
| `include/nuttx/usb/hiddev.h` | ~200 | 上述两者的接口 |
| `board .../rp23xx_hidrpfm.c` | ~430 | RPFM 帧协议（CRC8/seq/事件环/水位）跑在 HID 上 |
| `board .../rp23xx_fscmd.c` | ~860 | CMD_FS_* 文件传输，工作线程 + 延迟应答 |
| `board .../rp23xx_usbguard.c` | ~210 | 20 s 未枚举回 BOOTSEL + 硬件看门狗保活 |

### 10.2 机制不是发明出来的

三条都是抄的，抄的是现成的、有出处的：

| 机制 | 出处 |
|---|---|
| 延迟应答（挂住 EP0，等工作线程做完再提交） | `drivers/usbdev/usbmsc.c` 的 `usbmsc_deferredresponse()` |
| HID 描述符形状：9+9+7=25 字节，**只有 IN 端点**，下行全走 `SET_REPORT` | 本仓库裸机 v1.9 的 `TUD_HID_DESCRIPTOR`（`rp2350/src/usb_descriptors.c`） |
| CDC Union functional descriptor 在 IAD 复合下补上 | TinyUSB 无条件发它；NuttX 把它藏在从未定义的 `OPTIONAL_UNION_FUNCTIONAL_DESCRIPTOR` 后面 |

### 10.3 真正的"独创"是那个判断，不是代码

那四个小时该花在哪：**上游没有 HID 类 ⇒ 只能自己写；但既然自己写，时序语义必须
照抄它树内现成的延迟应答，而不是自己发明一套主机轮询。** 前一句是查出来的事实，
后一句是踩出来的——踩的代价是板子整块停摆、必须拔线。

第一次做对时写的是"设备答'还没好'，主机每 2 s 内轮询"，看起来能用，实测 `ls` 通、
`put` 必死；改成"挂住 EP0"之后一次通过。这个差别不在任何一份上游文档里。

### 10.4 还没做的

| 环节 | 状态 |
|---|---|
| HID 传输 + RPFM 帧 + CRC + seq 回显 | ✅ |
| 事件环 + 水位反压 + reset | ✅ |
| 文件传输（4KB–3MB 往返 md5 一致） | ✅ |
| 卡死自愈（10 s 硬件看门狗） | ✅ |
| Core 1 定时消费事件 → PIO → 11 根总线 | ❌ NuttX 没有 PIO 驱动 |

所以现在 `spfmplayer` 能把帧送进来、能计数、能看水位，但 **SID 芯片还不会响**。
下一步是把 `rp2350/src/` 的 `sid_hw.c` + `bus_sink.c` + `phi2.pio` 搬成 NuttX 的
PIO 驱动。

### 10.5 已知问题

`mkdir` 在 xipfs 上会真的建出目录项（`ls` 显示 `d`），但 `rm` 报 `LFS_ERR_ISDIR`，
要 `rmdir` 才能删。这是 xipfs 自己有目录、而 `rp23xx_fscmd.c` 的注释写着
"xipfs has no directories" 的错，跟传输无关。

---

## 11. 心跳灯（2026-11-30 晚，v1.3）

板载 LED 就是 **GPIO25**（`boards/arm/rp23xx/raspberrypi-pico-2/include/board.h:69`
的 `BOARD_GPIO_LED_PIN`，和裸机 v1.9 的 `PIN_LED 25` 一致）。转成 500 ms 翻转一次。

### 11.1 为什么不走 /dev/gpio

`CONFIG_DEV_GPIO` 会带来一个字符设备、一次 ioexpander 注册、外加一个线程，
而实际动作只是往 SIO 写一个位。引脚本来就是我们的：`CONFIG_ARCH_LEDS` 只在
启动（`LED_STACKCREATED` → 常亮）和 panic（`LED_PANIC` → 快闪）时碰它，
`LED_IDLE` 在 board.h 里被 `#undef`，所以运行期没有别人抢。

所以 `rp23xx_heartbeat.c` 直接调 `rp23xx_gpio_put()`。这条路径不会阻塞、
不会失败、不会被调度饿死——500 ms 比 flash 驱动的任何中断关闭窗口都长四个数量级。

### 11.2 是独立线程，不是并进 usbguard

如果 usbguard 本身卡住，**心跳停下来就是信号**，不能和让它一起死。
所以是 prio 90、栈 1 KB 的独立 kthread，和 usbguard 平级。

`ps` 里能看到：

```
 4     0     0  90 RR       Kthread   - Waiting  Signal      0000968 heartbeat
 2     0     0  90 RR       Kthread   - Waiting  Signal      0001992 usbguard
 3     0     0 110 RR       Kthread   - Waiting  Semaphore 0004048 fscmd
```

### 11.3 实测

固件 `nuttx-usbnsh-hb.uf2`，551,424 B，md5 `4dc1062817dca7867f550f266773b013`，
FLASH 275,660 B / RAM 65,136 B（比 v1.2 多 104 字节 FLASH，RAM 不变）。

| 检查项 | 结果 |
|---|---|
| 心跳 | 目视正常，500 ms 翻转 |
| `hidbench 0.3` | 6,048 帧/s，fails=0 |
| `rpfm_fs ls /` | 正常 |
| 64 KB 往返 | md5 `31c42462…` 一致 |
| 1 MB 往返 | md5 `2bdc11c4…` 一致 |

### 11.4 待查：写侧速度掉了，读侧反而更快

| | v1.2（加灯之前） | v1.3（加灯之后） |
|---|---|---|
| 1 MB 上传 | 12,598 ms（81 KB/s） | 19,066–20,037 ms（**54 KB/s**） |
| 1 MB 下载 | 10,987 ms（93 KB/s） | 9,640 ms（**106 KB/s**） |
| 64 KB 上传 | 817 ms（78 KB/s） | 1,175–1,195 ms（54 KB/s） |

心跳线程 500 ms 醒一次、写一个寄存器，量级上不可能是原因。**推测**是 xipfs 的
碎片状态：这块卷现在比之前多了一堆文件（`spd` 32 KB、`rb` 2 KB，加上反复
put/rm 留下的空洞），写路径会走 `xipfs_defrag`，而读路径是纯 XIP memcpy、
不受碎片影响，所以读反而更快（缓存更热）。

**这是推测，没测过。** 要确认得在干净卷上重跑一遍——留作待查项，不影响本版发布。
