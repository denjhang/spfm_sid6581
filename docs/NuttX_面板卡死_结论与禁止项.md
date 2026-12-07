# SH1107 面板"卡死"：结论、禁止项与回退基线

日期：2026-12-07
适用基线：**v1.16** — 固件 `nuttx-build/nuttx-led.uf2` md5 `56ad83dcfbca6aa1cc8f9b5681cd926c`，
应用 `/oled_ui` md5 `f71a13f4b74da397fcb5daf5e5977324`（源码即 `cdc0913` 时的 `apps/oled_ui`）

> **这份文档是"别再犯"的清单。** 2026-12-06 晚到 12-07 凌晨，
> 我围绕"屏卡死"连做了三版"修复"，每一版都比上一版更糟，最后要靠
> 回滚 + 一次彻底断电才恢复。**只有旧版的行为是对的。**
> 下面每一条都是踩出来的，不是推演出来的。

---

## 0. 一句话结论

**v1.16 的行为是正确的：屏和 SID 可以共存，按键能唤醒，长时间运行不卡。
任何"复位面板总线"的代码都不要加 —— 加了只会把屏和 SID 一起弄坏。**

---

## 1. 唯一的基线：v1.16（不要改它）

| 项 | 值 |
|---|---|
| 固件 | `nuttx-build/nuttx-led.uf2`，md5 `56ad83dcfbca6aa1cc8f9b5681cd926c` |
| 应用 | `nuttx-build/tmp/oled_ui.elf`，md5 `f71a13f4b74da397fcb5daf5e5977324` |
| `usbguard` 优先级 | **90**（低于所有应用，这是对的） |
| `sh1107_open()` | 只 `open("/dev/i2c0")` + 发 25 条初始化。**没有任何总线复位** |

回退动作（两步，不要编译任何东西）：

```bash
# 1) 固件：仓库里就有，直接烧
bash nuttx-build/flash_nuttx.sh nuttx-build/nuttx-led.uf2

# 2) 应用：仓库里就有，直接传（远端路径必须关掉 Git Bash 的路径转换）
MSYS2_ARG_CONV_EXCL='*' ./build/rpfm_fs.exe rm /oled_ui
MSYS2_ARG_CONV_EXCL='*' ./build/rpfm_fs.exe put nuttx-build/tmp/oled_ui.elf /oled_ui
```

传完之后**断一次电再上电**（5 秒以上）。面板内部状态只有断电才能复位，
软件侧回滚不会自动把已经锁死的那一帧救回来。

---

## 2. 禁止项（每一条都实际造成过故障）

### 2.1 禁止在 `sh1107_open()` / `sh1107_recover()` 里调 `I2CIOC_RESET`

`6c9ceff` 加过这个调用，理由是"软复位后面板卡在传输里，先清总线"。
**这是错的，而且有破坏性**：

```c
/* nuttx/arch/arm/src/rp23xx/rp23xx_i2c.c，rp23xx_i2c_reset() */
sda_gpio = pin;        /* pin = 第一个映射到 FUNC_I2C 的 GPIO */
scl_gpio = pin + 1;    /* 假设 SCL = SDA + 1 */
```

本板 **SDA = GPIO20、SCL = GPIO17**（`CONFIG_RP23XX_I2C0_SDA_GPIO=20`、
`CONFIG_RP23XX_I2C0_SCL_GPIO=17`）。于是这个函数认定的 "SCL" 是 **GPIO21**：

- **GPIO21 是 SID 的 IC#（复位）脚。** 9 个解锁脉冲全敲在 SID 上 ——
  症状是**开屏时声音异常，关屏才正常**；
- 最后一步把 GPIO21 切成 I2C 功能，IC# 彻底失控；
- 真 SCL(17) 一个脉冲都没有 → 面板根本不解锁 → **屏照样卡死**。

两个坏处同时发生，这就是"越修越坏"的机制。

### 2.2 禁止"清 GRAM 再等重画"

`oledreset` 清 GRAM 是设计上的正确中间态（面板亮着、全黑）。但把这一步
做成**自动恢复**就变成了死循环：

```
判卡死 → 清 GRAM → 要靠硬件 I2C 重画 → 硬件 I2C 正卡着 → 画不上
   → 下一轮又判卡死 → 又清 GRAM → 屏永远黑
```

**恢复动作只允许两步：敲 SCL 解锁 + 发一条 `0xAF`。**
GRAM 里那一帧本来就还在，解锁后下一帧自然补上，不需要重画。

### 2.3 禁止把 `usbguard` 优先级提到 90 以上

试过提到 120 去治"长按关屏 5 秒后整机重启"。结果 120 压在 `fscmd`(110)
和所有应用(100) 之上，每次喂狗都去插队 USB 下行路径 —— **SID 声音又坏了**。

