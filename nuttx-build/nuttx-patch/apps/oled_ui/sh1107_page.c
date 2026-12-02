/* sh1107_page.c - SH1107 128x128 页刷新（给 LUMEN 的 lm_port_t.flush 用）
 *
 * 与 oled_term 的 sh1107.c 是同一套原语（逐字节 I2C 事务，照 refs 里三份
 * 参考代码），只是这里按 LUMEN 的约定只收「脏页位掩码」：
 *
 *     flush(ctx, fb, pages)      pages 的第 p 位 = 第 p 页要重画
 *
 * 为什么是整页而不是列段：上一轮试过列级局部刷新，页地址模式把一页拆成
 * 几段各自定位时落点会错位，屏幕上是裂开的字。整页写是参考代码唯一的
 * 写法，稳定第一。
 */
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>

#include <time.h>

#include <nuttx/i2c/i2c_master.h>

#include "enc.h"
#include "sh1107_page.h"

#define OLED_ADDR   0x3c
#define OLED_COLS   128
#define OLED_PAGES  16

static int s_fd = -1;
static int s_errors;
static bool s_suspended;
static uint32_t s_retry_ms;

/* 总线旁路记录。
 *
 * 这不是帧缓冲的副本，而是**真正交给 I2C 控制器的那批字节**：每次
 * ioctl(I2CIOC_TRANSFER) 成功后，把这段数据按它的页地址写进这里。
 * 所以它证明的是"驱动确实把这些像素发出去了"，包括分页、分块、
 * 列地址递增全部正确；帧缓冲只证明"UI 想画这些"。
 *
 * 面板是只写设备（SH1107 在 I2C 下没有读命令），拿不到面板里的真内容，
 * 所以这是没有摄像头时能做到的最接近"截图"的东西。
 */
static uint8_t s_wire[OLED_PAGES][OLED_COLS];
static uint16_t s_wire_valid;            /* 位掩码：哪些页被完整写过（16 页） */
static uint8_t s_wire_page;              /* 当前页地址，由 0xB0|n 决定 */
static uint8_t s_wire_col;

void sh1107_wire_snapshot(uint8_t *out, uint16_t *valid)
{
  memcpy(out, s_wire, sizeof(s_wire));
  *valid = s_wire_valid;
}

/****************************************************************************
 * 原始事务录制（给上位机模拟器用）
 *
 * 与 s_wire 的区别：s_wire 是解码后的位图；这里录的是**原始 I2C 消息
 * 字节**，每段前面加一个长度字节。上位机拿去做协议解析——命令字节怎么
 * 解释、数据怎么按页/列落位，全部在上位机重新走一遍。这样上位机是真正的
 * 从机模拟器，而不是读我算好的结果。
 ****************************************************************************/

#define TRACE_MAX 4096

static uint8_t  s_trace[TRACE_MAX];
static uint16_t s_trace_len;
static bool     s_trace_on;

static void trace_add(const uint8_t *buf, size_t len)
{
  if (!s_trace_on || len > 255)
    {
      return;
    }

  if (s_trace_len + 1 + len > TRACE_MAX)
    {
      s_trace_on = false;      /* 溢出停录，别把前面的好数据冲掉 */
      return;
    }

  s_trace[s_trace_len++] = (uint8_t)len;
  memcpy(&s_trace[s_trace_len], buf, len);
  s_trace_len = (uint16_t)(s_trace_len + len);
}

void sh1107_trace_begin(void)
{
  s_trace_len = 0;
  s_trace_on  = true;
}

void sh1107_trace_end(void)
{
  s_trace_on = false;
}

const uint8_t *sh1107_trace_data(uint16_t *len)
{
  *len = s_trace_len;
  return s_trace;
}

static void txn2(uint8_t ctrl, uint8_t byte)
{
  struct i2c_msg_s msg;
  struct i2c_transfer_s xfer;
  uint8_t buf[2];

  if (s_fd < 0)
    {
      return;
    }

  buf[0] = ctrl;
  buf[1] = byte;

  memset(&msg, 0, sizeof(msg));
  msg.addr      = OLED_ADDR;
  msg.frequency = 400000;
  msg.flags     = 0;
  msg.buffer    = buf;
  msg.length    = 2;

  xfer.msgv = &msg;
  xfer.msgc = 1;

  if (ioctl(s_fd, I2CIOC_TRANSFER, (unsigned long)&xfer) == 0)
    {
      trace_add(buf, 2);
    }
}

