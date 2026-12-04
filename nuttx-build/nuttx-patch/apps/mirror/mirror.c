/* mirror.c - 投屏消费者（板端 ELF 应用）
 *
 * ## 作用
 *
 * 把 oled_ui 写进共享内存的整帧，切成 54 个 chunk 推进环形缓冲，
 * 由 rpfm_getreport（EP0 中断）每被主机问一次就弹一个出去。
 *
 * **它不跑的时候，主机收不到任何 chunk** —— 这就是"关掉投屏"。
 * 所以投屏是一个可以 start/stop 的独立程序，不是焊死在固件里的功能。
 *
 * ## 为什么消费者要单独一个 app
 *
 * 1. 用户要求"做成一个 elf 程序，可以打开或者关闭"；
 * 2. 切 chunk 是纯计算，放中断里浪费；放这里可以在最合适的节奏做；
 * 3. 想调 chunk 大小、加压缩、改协议，只换这一个 ELF，不动内核。
 *
 * ## 用法
 *
 *   nsh> mirror             启动（前台跑，Ctrl-C 或 kill 退出）
 *   nsh> mirror &           后台跑
 *   nsh> mirror -f 30       限定最多 30 帧后退出（脚本化测试用）
 *
 * ## 关键约束
 *
 * - 只读 shm->frame[]，只写 shm->ring[] / ring_head / consumer_*
 * - ring 满了就丢**最老**的 chunk（丢新的会让主机永远等不到 chunk_total）
 *   —— 实际上丢哪个都是坏帧，但丢最老能让环继续前进，主机下次能收齐
 * - 退出时把 consumer_run 清 0，getreport 立刻停止往外弹
 */
#include <nuttx/config.h>

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <sys/ioctl.h>

#include "mirror_shm.h"
#include "mirror_hid_proto.h"

/* 把一行状态写进 /mnt/xipfs/MIRRORLOG。**默认关闭，只有 -l 才写。**
 *
 * 为什么必须默认关：
 *
 * xipfs 是"写一次不可改"，每写一次 MIRRORLOG 都要 unlink + 新建 +
 * **擦一个 flash 块**。RP2350 上代码从 flash 里 XIP 执行，擦除期间整个
 * 取指流水线停住 —— USB 栈（也在 flash 里）因此错过事务，主机侧
 * GET_REPORT 直接报 ERROR_SEM_TIMEOUT（实测：写日志的那些秒里，
 * 连续 12 次之后必有一次 5 秒超时，然后检查也无法恢复）。
 *
 * 一开始是 500 ms 一次，后果是文件系统整个被 GC 占满、rpfm_fs 命令卡死
 * 40 秒；改成 5 s 一次，USB 还是会周期性断路。结论：这个东西不能默认开。
 *
 * 需要看板上内部状态时手动 `mirror -l`，并且要知道它会打断投屏。
 */
static int g_log_on;

static void mlog(const char *fmt, ...)
{
  char line[256];
  va_list ap;
  int n;
  int fd;

  if (!g_log_on) return;

  va_start(ap, fmt);
  n = vsnprintf(line, sizeof(line), fmt, ap);
  va_end(ap);
  if (n <= 0) return;

  unlink("/mnt/xipfs/MIRRORLOG");
  fd = open("/mnt/xipfs/MIRRORLOG", O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd < 0) return;
  write(fd, line, (size_t)n);
  close(fd);
}

static volatile int g_quit;

static void on_signal(int signo)
{
  (void)signo;
  g_quit = 1;
}

/* 把一整帧切成 chunk 推进环。返回推了几个。
 *
 * **整帧要么全进、要么不进。** 以前是逐 chunk 判断、满了就丢最老的，
 * 结果是主机收到的 chunk 永远拼不成一帧（实测：pushed 3921912、
 * chunks_out 650 —— 环里全是半截帧，主机一个完整帧都等不到）。
 *
 * 现在先看空间：装得下 54 个才推，装不下就**整帧跳过**并计数。
 * 反正面板下一帧 33 ms 就来了，跳过一帧对观感毫无影响；而半帧是
 * 真正的伤害 —— 主机会把它攒到 chunk_total 才显示，攒不满就整帧丢弃，
 * 白白占用 GET_REPORT 配额。
 */
static int push_frame(FAR struct mshm_s *shm,
                      FAR const uint8_t *frame, int len,
                      uint8_t frame_seq)
{
  int total = (len + MHID_DATA_MAX - 1) / MHID_DATA_MAX;
  uint32_t head = shm->ring_head;

  if (head + (uint32_t)total - shm->ring_tail > MSHM_RING_SLOTS)
    {
      shm->consumer_drops++;
      return 0;
    }

  for (int idx = 0; idx < total; idx++)
    {
      uint32_t h = shm->ring_head;

      FAR struct mshm_chunk_s *c = &shm->ring[h & (MSHM_RING_SLOTS - 1)];

      int off = idx * MHID_DATA_MAX;
      int n   = len - off;
      if (n > MHID_DATA_MAX) n = MHID_DATA_MAX;

      /* payload 布局（主机侧 mirror_hid_proto.h 的 mhid_fill_chunk 一致）：
       *   [0] 'M' [1] 'R' [2] frame_seq [3] chunk_idx
       *   [4] chunk_total [5] chunk_len [6..] data
       */
      c->payload[0] = MHID_MAGIC0;
      c->payload[1] = MHID_MAGIC1;
      c->payload[2] = frame_seq;
      c->payload[3] = (uint8_t)idx;
      c->payload[4] = (uint8_t)total;
      c->payload[5] = (uint8_t)n;
      memcpy(&c->payload[6], frame + off, (size_t)n);

      c->len = (uint8_t)(6 + n);

      /* 数据写完才动 head，getreport 才不会读到半成品 */
      shm->ring_head = h + 1;
    }

  return total;
}

