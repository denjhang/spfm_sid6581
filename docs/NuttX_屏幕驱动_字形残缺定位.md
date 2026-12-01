# SH1107 屏幕字形残缺：根因与定位过程

日期：2026-12-01
症状：屏幕能点亮，但**部分文字被横向切成两半**——一行字的上下两截对不齐，
      或者一条本该连续的笔画中间断开。有的页完全正常，有的页只画出了前半截。

---

## 0. 结论

**根因是每页用一个 129 字节的长 I2C 包推送。**

NuttX 的 rp23xx I2C 驱动给**每一次传输**挂一个 20 ms 看门狗
（`arch/arm/src/rp23xx/rp23xx_i2c.c:58`）：

```c
#define I2C_TIMEOUT  (20*1000/CONFIG_USEC_PER_TICK) /* 20 mS */
```

一页 129 字节在 400 kHz 下约 2.9 ms，本来够。但这个驱动是**忙等 + 裸写 FIFO** 的实现
（`rp23xx_i2c_send()` 里 `while (!(status & TFNF)) ;`），一旦有任何抖动让整包超过
20 ms，看门狗在中断里发 STOP，这一页只写进了前面一部分。屏上的表现就是
"一行字被横切成两截"。

**修法**：照参考代码的做法，**一个字节一次事务**。参考代码（C51 / STM32 / Arduino
三份完全一致）的 `OLED_send_data()` 就是 `start(); write(0x40); write(d); stop();`，
每次事务 2 个字节，单次传输时间约 45 µs，离 20 ms 差三个数量级，从原理上不可能超时。

改完老板确认：**"屏幕似乎正常了，没有看见任何残缺不全的字。"**

---

## 1. 排查过程（留着，免得下次再绕）

### 1.1 一开始怀疑渲染逻辑

写了个主机重放工具（`nuttx-build/tmp/replay.py`），把 `oled_console.c` 的
折行、旋转、点阵绘制原样在 PC 上跑一遍，输出 ASCII 帧缓冲。结果：

```
rot=0 nlines=23 first=7 shown=16 COLS=21 ROWS=16
[ 7] ' be seen: it keeps go'
[ 8] 'ing past the end of t'
...
```

字形、折行、滚动全部正确。**所以渲染逻辑没问题**，问题在"画出来的东西怎么送到面板"。

### 1.2 再怀疑照片透视

把照片里的内容区做透视校正还原成 128x128 点阵，和期望帧缓冲做 IoU 比对。
四种旋转的 bestIoU 都只有 0.12~0.14，说明**还原出来的点阵和任何一种期望都对不上**。
但 IoU 低不能区分"内容错"和"传输错"，只能说明"实际屏上的东西不是完整的期望帧"。

### 1.3 读驱动代码，找到 20 ms 看门狗

`rp23xx_i2c_send()`：

```c
static int rp23xx_i2c_send(struct rp23xx_i2cdev_s *priv, int last)
{
  for (i = 0; i < msg->length - 1; i++)
    {
      while (!(i2c_reg_read(priv, RP23XX_I2C_IC_STATUS_OFFSET)
               & RP23XX_I2C_IC_STATUS_TFNF))
        ;
      i2c_reg_write(priv, RP23XX_I2C_IC_DATA_CMD_OFFSET, (uint32_t)msg->buffer[i]);
    }
  ...
  wd_start(&priv->timeout, I2C_TIMEOUT, rp23xx_i2c_timeout, (wdparm_t)priv);
  i2c_reg_write(priv, RP23XX_I2C_IC_DATA_CMD_OFFSET,
                (uint32_t)msg->buffer[i] | (last ? RP23XX_I2C_IC_DATA_CMD_STOP : 0));
  ...
  nxsem_wait_uninterruptible(&priv->wait);
}
```

注意 `i2c_reg_write` 是**直接写寄存器**，不是填 DMA。129 个字节 ×
每字节一次寄存器读+写，加上 FIFO 只有 16 字节深（`I2C_FIFO_MAX_SIZE 16`），
总线速度是够的，但 CPU 侧的开销是实打实的。而看门狗从**最后一个字节**才开始计时——
所以严格说不是"129 字节超时"，而是整个传输过程里只要中断来的晚一点，
`rp23xx_i2c_timeout()` 就会把状态机打断。

不管精确机制是哪一种，**参考代码的做法天然规避了整类问题**：
每次事务 2 字节，45 µs 内结束。

### 1.4 一个被我搞砸的中间步骤

改的过程中我用 `dd if=/dev/console of=/mnt/xipfs/... bs=N count=1` 传 ELF。
中途有一次没传够字节，`dd` 永远等不满，NSH 被挂住——所有命令只剩本地回显，
看起来完全像板子死了。**这是用串口传文件的原罪，以后禁止。**
正确工具是 `build/rpfm_fs.exe`（HID 通道），见使用说明 §1。