static void cmd3(uint8_t a, uint8_t b)
{
  struct i2c_msg_s msg;
  struct i2c_transfer_s xfer;
  uint8_t buf[3];

  if (s_fd < 0)
    {
      return;
    }

  buf[0] = 0x00;
  buf[1] = a;
  buf[2] = b;

  memset(&msg, 0, sizeof(msg));
  msg.addr      = OLED_ADDR;
  msg.frequency = 400000;
  msg.flags     = 0;
  msg.buffer    = buf;
  msg.length    = 3;

  xfer.msgv = &msg;
  xfer.msgc = 1;

  ioctl(s_fd, I2CIOC_TRANSFER, (unsigned long)&xfer);
}

/* 一页 128 字节，分 16 段每次 8 个数据字节灌进去。
 *
 * 为什么不是一条 129 字节的大消息：rp23xx_i2c_send() 填 FIFO 时是
 *
 *     for (i = 0; i < msg->length - 1; i++)
 *       while (!(i2c_reg_read(...STATUS) & TFNF)) ;
 *
 * 这个 while **没有超时**，看门狗只在写最后一个字节前才启动。硬件 FIFO 深度
 * 是 16，只要消息长度 ≥ 18 就必须等硬件腾位置；从机一旦把 SCL 拉住，循环
 * 永远不退出，应用直接挂死 —— 这就是"操作几次之后卡死"。
 *
 * 取 8 个数据字节（消息长 9）就永远填不满 FIFO，那条自旋一次都不会执行，
 * 每一段都只走"启动看门狗 → 写最后一字节 → 等信号量"这条有超时的路径。
 * 代价是一页 16 次 ioctl，仍比逐字节的 130 次少一个数量级。
 */
#define PAGE_CHUNK 8

static void page_burst(uint8_t page, const uint8_t *src)
{
  struct i2c_msg_s msg;
  struct i2c_transfer_s xfer;
  uint8_t cmd[4];
  uint8_t buf[1 + PAGE_CHUNK];
  int off;

  if (s_fd < 0)
    {
      return;
    }

  memset(&msg, 0, sizeof(msg));
  msg.addr      = OLED_ADDR;
  msg.frequency = 400000;
  msg.flags     = 0;
  xfer.msgv     = &msg;
  xfer.msgc     = 1;

  /* 页号 + 列地址 0，一条控制字节串搞定 */
  cmd[0] = 0x00;
  cmd[1] = (uint8_t)(0xb0 | page);
  cmd[2] = 0x10;
  cmd[3] = 0x00;

  msg.buffer = cmd;
  msg.length = 4;
  if (ioctl(s_fd, I2CIOC_TRANSFER, (unsigned long)&xfer) < 0)
    {
      /* 总线这一轮已经不健康了，剩下的段不必再试 */
      s_errors++;
      return;
    }

  trace_add(cmd, 4);

  /* 这一串是 0xB0|page 定页 + 0x10/0x00 定列 0，跟踪一下当前位置，
   * 后面的数据字节就按这个地址落到旁路缓冲里。 */
  s_wire_page = page;
  s_wire_col  = 0;

  /* 数据按 16 字节一段；页地址模式会自动递增列 */
  for (off = 0; off < OLED_COLS; off += PAGE_CHUNK)
    {
      int n = OLED_COLS - off;
      int i;

      if (n > PAGE_CHUNK)
        {
          n = PAGE_CHUNK;
        }

      buf[0] = 0x40;
      for (i = 0; i < n; i++)
        {
          buf[1 + i] = src ? src[off + i] : 0x00;
        }

      /* 段与段之间就是采样点：此刻 CPU 在等 I2C，读两个 SIO 位不要钱。
       * 一页 16 段 → 5 kHz 上下的采样率，转多快都不会漏格。 */
      enc_pump_hw();

      msg.buffer = buf;
      msg.length = 1 + n;
      if (ioctl(s_fd, I2CIOC_TRANSFER, (unsigned long)&xfer) < 0)
        {
          s_errors++;
          return;
        }

      trace_add(buf, (size_t)(1 + n));

      /* 事务成功之后才记：失败的那段没有真正上总线，记下来是假的。
       * 拷的是 buf[1..n]，也就是跟在这个 0x40 控制字节后的数据。 */
      for (i = 0; i < n && s_wire_col < OLED_COLS; i++)
        {
          s_wire[s_wire_page][s_wire_col++] = buf[1 + i];
        }
    }

  if (s_wire_col >= OLED_COLS)
    {
      s_wire_valid |= (uint16_t)(1u << page);
    }
}

