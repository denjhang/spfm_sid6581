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
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <sys/ioctl.h>

#include "mirror_shm.h"
#include "mirror_hid_proto.h"

static volatile int g_quit;

static void on_signal(int signo)
{
  (void)signo;
  g_quit = 1;
}

/* 把一整帧切成 chunk 推进环。返回推了几个。 */
static int push_frame(FAR struct mshm_s *shm,
                      FAR const uint8_t *frame, int len,
                      uint8_t frame_seq)
{
  int total = (len + MHID_DATA_MAX - 1) / MHID_DATA_MAX;
  int pushed = 0;

  for (int idx = 0; idx < total; idx++)
    {
      uint32_t head = shm->ring_head;
      uint32_t next = head + 1;

      /* 满了：把 tail 往前推一格（丢最老的），让环继续走 */
      if (next - shm->ring_tail >= MSHM_RING_SLOTS)
        {
          shm->ring_tail = next - MSHM_RING_SLOTS + 1;
          shm->consumer_drops++;
        }

      FAR struct mshm_chunk_s *c = &shm->ring[head & (MSHM_RING_SLOTS - 1)];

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

      shm->ring_head = next;
      pushed++;
    }

  return pushed;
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
    }

  fd = open("/dev/mirrorshm", O_RDONLY);
  if (fd < 0)
    {
      printf("mirror: open /dev/mirrorshm: %d\n", errno);
      return 1;
    }

  if (ioctl(fd, MIRRORIOC_GETBUF, (unsigned long)(uintptr_t)&shm) < 0 || shm == NULL)
    {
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

  shm->ring_head  = shm->ring_tail;
  shm->consumer_drops = 0;

  /* 打开开关：从这一刻起 getreport 会往外弹 chunk */
  shm->consumer_run = 1;

  printf("mirror: streaming %d-byte frames as %d chunks\n",
         MSHM_FRAME_BYTES, (MSHM_FRAME_BYTES + MHID_DATA_MAX - 1) / MHID_DATA_MAX);

  last_seq = shm->frame_seq;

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

      /* 10 ms：面板本身也没有更快的刷新，快于它只是重复推同一帧 */
      usleep(10 * 1000);
    }

  shm->consumer_run = 0;
  close(fd);

  printf("mirror: stopped after %d frames (%d chunks, %lu dropped)\n",
         frames, chunks, (unsigned long)shm->consumer_drops);
  return 0;
}
