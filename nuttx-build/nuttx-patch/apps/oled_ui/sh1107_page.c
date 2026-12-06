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
static int s_fails;          /* 连续失败的重试探路轮数 */
static bool s_recovering;    /* 正在做深度恢复，期间绕过熔断 */
static bool s_need_full;     /* 深度恢复把 GRAM 清了，下一帧必须整屏重发 */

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

/* 写面板第 page 页、第 start 列起的 len 列。
 *
 * 90 / 270 旋转之后，一个脏的逻辑页只对应面板上的 8 列，而这 8 列横跨全部
 * 16 个面板页。整页 128 字节写会浪费 16 倍带宽，所以这里要能只写一段。
 * 列地址是 0x10|高4位、低4位两条（SH1107 的列地址只有 7 位）。 */
static void page_burst_span(uint8_t page, const uint8_t *src,
                            int start, int len)
{
  struct i2c_msg_s msg;
  struct i2c_transfer_s xfer;
  uint8_t cmd[4];
  uint8_t buf[1 + PAGE_CHUNK];
  int off;
  int end = start + len;

  if (s_fd < 0)
    {
      return;
    }

  if (start < 0) start = 0;
  if (end > OLED_COLS) end = OLED_COLS;
  if (start >= end)
    {
      return;
    }

  memset(&msg, 0, sizeof(msg));
  msg.addr      = OLED_ADDR;
  msg.frequency = 400000;
  msg.flags     = 0;
  xfer.msgv     = &msg;
  xfer.msgc     = 1;

  /* 页号 + 列地址，一条控制字节串搞定 */
  cmd[0] = 0x00;
  cmd[1] = (uint8_t)(0xb0 | page);
  cmd[2] = (uint8_t)(0x10 | ((start >> 4) & 0x0f));
  cmd[3] = (uint8_t)(start & 0x0f);

  msg.buffer = cmd;
  msg.length = 4;
  if (ioctl(s_fd, I2CIOC_TRANSFER, (unsigned long)&xfer) < 0)
    {
      /* 总线这一轮已经不健康了，剩下的段不必再试 */
      s_errors++;
      return;
    }

  trace_add(cmd, 4);

  /* 这一串是 0xB0|page 定页 + 列地址，跟踪一下当前位置，
   * 后面的数据字节就按这个地址落到旁路缓冲里。 */
  s_wire_page = page;
  s_wire_col  = (uint8_t)start;

  /* 数据按 8 字节一段；页地址模式会自动递增列 */
  for (off = start; off < end; off += PAGE_CHUNK)
    {
      int n = end - off;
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

  /* 只有"整页 128 列都写过"才置有效位。90/270 是分段写，累计列数
   * 记不准（同一列可能被写多次），宁可少报也不假报 —— 这个标志只用于
   * 走查日志里区分"某页一次都没发"和"发过"。 */
  if (len >= OLED_COLS)
    {
      s_wire_valid |= (uint16_t)(1u << page);
    }
}

/* 逻辑帧 -> 面板页（只算，不发）。
 *
 * SH1107 的 GRAM 是页格式：一个字节 = 一列里纵向 8 个像素。所以旋转
 * 不能靠调面板寄存器解决（那只能做 0/180），必须自己转置：
 *
 *   面板像素 (col, page*8 + b)  <-  逻辑像素 (lx, ly)
 *     0    : lx = col,      ly = Y
 *     90   : lx = Y,        ly = 127 - col
 *     180  : lx = 127 - col,ly = 127 - Y
 *     270  : lx = 127 - Y,  ly = col
 *
 * 90 / 270 下 8 个 bit 来自逻辑上**同一行**的 8 个相邻列，所以一个逻辑页
 * （8 行）整体变成面板的 8 列 —— 这正是"脏页掩码在 90/270 下失去局部性"
 * 的原因。 */
void sh1107_page_bytes(const uint8_t *fb, int rot, int page, uint8_t *out)
{
  int col;
  int b;

  memset(out, 0, OLED_COLS);

  for (col = 0; col < OLED_COLS; col++)
    {
      uint8_t v = 0;
      int y = page * 8;

      for (b = 0; b < 8; b++)
        {
          int lx;
          int ly;

          switch (rot)
            {
              case 90:  lx = y + b;       ly = OLED_COLS - 1 - col; break;
              case 180: lx = OLED_COLS - 1 - col; ly = OLED_COLS - 1 - (y + b); break;
              case 270: lx = OLED_COLS - 1 - (y + b); ly = col;       break;
              default:  lx = col;         ly = y + b;                 break;
            }

          if (fb[(ly >> 3) * OLED_COLS + lx] & (1u << (ly & 7)))
            {
              v |= (uint8_t)(1u << b);
            }
        }

      out[col] = v;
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

int sh1107_fail_streak(void)
{
  return s_fails;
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

/* 上电/复位后先敲总线。
 *
 * **这是"软复位之后屏幕不动，只有彻底断电才好"的直接原因。**
 *
 * 软复位（reboot / 看门狗）不会断面板的 VCC，所以面板内部状态原封不动：
 * 它可能正卡在一次传输里、拉着 SDA/SCL 不放，或者 GRAM 与列地址指针停在
 * 乱处。这种情况下后面那 25 条初始化命令根本到不了它 —— 从机不应答，
 * 主机看到的就是"屏幕定住"，而重新上电把面板自己的复位电路触发一遍，
 * 一切又正常了。
 *
 * NuttX 的 CONFIG_I2C_RESET 已经打开，`I2CIOC_RESET` 会：
 *   1. 把两根线临时切成 GPIO；
 *   2. 敲最多 9 个 SCL 脉冲，让卡住的从机把没发的位移出去；
 *   3. 发一个 START + STOP 复位从机状态机；
 *   4. 切回 I2C 功能并复位 I2C 外设。
 *
 * 所以每次 open 都先来一遍 —— 健康路径上它只花几十微秒，总线本来就自由。
 * 返回失败不拦路：有的实现不检查返回值，面板可能照样能用。 */

static void sh1107_bus_reset(void)
{
  if (s_fd < 0)
    {
      return;
    }

  (void)ioctl(s_fd, I2CIOC_RESET, 0);
}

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

  /* 先清总线，再初始化面板。顺序不能反：总线还卡着的时候什么命令都发不出去。 */

  sh1107_bus_reset();

  for (i = 0; i < sizeof(g_init); i++)
    {
      txn2(0x00, g_init[i]);
    }

  return 0;
}

/* 深度恢复：把面板当成刚上电重新初始化一遍。
 *
 * 普通熔断（flush_guard）只是"停一秒再试"，它假设总线自己会好。但静电
 * 打一下、面板供电瞬间塌陷之后，面板内部的电荷泵和 GRAM 状态都可能乱，
 * 这时候继续按脏页刷新只会一直失败 —— 表现就是"画面定住了再也不动"。
 *
 * 这里做三件事：重发 25 条初始化命令（相当于 0xAE → 配置 → 0xAF）、
 * 清 GRAM、把错误计数和熔断状态全部归零。调用方拿到 0 之后应该置
 * force_full 让下一帧整屏重发。
 *
 * 返回 0 表示恢复后总线是通的（至少最后一条命令发出去了）。 */
int sh1107_recover(void)
{
  size_t i;

  if (s_fd < 0 && sh1107_open() < 0)
    {
      return -1;
    }

  s_recovering = true;
  s_errors     = 0;

  /* 深度恢复也必须先敲总线：走到这里通常就是"每次事务都失败"，
   * 而从机卡住正是失败的原因。不清总线，重发 25 条命令一样没人应答。 */

  sh1107_bus_reset();

  for (i = 0; i < sizeof(g_init); i++)
    {
      txn2(0x00, g_init[i]);
    }

  sh1107_clear();

  s_suspended  = false;
  s_fails      = 0;
  s_recovering = false;

  /* 重初始化把 GRAM 清了，下一帧必须整屏重发，否则屏上是黑的。
   * 这里不依赖调用方记得置 force_full —— flush 自己认这个标志。 */
  s_need_full  = true;

  return s_errors == 0 ? 0 : -1;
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
      page_burst_span(page, NULL, 0, OLED_COLS);
    }

  memset(s_wire, 0, sizeof(s_wire));
  s_wire_valid = 0;
}

static uint32_t now_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

/* 总线熔断 + 三级退避。
 *
 * I2C 一旦进入"每笔都等满 20 ms 看门狗"的状态，一页 16 笔 × 20 ms = 320 ms，
 * 整屏 16 页 5 秒，看上去就是应用死了，而实际上主循环还在转。
 *
 * **熔断必须是"暂停"而不是"锁死"。** 早先这里写成一旦 s_errors>=3 就永远
 * return，结果开机阶段碰到一次瞬时错误，这一整次运行就再也不写屏了：
 * 应用活着、屏幕定在最后一帧，从外面看就是"卡死"。
 *
 * 三级响应（s_fails = 连续探测失败的轮数）：
 *
 *   1 轮    停 1 秒再试                    瞬时干扰
 *   2 轮    停 3 秒再试                    线还在抖
 *   >=3 轮  整片重新初始化 + 清屏 + 整屏重发   面板内部状态乱了
 *
 * 计数在"这一轮真的写出去了"时清零，所以偶发错误永远不会累积到深度恢复。
 */
static int flush_guard(void)
{
  if (s_errors < 3)
    {
      return 0;
    }

  s_suspended = true;
  s_retry_ms  = now_ms();

  if (s_fails < 3)
    {
      s_fails++;
    }

  return 1;
}

void sh1107_flush_pages(const uint8_t *fb, uint16_t pages, int rot)
{
  static const uint16_t backoff_ms[] = { 1000, 3000, 3000 };
  uint8_t tmp[OLED_COLS];
  int p;
  int q;

  if (s_fd < 0)
    {
      return;
    }

  /* 深度恢复把 GRAM 清了，这一帧无论 pages 说什么都得整屏重发。 */
  if (s_need_full)
    {
      s_need_full = false;
      pages       = 0xffff;
    }

  if (s_suspended && !s_recovering)
    {
      int idx = s_fails < 1 ? 0 : (s_fails > 3 ? 2 : s_fails - 1);

      if ((uint32_t)(now_ms() - s_retry_ms) < backoff_ms[idx])
        {
          return;
        }

      if (s_fails >= 3)
        {
          /* 连续三轮都失败：不能只"再试一次"了，面板的电荷泵/GRAM 状态
           * 可能已经乱了。整片重初始化，调用方会在下一次 tick 看到
           * force_full 并整屏重发。 */
          sh1107_recover();
        }
      else
        {
          s_suspended = false;
          s_errors    = 0;
        }
    }

  switch (rot)
    {
      case 90:
      case 270:
        /* 逻辑行 -> 面板列。一个脏的逻辑页 = 8 行 = 面板上的 8 列，横跨
         * 全部 16 个面板页。
         *
         * **相邻的脏页必须合并成一段再写。** 16 页全脏时逐页各写 8 列是
         * 16×16 = 256 组"定位+数据"，比整屏写还慢一倍；合并之后只剩一段
         * 128 列，就是原来的整屏开销。只脏一页时则只有 16×(定位+8 字节)，
         * 比整屏省 15/16。 */
        for (p = 0; p < OLED_PAGES; p++)
          {
            sh1107_page_bytes(fb, rot, p, tmp);

            if (rot == 270)
              {
                /* q 的列区间是 [8q, 8q+8)，按 q 升序扫就是列升序 */
                for (q = 0; q < OLED_PAGES; )
                  {
                    int q0;

                    if ((pages & (1u << q)) == 0)
                      {
                        q++;
                        continue;
                      }

                    for (q0 = q; q0 + 1 < OLED_PAGES &&
                         (pages & (1u << (q0 + 1))) != 0; q0++)
                      {
                      }

                    page_burst_span((uint8_t)p, tmp, q * 8, (q0 - q + 1) * 8);

                    if (flush_guard())
                      {
                        goto done;
                      }

                    q = q0 + 1;
                  }
              }
            else
              {
                /* rot 90：q 的列区间是 [120-8q, 128-8q)，q 降序才是列升序 */
                for (q = OLED_PAGES - 1; q >= 0; )
                  {
                    int q0;

                    if ((pages & (1u << q)) == 0)
                      {
                        q--;
                        continue;
                      }

                    for (q0 = q; q0 - 1 >= 0 &&
                         (pages & (1u << (q0 - 1))) != 0; q0--)
                      {
                      }

                    /* 逻辑第 q 页的行 [8q, 8q+8) 落在面板列
                     * [128-8(q+1), 127-8q]；q0 <= q 是区间下端。 */
                    page_burst_span((uint8_t)p, tmp, OLED_COLS - 8 * (q + 1),
                                    (q - q0 + 1) * 8);

                    if (flush_guard())
                      {
                        goto done;
                      }

                    q = q0 - 1;
                  }
              }
          }
        break;

      case 180:
        /* 整页落到对面一页，页号与 bit 顺序都反了；掩码仍然精确。 */
        for (q = 0; q < OLED_PAGES; q++)
          {
            if ((pages & (1u << q)) == 0)
              {
                continue;
              }

            p = OLED_PAGES - 1 - q;
            sh1107_page_bytes(fb, 180, p, tmp);
            page_burst_span((uint8_t)p, tmp, 0, OLED_COLS);

            if (flush_guard())
              {
                goto done;
              }
          }
        break;

      default:
        for (p = 0; p < OLED_PAGES; p++)
          {
            if ((pages & (1u << p)) == 0)
              {
                continue;
              }

            page_burst_span((uint8_t)p, fb + (size_t)p * OLED_COLS, 0,
                            OLED_COLS);

            if (flush_guard())
              {
                goto done;
              }
          }
        break;
    }

done:
  /* 这一轮真的写出去了就把连续失败计数清零 —— 熔断必须能自愈，
   * 否则攒够三次就永远走深度恢复那条路。 */
  if (s_errors < 3)
    {
      s_fails = 0;
    }
}