int main(int argc, char **argv)
{
  FAR struct mshm_s *shm = NULL;
  int max_frames = 0;
  int fd;
  uint32_t last_seq = 0;
  int frames = 0;
  int chunks = 0;

  for (int i = 1; i < argc; i++)
    {
      if (strcmp(argv[i], "-f") == 0 && i + 1 < argc)
        {
          max_frames = atoi(argv[++i]);
        }
      else if (strcmp(argv[i], "-l") == 0)
        {
          /* 打开 /MIRRORLOG。**会周期性擦 flash，从而打断 USB**，
           * 只在手工排查时用。 */
          g_log_on = 1;
        }
    }

  /* 从这一行开始就落日志：串口上看不到任何东西，所以"程序到底跑没跑"
   * 只能靠文件回答。看到了 boot 就说明进程起来了。 */
  mlog("boot argc=%d\n", argc);

  fd = open("/dev/mirrorshm", O_RDONLY);
  if (fd < 0)
    {
      mlog("FAIL open /dev/mirrorshm errno=%d\n", errno);
      printf("mirror: open /dev/mirrorshm: %d\n", errno);
      return 1;
    }

  if (ioctl(fd, MIRRORIOC_GETBUF, (unsigned long)(uintptr_t)&shm) < 0 || shm == NULL)
    {
      mlog("FAIL ioctl errno=%d ptr=%p\n", errno, (void *)shm);
      printf("mirror: ioctl failed: %d\n", errno);
      close(fd);
      return 1;
    }

  if (shm->magic != MSHM_MAGIC || shm->version != MSHM_VERSION)
    {
      printf("mirror: bad shm header %08lx v%lu\n",
             (unsigned long)shm->magic, (unsigned long)shm->version);
      close(fd);
      return 1;
    }

  signal(SIGINT, on_signal);
  signal(SIGTERM, on_signal);

  /* **SIGHUP 必须忽略。**
   *
   * NuttX 的 CDCACM 在 DTR 掉线时给控制终端的前台进程组发 SIGHUP。
   * 我们每次用 rpfm_fs / 串口工具跑完就关句柄，DTR 掉 → SIGHUP →
   * 这个进程被杀掉 → 主机再也收不到任何 chunk。
   *
   * 投屏进程的生命周期不该绑定在某个人开着串口上，所以直接忽略。
   * 要停它用 kill 或 Ctrl-C。 */
  signal(SIGHUP, SIG_IGN);

  shm->ring_head  = shm->ring_tail;
  shm->consumer_drops = 0;

  /* 打开开关：从这一刻起 getreport 会往外弹 chunk */
  shm->consumer_run = 1;

  printf("mirror: streaming %d-byte frames as %d chunks\n",
         MSHM_FRAME_BYTES, (MSHM_FRAME_BYTES + MHID_DATA_MAX - 1) / MHID_DATA_MAX);

  last_seq = shm->frame_seq;

  /* ---- 状态日志 ----
   *
   * 串口上看不到任何输出：oled_ui 一直在读 /dev/conmon，把 NSH 的回显
   * 先一步吃掉了。所以调试只能靠**文件**：每 500 ms 把关键计数写进
   * /mnt/xipfs/MIRRORLOG，主机用 rpfm_fs get 取回来看。
   *
   * 这些计数足以定位整条链在哪一段断的：
   *   frames_in   oled_ui 有没有在写帧（0 = 界面没跑）
   *   pushed      mirror 自己推了多少 chunk（0 = 没新帧）
   *   chunks_out  getreport 弹走多少（0 = 主机没来取）
   *   consumer_run 当前开关值
   */
  uint32_t log_t   = 0;

  mlog("boot frames_in=%lu seq=%lu run=%lu\n",
       (unsigned long)shm->frames_in, (unsigned long)last_seq,
       (unsigned long)shm->consumer_run);

  while (!g_quit)
    {
      uint32_t seq = shm->frame_seq;

      if (seq != last_seq)
        {
          last_seq = seq;

          chunks += push_frame(shm, shm->frame, MSHM_FRAME_BYTES,
                               (uint8_t)(seq & 0xFF));
          frames++;

          if (max_frames > 0 && frames >= max_frames)
            {
              break;
            }
        }

      /* 每 5 s 落一次状态。
       *
       * **不要更密。** xipfs 是"写一次不可改"，每写一次 MIRRORLOG 都要
       * unlink + 新建 + 擦一个 flash 块；500 ms 一次会让整个文件系统忙着
       * GC，主机的 rpfm_fs 命令直接卡死（实测：ls 挂 40 s 不返回）。
       * 5 s 够定位问题，也不会把 flash 写坏。 */
      uint32_t now = (uint32_t)((uint64_t)clock() * 1000 / CLOCKS_PER_SEC);
      if (log_t == 0 || now - log_t >= 5000)
        {
          log_t = now;

          mlog("frames_in=%lu seq=%lu run=%lu\n"
               "pushed=%lu chunks_out=%lu drops=%lu\n"
               "host_frames=%d t=%lu\n",
               (unsigned long)shm->frames_in,
               (unsigned long)seq,
               (unsigned long)shm->consumer_run,
               (unsigned long)chunks,
               (unsigned long)shm->chunks_out,
               (unsigned long)shm->consumer_drops,
               frames, (unsigned long)now);
        }

      /* 10 ms：面板本身也没有更快的刷新，快于它只是重复推同一帧 */
      usleep(10 * 1000);
    }

  shm->consumer_run = 0;
  close(fd);

  printf("mirror: stopped after %d frames (%d chunks, %lu dropped)\n",
         frames, chunks, (unsigned long)shm->consumer_drops);
  return 0;
}
