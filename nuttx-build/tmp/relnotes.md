这一版只做两件事，但两件都是"转几圈就卡死"的真因，外加两个 UI 细节。

## 一、界面冻结：printf 把主循环堵死了

症状很具体：**稍微转几圈整个界面就卡死**，而且**"每次操作一次 NSH，它就
可以好两下，过段时间转两圈又卡死了"**。

第二句就是判据 —— 串口被读一下就活、没人读就冻，不是死机，是 `write()` 阻塞。

`pump_encoder()` 里那段 `--enc` 调试打印，每转一格 `printf("enc: step %d")`。
`/dev/ttyACM0` 发送缓冲有限、这颗板子的 USB 控制台没有流控；连转几圈就是
几十行/秒，写满之后整个任务停在 `write()` 里，主循环一停屏幕就冻在最后一帧。
敲一下 NSH 读走缓冲，它又"活两下"，然后再次写满。

同样的雷还有 `sh1107_flush_pages()` 的熔断分支（每秒一行）。

**修法**：两处 `printf` 全删，`--enc` 参数一起删。要观察格数请用 `encprobe`
（写 `/ENCLOG`，不碰控制台）。不要再试 `setvbuf(stdout,...,_IOLBF,0)` ——
`setvbuf` 不在模块符号表里，ELF 加载直接 `command not found`。

判据：UI 跑起来后每 3 秒敲回车，连续 30 秒 **10/10 立刻回 `nsh>`**，HID 正常。

## 二、编码器解码：换成"路径积分"表

旧表是 4x4、只记上一次 AB，把"漏采中间态"判成 0（这一格不存在），配合
`s_accum >= 2` 硬清零。采样点挂在 I2C 段之间、间隔本来就不均匀，手慢转
容易正好跳过 `01`，丢掉的那一格再也补不回来 —— 表现就是
**"扭一下没反应，再扭一下才过去"**。

新表抄 `refs/AAL-EC11-master/EC11.hpp`（Aleh Dzenisiuk）和
PaulStoffregen/Encoder（MegaMIDI 用的就是后者）的同一个思想：
**跳态给 ±2，路径积分一格恒为 ±4**。

```
顺时针 11->01->00->10->11 : +1 +1 +1 +1 = +4
漏了 01，只看到 11->00->10->11 : +2 +1 +1 = +4   仍是一格
```

位置按四分之一步整数记账，`s_pos - s_emitted` 的余数留在账上永不丢。
Python 覆盖所有采样密度：采全 / 漏一个 / 只采到 00，一格都只发一次；
连扭 5 格正好 5 次。

## 三、屏下半截从来没发出去过

LUMEN 的脏页掩码是 `uint8_t`，而 128x128 是 **16 页** —— 高 8 页永远标不上
脏，屏下半截从第一版起就没被发出去过。改成 `uint16_t`。`walk_dump()` 里
的整屏刷新掩码 `0xff` 同样只覆盖上半屏，改成 `0xffff`。

## 四、两个 UI 细节

**Status 页百分比重叠**：数字和 `%` 各自右对齐到不同基准，`%` 压在数字上。
改成两者右对齐到同一条边、中间留 2px。

**个位数被"卡成两半"**：数值按 17/s 递增（59 ms 一格），而 odometer 的滚动
时长是 0.4 s —— 个位数每次只滚到 15% 就被下一次 `lm_roll_set` 覆盖，屏幕上
永远停着"半个旧字形 + 半个新字形"。十位数 4 秒才换一次，0.4 s 能跑完，所以
它看着正常。改成数值 2.5/s（400 ms 一格）+ 滚动 0.32 s，每格留 80 ms 静止。

## 五、其它

- `sh1107_suspended()` 头文件声明了但没定义，链接期才炸。
- xipfs 目录表有限（60 条），walk 日志改走串口由 `run_walk.py` 落盘。
- 新增 `runelf` 诊断 app：直连 `posix_spawnp` 打印真实 errno（NSH 的
  file-app 路径会把加载失败吞成 `command not found`）。

## 文件

| 文件 | 说明 |
|---|---|
| `firmware/nuttx-usbnsh-v1.12.uf2` | 固件，md5 `1ee781f736ed9e3852306c84b0fd4e81` |
| `firmware/nuttx-usbnsh-v1.12.config` | 对应 .config |
| `apps/oled_ui` | 热加载应用，md5 `ab667fa57f838ed7bf98846d10a23091` |
| `host/rpfm_fs.exe` | HID 传文件 |
| `docs/NuttX_旋转编码器排查.md` | §11 冻结真因、§12 解码算法 |
| `docs/NuttX_屏幕应用_使用说明.md` | 末尾附百分比重叠与 odometer 节奏 |


## 八、`--demo` 自走模式

用户要求："加一个 demo 模式，自己模拟旋转编码器操作，自己进自己出，所有条目
无限循环"。

第一版是硬编码步表 `{NEXT}{OK}{BACK}`，隐含"每轮从 sel=0 开始"。但轮播的
sel 是**有状态**的：走完 About 后 sel 停在 4，下一轮再 NEXT 就越界，
`home_key()` 进橡皮筋分支、sel 永不变 —— 现象是"停在最后一个条目一直往右弹，
怎么看都进不去"。

改成读状态算差值：

1. `!inside && depth > 1` → BACK 收回
2. 在主页但 `sel != target` → 按 `sign(target - sel)` 转一格
3. `sel == target` → OK 进页面，跑该条目的内部脚本
4. 脚本跑完 → `target = (target + 1) % N_ITEMS`

条目账目：轮播 5（Console/Status/Settings/Display/About），
Settings 3（Display 子菜单/Toast/Reset defaults），
Display 4（Invert/Auto sleep/Motion/Brightness 叠层）。
**故意不碰 Reset defaults**：它写 flash，demo 跑几小时等于磨同一个扇区。

demo 完全不碰 GPIO，所以"demo 也冻"可以直接归因到 UI/总线而不是编码器。

验收：5 分 24 秒 ≈10 轮循环，控制台 18/18 即时响应；`--demo --dump` 每 2.5 s
取帧，像素数 351..1411、标题行 4..8 连续变化。

## 九、文档

新增/扩写：

- `docs/NuttX_应用开发全流程.md` §5.0「主循环里一行 printf 都不能有」、
  §5.0b「bss 上限只报 command not found」、§6.2「停 app 后必须立刻起回去」、
  §7.5「发版流程（含 releases/<id> 的坑）」
- `docs/NuttX_屏幕应用_使用说明.md` §3.4 `oled_ui` 用法与三种模式、
  §3.5 kill 后必须重启、§6.1 重编 `oled_ui`（含 bss 检查）、
  §8 别做的事（新增四条）、§9.1 v1.12 实测记录
- `docs/NuttX_旋转编码器排查.md` §11 冻结真因、§12 路径积分解码
- `docs/NuttX_控制台镜像_conmon与屏幕终端.md` 附一（空页三因）、附二（翻页实现）