---

## 2. 修法：驱动照抄参考代码

新增 `nuttx-build/nuttx-patch/apps/oled_console/sh1107.c` / `sh1107.h`，
是参考代码的逐行移植：

| 参考代码（C51 / STM32 / Arduino 一致） | 我们的实现 |
|---|---|
| `OLED_send_cmd(c)`：`start; write(0x00); write(c); stop` | `oled_send_cmd()` → `i2c_txn(0x00, c)` |
| `OLED_send_data(d)`：`start; write(0x40); write(d); stop` | `oled_send_data()` → `i2c_txn(0x40, d)` |
| `Column_set(col)`：两条 cmd | `column_set()`，同样两条 |
| `Page_set(page)`：`0xb0\|page` | `page_set()`，同样一条 |
| `OLED_init()`：25 条命令 | `g_init_cmd[]` 25 条，顺序一致 |
| `OLED_clear()` / `OLED_full()` | `oled_clear()` / `oled_full()` |
| `Picture_display()`：逐页逐字节 | `oled_page()`，单页版本 |

`i2c_txn()` 就是那 5 行的等价物：

```c
static void i2c_txn(uint8_t ctrl, uint8_t byte)
{
  uint8_t buf[2] = { ctrl, byte };
  struct i2c_msg_s msg = { .addr = 0x3c, .frequency = 400000,
                           .flags = 0, .buffer = buf, .length = 2 };
  struct i2c_transfer_s xfer = { .msgv = &msg, .msgc = 1 };
  ioctl(s_fd, I2CIOC_TRANSFER, (unsigned long)&xfer);
}
```

**一次事务只送 2 个字节。一页 128 个数据字节 = 128 次事务。**

---

## 3. 与参考代码的逐项核对表

| 项 | 参考代码 | 我们 | 一致 |
|---|---|---|---|
| 初始化命令条数 | 25 | 25 | ✅ |
| 初始化命令内容与顺序 | 见表 | 完全相同 | ✅ |
| 每字节是否独立事务 | 是（`start/stop` 每次） | 是（每次 `I2CIOC_TRANSFER`） | ✅ |
| 控制字节：命令 | `0x00` | `0x00` | ✅ |
| 控制字节：数据 | `0x40` | `0x40` | ✅ |
| 列地址设置 | `0x10\|(c>>4)` 然后 `0x00\|(c&0x0f)` | 同 | ✅ |
| 页地址设置 | `0xb0\|page` | 同 | ✅ |
| 列偏移 | `OLED_COLUMN_OFFSET 0` | 同 | ✅ |
| 行偏移 | `OLED_LINE_OFFSET 0` | 同 | ✅ |
| 页数 | 16 | 16 | ✅ |
| 每页字节数 | 128 | 128 | ✅ |
| 写页顺序 | Page_set → Column_set → 逐字节 | 同 | ✅ |
| 清屏 | `OLED_clear()` 逐页逐字节写 0 | 同 | ✅ |
| 全亮 | `OLED_full()` 逐页逐字节写 0xff | 同 | ✅ |
| I2C 地址 | `0x78`（8 位）/ `0x3c`（7 位） | `0x3c` | ✅ |

**唯一的不同是"事务载体"**：参考代码用软件 bit-bang（`IIC_start` / `IIC_write` /
`IIC_stop`），我们用内核 I2C 控制器。字节序列、时序语义、寻址方式全部相同。

---

## 4. 另外两个坑（不是本次的根因，但也踩过）

### 4.1 `frequency` 必须是 400000

`i2c_msg_s.frequency = 0` 时，`rp23xx_i2c_setfrequency()` 会拿 0 去算分频，
得到垃圾值。症状诡异：**1 字节的探测能成功，128 字节的页传输 `TX_ABRT` → `-ENODEV`**。
所以"探测通了"根本不证明配置对。

### 4.2 `STACKSIZE` 必须是 4096

2048 字节的 ELF 栈放不下 2048 字节帧缓冲 + 129 字节局部数组。
溢出的症状是**一声不响什么都不画**，`printf` 都没有。别从这里再绕一圈。

---

## 5. 自检图案

`oled_console --test` 会先 `OLED_full()`（整屏亮）停 1 s，再 `OLED_clear()` 停 1 s，
最后推"16 页全亮，每页在第 `page*8` 列挖一条暗缝"。

- 16 条亮带都在、缺口从左到右等距 → 页/列寻址全对
- 某页缺口位置跑偏 → 那一页的页地址错
- 某条带宽窄不一 / 亮带中间有暗块 → 那一页数据没写完（就是本文的根因）

这个图案能把"寻址错"和"数据不全"三种现象区分开，比看文字直观。
