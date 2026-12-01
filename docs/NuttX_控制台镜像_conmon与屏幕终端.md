# NuttX 控制台镜像：/dev/conmon + 屏幕终端

日期：2026-12-01
固件：`nuttx-build/nuttx-usbnsh-conmon.uf2`，md5 **`fc1cd8cebbf47b0f3296e55b91cac3a5`**
app：`nuttx-build/nuttx-patch/apps/oled_term`（7416 B，`/mnt/xipfs/oled_term`）

> 这一版解决的是「屏幕上能不能看终端」。屏幕上显示的**就是**串口那一路
> 控制台输出，包括 `nsh>` 提示符和你敲进去的字符。

---

## 0. 一句话

**内核只做一件事：把串口层发往控制台的字节流抄一份出来，挂在 `/dev/conmon`。**
屏幕是什么、画多大、怎么滚动，全部由热加载的 ELF app 决定 ——
固件里**没有**任何屏幕相关代码。

```
        NSH / 任何命令
              │  write
              ▼
      serial 层（uart_putxmitbuf）
              │
       ┌──────┴───────┐
       ▼              ▼
  /dev/ttyACM0    /dev/conmon      <- 内核唯一的改动
   （COM7）            │  read
                      ▼
                 oled_term  ──I2C──▶ SH1107
```

两个读者互不影响：串口照常出，屏幕照常刷。

---

## 1. 为什么不是「往 /dev/ol 重定向」

上一版试过 `ps > /dev/ol`。它的问题有三个，全都无法在应用层解决：

| 问题 | 现象 |
|---|---|
| 只拿到命令输出 | 没有 `nsh>` 提示符，没有你自己敲的字 |
| 分多次 write | 一条 `ps` 分 5 段进 FIFO，屏幕连滚 5 次 |
| 要人工配合 | 每条命令后面都得手写 `> /dev/ol` |

`/dev/conmon` 换了个位置：不在"命令的输出"上动手，而在"串口层的写"上动手。
这样：

- **提示符**自然有，因为 NSH 打印 `nsh> ` 走的就是这条路；
- **输入回显**自然有，因为 cooked tty 会把收到的字符回显出来；
- **不用改任何命令**，正常敲 `ls`、`ps`、`uname -a` 就行；
- **一次 write 一大块**，一条命令的输出基本一次到齐，不会滚 5 遍。

---

## 2. 内核改动：一共 4 处，都很小

### 2.1 新文件 `drivers/serial/serial_conmon.c`

一个环形缓冲 + 一个字符设备，没有别的：

| 成员 | 作用 |
|---|---|
| `buf[CONFIG_SERIAL_CONMON_BUFSIZE]` | 默认 4096 字节环形缓冲 |
| `head` / `used` | 读指针 / 已用量 |
| `waitsem` | 阻塞读的等待点 |
| `fds[]` | poll 支持（`POLLIN`） |

- 缓冲满时**丢最旧的字节**，不丢最新的 —— 终端要的是刚发生的事。
- 用临界区而不是互斥量，因为钩子会在中断上下文里被调用。
- `read()` 支持 `O_NONBLOCK`（返回 `-EAGAIN`），也支持阻塞等待。

### 2.2 钩子挂在 `uart_putxmitbuf()` 里

```c
chunk = MIN(space, len - nwritten);
memcpy(&dev->xmit.buffer[head], &buf[nwritten], chunk);

#ifdef CONFIG_SERIAL_CONMON
  if (dev->isconsole)
    {
      uart_conmon_tap(&buf[nwritten], chunk);
    }
#endif
```

选这里而不是 `uart_writev()` 的原因：`uart_putxmitbuf()` 是**所有**写路径
最终都会走的一处（批量写、按字符写、中断里写），挂在这里不可能漏。

`dev->isconsole` 这个判据保证只抄控制台那一路，别的串口不受影响。

### 2.3 Kconfig

