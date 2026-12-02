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

## 4. 啸叫：对比度与电荷泵

耳朵贴近能听到连续的"咔"声，不是屏幕在扫描，而是**每次 I2C 事务都让
面板的驱动电流抖一下**，叠加电荷泵本身的开关频率。

### 4.1 已经试过、**失败**的：列级局部刷新

想法是从"按页比对"再细一层，扫到列级只写连续变化的列段（一个字符 6 列），
把 130 次事务降到 8 次。**上板后出现裂开的不完整的字，已整体退回。**

失败原因不能百分百确定，最可能是页地址模式（`0x20, 0x02`）的自动递增列
在这些模块上不可靠：**一次定位 + 一次写满 128 字节**是参考代码一直用的
写法，稳定；把一个页拆成几段、每段重新定列，段与段的落点会错位，屏幕上
就是文字被横向切开。

现在的做法回到整页写，只跳过完全没变的页：

```c
if (memcmp(s_shadow[page], s_fb[page], 128) != 0)
  {
    ot_oled_page(page, s_fb[page]);     /* 一次定位 + 写满 128 字节 */
  }
```

> 教训：`ot_oled_page_range()` 还留在驱动里，但**不要用**。
> 同一个面板上，"参考代码怎么写"比"我以为能省多少事务"可靠得多。

### 4.2 对比度（有效，建议用）

`--contrast <0..255>` 改 `0x81`。默认 **`0x7f`** 是参考代码的满档，
也是白光最亮、电流最大、啸叫最响的一档。u8g2 的 SH1107 128x128 用的是
`0x2f`，比我们低得多。`0x40` 肉眼仍然清楚，啸叫明显小。

### 4.3 电荷泵（有效，建议用）

`--chargepump <0..0x14>` 改 `0x8d`。`0x14` = 开且驱动能力最大（参考代码
默认）。`0x10` = 开但电流小一档。设 `0x00` 会关掉电荷泵，屏全黑，
只在"我要彻底静音"时才用。

实测的组合：

```
nsh> /mnt/xipfs/oled_term --contrast 0x40 --chargepump 0x10 &
oled_term: 21x16, rot=0, contrast=64, pump=16, source /dev/conmon
```

显示正常（`free` / `uname -a` / `date` 用 TERMLOG 逐行核对过），啸叫明显减轻。
再想更安静就把 `--contrast` 继续降（`0x20` 可读，偏淡）。

**为什么静止画面也有啸叫**：只要还有像素亮着，电荷泵就得供电，电流就在。
所以能压的是对比度和电荷泵这两档；"少刷屏"只能去掉打字/输出时叠加的那层咔。

### 4.4 启动时整屏清一次（必须）

`ot_oled_clear()` 在开屏后立刻做一次全 16 页写 0，然后才进差异刷新。

不做这一步会出问题：清屏后帧缓冲和影子缓冲都是全 0，差异比对认为
"没有变化"，一个字节都不发；而面板 GRAM 里还留着上一个 app
（`oled_console --test` 的白屏、上一个 `oled_term` 的字）的内容，
新旧叠加，看起来就是"裂开的不完整的字"。

实测：先用 `oled_console --test` 把整屏刷成白色，再启 `oled_term`，
屏幕干净、无残影。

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

---

## 附：Console 页一直是空的（2026-12-02 修）

用户报：**"控制台这个打开只有时间显示，还有 WiFi 图标和电池图标，底下的内容
就是完全空的"**。

三个真因叠在一起，任何一个都足以让整页全空：

**a. 进页面时把积压读掉扔了。** `term_enter()` 里是

```c
while (read(s_monfd, junk, sizeof(junk)) > 0) { }
```

读出来就丢。而 `/dev/conmon` 是 4096 字节的**流**（读过就没了），屏幕只有
`T_COLS x T_ROWS = 21 x 14` 个字符。进页面那一刻把历史扔掉，之后正常运行
期间没人再往控制台打东西，页面就永远空着。

**b. 离开页面时把 fd 关了。** `term_leave()` 里 `close(s_monfd)`。
所以离开 Console 页之后**再也没有人抽 conmon**，下次进去只能看到空白。

**c. 只在页面里抽，主循环不抽。** 上面两条的前提都是"在页面里才读"。
控制台输出发生在任何页面、任何时刻，抽水管必须是常开的。

### 修法：开机就抽，主循环每轮抽，2 KB 环形缓冲

```c
#define HIST_MAX  2048
static uint8_t  s_hist[HIST_MAX];
static uint32_t s_hist_total;   /* 开机以来累计追加的字节数 */
static uint32_t s_fed;          /* 已喂给屏幕的字节数 */
```

