# NuttX on RP2350 v1.17：关屏不再重启 USB，屏和 SID 重新可以共存

**固件没有变化** —— 仍然是 v1.16 的 `nuttx-v1.16.uf2`
（md5 `56ad83dcfbca6aa1cc8f9b5681cd926c`）。这一版只换了热加载应用
`oled_ui`，用 `rpfm_fs rm` + `put` 传上去即可，**不需要重烧板子**。

## 修了什么

### 1. 关屏 5 秒导致整机重启（USB 响两声）

**现象**：长按编码器 SW 关屏，5 秒后整机复位，正在放的音乐被打断。

**根因在应用侧的调度，不在看门狗阈值**：

```
关屏后 lm_ui_step 在 power == LM_PWR_OFF 处直接 return
  -> 这一轮既不刷 I2C、也不阻塞
  -> 循环里只剩 enc_burst_us(500) 的忙等
  -> oled_ui（优先级 100）一直可运行
  -> 优先级 90 的 usbguard 永远排不上队
  -> 10 秒硬件看门狗到点复位
```

**改法**：关屏后主循环补一觉（10 ms，正好一个系统 tick），让 `oled_ui`
主动阻塞。`usbguard` 立刻能跑，狗有人喂。

**没有**提高 `usbguard` 优先级。试过了，是错的：提到 90 以上会插在
`fscmd`(110) 和所有应用(100) 之上，每次喂狗都去插队 USB 下行路径，
**开屏时 SID 声音失真、关屏才正常**。

上板结果：关屏状态下可以长时间正常播放音乐，不再重启。

### 2. 删掉会在 SID 的 IC# 上乱敲的 `I2CIOC_RESET`

v1.16 曾在 `sh1107_open()` / `sh1107_recover()` 里调这个 ioctl，想
"软复位后先清总线"。实测是错的，而且有破坏性 ——
`rp23xx_i2c_reset()` 里写的是：

```c
sda_gpio = pin;
scl_gpio = pin + 1;      /* 假设 SCL = SDA + 1 */
```

本板 **SDA = GPIO20、SCL = GPIO17**，于是它认定的 "SCL" 是 **GPIO21**
—— SID 的 IC# 复位脚。结果两头都错：

- 真 SCL 一个脉冲都没动 → 面板根本不解锁 → 屏照样卡死；
- 最后把 GPIO21 永久切成 I2C 功能 → **开屏时 SID 声音异常，关屏才正常**。

删掉之后 `sh1107_open()` 回到"open + 25 条初始化命令"的原始形态，
也就是一直被验证过的旧版行为。

## 结论：面板恢复不要自创机制

面板的"清屏复位"机制**本来就在固件里**：烧好 v1.16 固件后开机自己会
把面板初始化到正常状态，不需要任何额外的看门狗或自动复位。

已知的坑（都实测过，别再试）：

| 别做 | 后果 |
|---|---|
| 在 `sh1107_open()`/`recover()` 里调 `I2CIOC_RESET` | 敲到 GPIO21（SID 的 IC#），屏救不回、SID 声音坏 |
| 自动"清 GRAM 再重画" | 清完要靠正卡着的硬件 I2C 重画 → 永远黑屏 |
| 把 `usbguard` 优先级提到 90 以上 | 插队 USB 下行 → SID 声音失真 |
| 用 `dumpfb` 内容在变当"屏幕正常" | 它读共享内存帧缓冲，只证明应用在画 |
| 中途取消 `rpfm_fs put` | littlefs 提交停在半路，之后 FS 全挂死（断电可恢复） |

详细清单见 `docs/NuttX_面板卡死_结论与禁止项.md`。

## 包包里是什么

| 路径 | 内容 |
|---|---|
| `firmware/nuttx-v1.16.uf2` | 固件（与 v1.16 完全相同，md5 `56ad83dc…`） |
| `apps/oled_ui` | **本版新应用**，md5 `b2e5376b9ffe672252a37d2aa01346f2` |
| `apps/mirror` | 投屏消费者（与 v1.16 相同） |
| `host/`, `tools/`, `gui/` | 上位机工具，与 v1.16 相同 |

## 升级步骤

固件没变，所以只传应用：

```powershell
# Git Bash / PowerShell 都行，注意远端路径不要被转成 Windows 路径
MSYS2_ARG_CONV_EXCL='*' .\build\rpfm_fs.exe rm /oled_ui
MSYS2_ARG_CONV_EXCL='*' .\build\rpfm_fs.exe put nuttx-build\tmp\oled_ui.elf /oled_ui
```

然后断电 5 秒再上电（让面板和 USB 都从干净状态开始）。

如果板子是要从更早的版本升级，照旧烧 `firmware/nuttx-v1.16.uf2`。

## 验证过的

| 项 | 结果 |
|---|---|
| 关屏后长时间播放 | 不重启，音乐连续 ✅ |
| 关屏期间 SID 声音 | 正常（没动 usbguard 优先级的关键验证）✅ |
| 开屏 / 关屏来回切换 | 正常 ✅ |
| 投屏（`mirrorprobe`） | 收到帧、0 bad、画面非空 ✅ |
| 组件 md5 | 固件 `56ad83dc…`、应用 `b2e5376b…` |

## 已知限制

- **WS2812 状态灯跟随仍有偏差**（v1.16 遗留），下次处理。
- **遥控（HID SET_REPORT）不能高频刷**：混入 SET_REPORT 几分钟内会把
  HID 通道楔死，楔死后连 `rpfm_sid` 都放不出音乐，只能断电恢复。
  这是既有问题（`tools/stabtest.cpp` 开头有实测记录），与关屏无关。