`drivers/serial/Kconfig` 里 `config SERIAL_BREAK` 之前插了：

```
config SERIAL_CONMON            bool "Console output monitor"   默认 n
config SERIAL_CONMON_PATH       string                          "/dev/conmon"
config SERIAL_CONMON_BUFSIZE    int                             4096
```

### 2.4 注册

`drivers/serial/serial.h` 增加两个声明，`rp23xx_common_bringup.c` 在
`CONFIG_DEV_GPIO` 那一段之前调一次 `uart_conmon_register()`。

一键复现（幂等，重复跑安全）：

```bash
bash nuttx-build/apply_conmon.sh --build
```

脚本会把上面 4 处全部改好并编译。`nuttx` 树在 WSL 里，不在仓库内，
所以改动以「脚本 + 独立源文件」的形式保存，而不是 git patch。

---

## 3. 上板验证

```
nsh> ls /dev
/dev:
 adc0
 conmon        <- 有它就成了
 console
 ...
```

### 3.1 起终端

```
nsh> /mnt/xipfs/oled_term &
oled_term: 21x16, rot=0, source /dev/conmon
```

屏幕立刻变成 21 列 × 16 行的终端。之后正常敲命令：

```
nsh> ls /mnt/xipfs
```

屏幕上会看到：

```
|nsh> ls /mnt/xipf|
|s                |
|/mnt/xipfs:      |
| PSTXT           |
| oled_whistle    |
| oled_music      |
| oled_console    |
|nsh>             |
```

**提示符和敲进去的字都在**，这是 `/dev/conmon` 相比重定向的根本区别。

### 3.2 屏幕内容怎么核对

屏幕没法读回来，所以 app 支持 `--dump`：每刷一屏就往
`/mnt/xipfs/TERMLOG` 写一份 16 行快照。

```powershell
.\build\rpfm_fs.exe get /TERMLOG E:\working\zcode-projects\spfm_sid6581\nuttx-build\tmp\TERMLOG
```

实测（`ls /mnt/xipfs; uname -a; free` 之后）：

```
|f8d5-dirty Dec  |
|1 2026 19:02:12 |
|arm raspberrypi-|
|pico-2          |
|      total     |
|  used       fre|
|e    maxused    |
|maxfree  nused  |
|nfree name      |
|     456224     |
| 56632     39959|
|2      57000    |
| 399312    221  |
|    3 Umem      |
|nsh>            |
|nsh>            |
cx=5 cy=15
```

注意 `--dump` **写文件，不写串口**：串口就是 `/dev/conmon` 的来源，
往那儿写等于把自己的输出喂回给自己，画面会一直自我翻滚（踩过）。

### 3.3 退出

```
nsh> ps
nsh> kill <pid>
oled_term: exit
```

`CONFIG_SIG_DEFAULT` 没开，所以 app 自己 `signal()` 了 INT/TERM/HUP，
不然 `kill` 完全没反应，同一个 `/dev/conmon` 上会越积越多读者。

---

## 4. 啸叫与刷新：只发真正变了的列

耳朵贴近能听到连续的"咔"声，不是屏幕在扫描，而是**每次 I2C 事务都让
面板的驱动电流抖一下**。一页 128 字节 = 130 次事务，一条 `ps` 十几页 =
上万次，那就是连续的咔。

三处一起改：

### 4.1 列级差异刷新（最主要的）

`push_diff()` 现在按列扫，只写**连续变化的列段**：

```
页 3: 列 0-5 相同, 列 6-11 变了, 列 12-127 相同
      → 一次定位 + 6 字节 = 8 次事务     （原来是 130 次）
```

- 打一个字符 = 6 列，光标区 = 8 字节
- **画面静止时零事务**：`memcmp` 整页相同就 `continue`，一个字节都不发
- `ot_oled_page_range()` 利用页地址模式自动递增列，定位一次连写一段

实测：`free` 一条命令整屏刷新的事务数从 ~2000 降到个位数量级。