int sh1107_errors(void)
{
  return s_errors;
}

/* 熔断状态对外可见：--walk 的判据里要区分"面板真的没问题"和
 * "面板被熔断器挂起了所以一条都没发"。 */
int sh1107_suspended(void)
{
  return s_suspended ? 1 : 0;
}

/* 参考代码的 25 条初始化命令，顺序一致 */
static const uint8_t g_init[] =
{
  0xae,
  0xd5, 0x50,
  0xa8, 0x7f,
  0xd3, 0x00,
  0x40,
  0x8d, 0x14,
  0x20, 0x02,
  0xa0,
  0xc0,
  0xda, 0x12,
  0x81, 0x50,      /* 对比度：0x7f 是满档，白屏啸叫最响；0x50 折中 */
  0xd9, 0x22,
  0xdb, 0x37,
  0xa4,
  0xa6,
  0xaf,
};

int sh1107_open(void)
{
  size_t i;

  if (s_fd >= 0)
    {
      return 0;
    }

  s_fd = open("/dev/i2c0", O_RDWR);
  if (s_fd < 0)
    {
      printf("sh1107: open /dev/i2c0: %d\n", errno);
      return -1;
    }

  for (i = 0; i < sizeof(g_init); i++)
    {
      txn2(0x00, g_init[i]);
    }

  return 0;
}

void sh1107_close(void)
{
  if (s_fd >= 0)
    {
      close(s_fd);
      s_fd = -1;
    }
}

void sh1107_contrast(uint8_t v)
{
  cmd3(0x81, v);
}

/* 0xAE = 面板休眠（保持 GRAM），0xAF = 点亮。
 * LUMEN 在"长按回主页"和自动休眠时会把 panel_power 关掉，如果不真的发
 * 这条命令，屏会停在最后一帧不动 —— 看上去和卡死一模一样。 */
void sh1107_display(int on)
{
  txn2(0x00, on ? 0xaf : 0xae);
}

void sh1107_clear(void)
{
  uint8_t page;

  for (page = 0; page < OLED_PAGES; page++)
    {
      page_burst(page, NULL);
    }
}

static uint32_t now_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

/* 只写 pages 位掩码里点到的页。整页 128 字节写满，一次定位。
 *
 * 失败 3 次就暂停写入：I2C 一旦进入"每笔都等满 20 ms 看门狗"的状态，
 * 一页 16 笔 × 20 ms = 320 ms，整屏 16 页 5 秒，看上去就是应用死了，
 * 而实际上主循环还在转。
 *
 * **暂停必须是暂停，不能永久锁死。** 早先这里写成一旦 s_errors>=3 就永远
 * return，结果只要开机阶段碰到一次瞬时错误，这一整次运行就再也不写屏了：
 * 应用活着、屏幕定在最后一帧，从外面看就是"卡死"。现在改成停 1 秒之后
 * 放行一次试探，坏的总线最多让画面变卡，不会变哑。 */
void sh1107_flush_pages(const uint8_t *fb, uint16_t pages)
{
  uint8_t p;

  if (s_fd < 0)
    {
      return;
    }

  if (s_suspended)
    {
      if ((uint32_t)(now_ms() - s_retry_ms) < 1000u)
        {
          return;
        }

      s_suspended = false;
      s_errors    = 0;
    }

  for (p = 0; p < OLED_PAGES; p++)
    {
      if ((pages & (1u << p)) == 0)
        {
          continue;
        }

      page_burst(p, fb + (size_t)p * OLED_COLS);

      if (s_errors >= 3)
        {
          /* 这里**只记状态，不打印**。
           *
           * 熔断每秒会重新进来一次，总线真的坏了就是每秒一行 printf。
           * /dev/ttyACM0 的发送缓冲在没人读时会写满，写满之后 write()
           * 阻塞 —— 主循环卡死、屏幕冻结，而外部一读串口就又"活两下"。
           * 这个症状被误判过很多次"编码器/UI 死机"。
           *
           * 错误计数对外可读（sh1107_errors()），--walk 的判据里已经用它；
           * 需要现场看日志时用 --dump 写文件，不要往控制台打。 */
          s_suspended = true;
          s_retry_ms  = now_ms();
          return;
        }
    }
}