- `main()` 里 `s_monfd = open(MON_PATH, O_RDONLY|O_NONBLOCK)`，**只开一次**；
- 主循环每轮 `hist_pump()`：把 conmon 抽干，字节按环形写进 `s_hist`；
- `term_enter()`：`s_fed` 退回到"最近 2 KB 的起点"，`hist_replay()` 从头喂一遍
  —— 屏幕自然滚屏，最后留下的正好是最近一屏；
- `term_leave()`：**不 close**，只把 `s_fed` 记到当前位置，下次进来接着喂；
- `term_update()`：调一次 `hist_replay()`，增量跟上。

环形缓冲满了会丢最旧的字节（`s_fed < start` 时直接跳到 `start`），这是终端
该有的行为 —— 保留最近的 2 KB，而不是永远保留开头。

### 判据

`WSHOT01`（Console 页截图）从 **698 个亮像素、内容只占上半屏** 变成
**1229 个亮像素、整屏到 y=100 都有内容**。用户要求"至少要保存一两 KB"，
现在存的就是 2 KB。

---

## 附二：Console 页要能上下翻（2026-12-02 补完）

用户原话：**"左右旋钮本来是上下滚动的，上下滚动也没做"**、**"触摸屏进去能
进去、能退出、能滚动"**。之前 Console 页的功能只做了一半 —— 能进去、能看，
但旋钮什么都不做。

### 结构

```c
#define SB_LINES  64
static char s_sb[SB_LINES][T_COLS + 1];   /* 滚屏环：被顶出去的行 */
static char s_scr[T_ROWS][T_COLS + 1];    /* 当前视口 21 x 14 */
static int  s_scroll;                     /* 往回翻了多远，0 = 跟随最新 */
```

- `hist_pump()`：主循环每轮把 `/dev/conmon` 抽干，字节**直接**喂进终端状态机
  （没有中间缓冲 —— 见下面"bss 上限"那节）。
- `t_scroll()`：视口顶行被挤出去时，先 `memcpy` 进 `s_sb` 环，再上卷视口。
  **这就是"历史真的存下来了"**：64 行 × 22 字节 = 1408 B。
- `term_key()`：上翻 `s_scroll++`，下翻 `s_scroll--`，夹紧在 `[0, s_sb_count]`。
- `term_render()`：`first = (s_sb_count + T_ROWS) - T_ROWS - s_scroll`，
  从逻辑流第 `first` 行开始画 14 行。`t_line(idx)` 负责把逻辑行号映射到
  「环」或「视口」。

翻页时右上角画一个 `-N` 指示（回退了几行），光标只在 `s_scroll == 0`
（跟随最新）时才画 —— 翻历史时光标会指到错的行上，那比不画更糟。

### bss 上限：NuttX ELF 装载器不会报错，只会说 command not found

最初实现是**两份**缓冲：`hist[2048]` 字节流 + `sb[192][22]` 滚屏环。
bss 从 16,956 涨到 **23,244**，`/mnt/xipfs/oled_ui` 直接
`nsh: command not found` —— 一行错误都没有，看起来像文件不存在。

合并成一份滚屏环（64 行）之后 bss 是 **18,372**，能加载。所以：

| bss | 结果 |
|---|---|
| 16,952 | 正常 |
| 18,372 | 正常 |
| 23,244 | command not found |
| 29,244 | command not found |

上限落在 18–23 KB 之间。**凡是给这个 app 加静态数组，先看 `arm-none-eabi-size`。**
想加更多历史就必须把缓冲挪到堆上（`malloc`），静态数组这条路走不通。

### 走查覆盖

`g_walk[]` 里 Console 页现在有六步：

```
OK on Console
WK_CHECK  console page (depth=2, title=Console)
WK_PREV   scroll up 1 (history)
WK_PREV   scroll up 2
WK_DUMP   console scrolled screenshot      <- WSHOT01
WK_NEXT   scroll down 1
WK_NEXT   scroll down 2 (back to live)
WK_CHECK  console back to live
WK_DUMP   console screenshot               <- WSHOT02
```

实测证据：

| 截图 | 内容 | 亮像素 |
|---|---|---|
| WSHOT01 | 翻上去 2 行后的历史 | 1470 |
| WSHOT02 | 回到最新，右上角有 `-2` 指示 | 1330 |

两张内容不同、`wire` 摘要不同，说明翻页真的换了行，不是画了个装饰。

### 旋钮退出 Console 页

Console 页的 `term_key()` **只消费 `lm_ev_step()` 为真的方向事件**
（`LM_PRESS` / `LM_REPEAT`），`LM_LONG` 原样放行给框架。所以长按回主页的
手势仍然生效：`dispatch()` 里 `LM_KEY_BACK + LM_LONG` 在页面 key 之前处理。
之前"进去出不来"是因为 `term_key` 干脆没实现，方向键也被 `return false`
放给了默认逻辑 —— 现象是旋钮和长按都像死了一样。