### 4.2 对比度

`--contrast <0..255>` 改 `0x81`。默认 **`0x7f`** 是参考代码的满档，
也是白光最亮、电流最大、啸叫最响的一档。`0x40` 肉眼仍然清楚，
啸叫明显小。位值不是线性的，往下降一点就够。

### 4.3 电荷泵

`--chargepump <0..0x14>` 改 `0x8d`。`0x14` = 开且驱动能力最大（参考代码
的默认）。`0x10` = 开但电流小一档。设 `0x00` 会关掉电荷泵，屏全黑，
只在"我要彻底静音"时才用。

实测的组合：

```
nsh> /mnt/xipfs/oled_term --contrast 0x40 --chargepump 0x10 &
oled_term: 21x16, rot=0, contrast=64, pump=16, source /dev/conmon
```

显示正常，啸叫明显减轻。再想更安静就把 `--contrast` 继续降（`0x20`
还能读，只是有点淡）。

**为什么不能靠"全屏不刷"解决**：啸叫在显示静态白字时也有，因为面板的
电荷泵一直在给 OLED 供电，只要有像素亮着就有电流。所以低对比度 +
低电荷泵是唯一真正压得下去的口子；列级刷新解决的是"打字时的咔咔声"。

---

## 5. 终端能力清单

| 能力 | 状态 |
|---|---|
| 可打印字符、`\n` `\r` `\t` | ✅ |
| 退格 `\b` / `0x7f` | ✅ 光标回退并擦字符 |
| 自动折行（21 列） | ✅ |
| 底部滚屏 | ✅ |
| `ESC[K` 清到行尾（NSH 每条命令后都发） | ✅ |
| `ESC[J` 清屏 / 清到屏尾 | ✅ |
| `ESC[A/B/C/D` 光标上下左右 | ✅ |
| `ESC[H` / `ESC[f` 光标定位 | ✅（只认行，列归零） |
| `ESC[;m` 颜色 / 属性 | ⚠️ 忽略（屏是单色） |
| 滚动缓冲区（回翻历史） | ❌ 没有，屏上只有当前 16 行 |

**为什么没有回翻历史**：RP2350 上要腾出几 KB 存历史行，还要一套
「屏幕视图 vs 缓冲区尾」的光标逻辑，而 16 行已经能看完一条 `ps` 的尾部。
真需要再看的话，`cat` 到文件里，`rpfm_fs get` 拿下来。

---

## 6. 和 `oled_console` 的分工

两个 app 都在 `/mnt/xipfs`，风格完全不同，别混：

| | `oled_console` | `oled_term` |
|---|---|---|
| 数据来源 | 一个文件 / `/dev/ol` FIFO | `/dev/conmon` |
| 排版 | 折行 + 只显示最后 16 行，一次性 | 真终端：光标、退格、ANSI、滚动 |
| 用途 | 看一段文本、自检图案、开关屏 | 当终端用 |
| 需不需要重定向 | 需要（`ps > /dev/ol`） | 不需要 |

屏幕只有一个，两个 app 同时跑会互相覆盖 —— 起一个之前先 `kill` 另一个。

---

## 7. 仍需要注意

1. **`/dev/conmon` 是全局的**，不区分是哪个任务写的，也无法反查来源。
   做终端够用；要做按任务分流就得再加一层。
2. **缓冲满了丢最旧**。如果某段输出特别长（比如 `cat` 一个 1 MB 文件），
   中间会被截掉一截，屏上只剩尾部 —— 这是设计选择，不是 bug。
3. **屏幕开着会有电荷泵啸叫**，白光越多越响。调试时不想听就
   `/mnt/xipfs/oled_term` 之前先 `oled_console --off`。
4. `SIG_DEFAULT` 没开（`sched/Kconfig` 的 `CONFIG_SIG_DEFAULT`），
   所以任何常驻 app 都要自己装信号处理，否则 `kill` 无效。