关屏重启的真因不在优先级，而在应用侧：关屏后 `lm_ui_step` 在
`power == LM_PWR_OFF` 处直接 return，主循环永不阻塞、独占 CPU，把 90 的
喂狗线程饿死。**只修应用侧（关屏后让出 CPU），喂狗线程一行都别动。**

### 2.4 禁止用 `dumpfb` 的"内容在变"当作"屏幕正常"

`dumpfb` 读的是 `/dev/mirrorshm` 里的**共享内存帧缓冲**，它只能证明
`oled_ui` 在正常渲染，**证明不了面板收到了**。面板是只写设备，没有回读。

- 帧缓冲在变 + 面板不动 = **总线写不进去**（这才是"卡死"的典型形态）；
- 判断面板有没有收：**只能靠人眼看屏 / 转一下编码器看画面跟不跟**。

### 2.5 禁止中途取消 `rpfm_fs put`

littlefs 是**写一次不可改**（unlink + rewrite）。一次 `put` 被中途打断，
提交就停在半路，之后所有操作都要做一次很长的扫描。而 `rpfm_fs` 的请求
**没有超时**，表现就是"永远没有回复、命令挂死"。

这次的实际后果：卷看起来"卡死了"，`ls` 直接挂住、`run` 回 `no reply`。
**数据没坏**，一次 VBUS 断电 + 杀掉残留进程后就全恢复了（`BBOX`、`*.BIN`
一个没丢）。所以：

- 要么让它写完，要么别开始；
- 一旦挂住，先杀进程，再 `hubcycle.exe` 断一次 VBUS，不要反复重试。

### 2.6 禁止用 `timeout 60` 之类的大窗口包 HID 工具

挂住时会留下僵尸进程占着 HID 句柄，后面的命令全部 `no reply`。用 6–8 秒
的小窗口，并显式 `Stop-Process`。

---

## 3. 操作纪律（这一晚上的直接教训）

| 纪律 | 原因 |
|---|---|
| **一次只改一处，改完单独验** | 我把 panelguard（固件）+ heartbeat（应用）+ 解锁逻辑（应用）一起烧，失败后无法归因，只能整轮回滚 |
| **先证明基线是好的，再谈修复** | 仓库里就有已验证的 uf2/elf；"重新编译"从来不是恢复手段 |
| **恢复优先用已有产物** | `git checkout` + 烧现成 uf2，比任何构建都快 |
| **NSH 不是验收通道** | NSH 跑在 USB CDC 上，**DTR 一掉会话连同它 spawn 的 app 一起消失**；验收只走 HID（`dumpfb` / `rpfm_fs` / `hidreset`） |
| **远端路径必须 `MSYS2_ARG_CONV_EXCL='*'`** | 否则 Git Bash 把 `/oled_ui` 改成 `D:/Program Files/Git/oled_ui` → `LFS_ERR_INVAL` |
| **littlefs 的 `rm` 必须走 HID** | 见 2.5 |

---

## 4. 已经不存在的东西（别再去找）

下面这些是我这三轮加进去、**已经全部删掉**的，仓库里没有、固件里也没有：

- `boards/arm/rp23xx/common/src/rp23xx_panelguard.c` / `.h`（面板看门狗）
- `mirror_shm.h` 里的 `heartbeat` / `repaint_req` 字段
- `oled_ui.c` 里的 `mirror_keepalive()` 和关屏 `nanosleep`
- `sh1107_page.c` 里的 GPIO 位敲解锁、`bb_reinit()`、`sh1107_take_repaint()`
- `apps/oledreset/`（**这个作为手动工具保留在仓库里**，但它只能手动
  `rpfm_fs run /oledreset` 调用，绝不能被固件自动触发）

> `oledreset` 保留的理由：它证明了"逐位敲 SCL 能解锁"这条电气事实，
> 而且它不碰 GPIO21、不清屏之前会先探 ACK。它是**诊断工具**，不是修复方案。

---

## 5. 如果以后又出现"画面不动"

按这个顺序，一步一停，**不要跳步、不要一次改多处**：

1. **先看人眼**：屏上还有没有内容？转编码器画面跟不跟？
2. **看应用在不在跑**：`dumpfb` 两次，内容在变 ⇒ 应用活着。
3. **应用活着但屏不动 ⇒ 总线锁死。** 只跑手动工具：
   `MSYS2_ARG_CONV_EXCL='*' ./build/rpfm_fs.exe run /oledreset`
   它打印的第一行 `idle SDA=? SCL=?` 是判据：
   - `SDA=0` ⇒ 从机拉着总线，敲 SCL 能救；
   - `SDA=1` ⇒ 总线是自由的，问题不在总线，别碰面板。
4. **软件救不回来就断电**。断电 5 秒以上再上电是唯一能让 SH1107 自己
   复位的办法 —— 软复位（`reboot` / 看门狗）不断面板的 VCC。
5. **要动代码之前，先确认基线**：`git diff` 里除了你要改的那一处，必须为空。
