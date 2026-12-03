/* mirror_stream.c - 板端：把每帧画面从串口实时发出去
 *
 * ## 接哪儿（一行改动）
 *
 * 在 sh1107_page.c 的 sh1107_flush_pages() 末尾加一句：
 *
 *     #include "mirror_stream.h"
 *     ...
 *     mirror_stream_push(fb, rot);
 *
 * 然后 Makefile 的 CSRCS 里加 mirror_stream.c。**别的都不用动。**
 *
 * ## 走哪个口
 *
 * 按顺序试，第一个打开成功的就用：
 *
 *   /dev/ttyGS0              NuttX CDCACM 的设备节点
 *   /dev/ttyACM0             Linux 风格的等价名字
 *   /mnt/xipfs/MIRROR.BIN    兜底：写文件，PC 端用 .bin 回放也能看
 *
 * 为什么不用 /dev/console：那是 NSH 在用的口，往里写帧包会把 shell
 * 弄乱，而且 printf 在没人读时会阻塞（踩过，见 oled_ui.c 的注释）。
 *
 * ## 带宽
 *
 * 一帧 2060 字节。115200 8N1 = 11520 B/s ⇒ 5.6 帧/s。够看菜单动。
 * 921600 ⇒ 45 帧/s，和面板刷新率同量级。
 *
 * ## 为什么不发增量
 *
 * 丢一个包屏幕就永久花掉（没有重传），整帧 2048 字节在 921600 下只要
 * 22 ms，而且天然自愈。见 mirror_proto.h 的注释。
 *
 * ## 打开/失败策略
 *
 * 打开失败只打一行 printf，之后每帧都**不重试**（重试会在主循环里
 * 反复 open/close，把时间全吃掉）。要重连就重启 app。
 * 连续写失败 20 次也彻底放弃。
 */
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

#include "mirror_stream.h"
#include "mirror_proto.h"

static const char *g_candidates[] =
{
  "/dev/ttyGS0",
  "/dev/ttyACM0",
  "/mnt/xipfs/MIRROR.BIN",
};

#define NCAND ((int)(sizeof(g_candidates) / sizeof(g_candidates[0])))

static int         s_fd = -1;
static int         s_tried;
static int         s_fail;
static const char *s_path;
static uint16_t    s_seq;
static uint8_t     s_pkt[MIRROR_PKT_LEN];

static int mirror_open_once(void)
{
  int i;

  if (s_tried)
    {
      return s_fd >= 0;
    }

  s_tried = 1;

  for (i = 0; i < NCAND; i++)
    {
      int isFile = (i == NCAND - 1);

      s_fd = isFile
             ? open(g_candidates[i], O_WRONLY | O_CREAT | O_TRUNC, 0666)
             : open(g_candidates[i], O_WRONLY);

      if (s_fd >= 0)
        {
          s_path = g_candidates[i];

          if (isFile)
            {
              printf("mirror: no serial dev, writing %s\n", s_path);
            }
          else
            {
              printf("mirror: streaming on %s\n", s_path);
            }

          return 1;
        }
    }

  printf("mirror: disabled (no usable output)\n");
  return 0;
}

void mirror_stream_push(const uint8_t *fb, int rot)
{
  int n;

  if (!mirror_open_once())
    {
      return;
    }

  if (s_fail >= 20)
    {
      return;
    }

  n = mirror_build_packet(s_pkt, fb, MIRROR_FB_BYTES, s_seq++,
                          rot, MIRROR_FLAG_DISPLAY_ON | MIRROR_FLAG_KEYFRAME);

  if (write(s_fd, s_pkt, (size_t)n) != n)
    {
      s_fail++;
      return;
    }

  s_fail = 0;
}

int mirror_stream_active(void)
{
  return s_fd >= 0;
}

const char *mirror_stream_path(void)
{
  return s_path ? s_path : "";
}

void mirror_stream_close(void)
{
  if (s_fd >= 0)
    {
      close(s_fd);
      s_fd = -1;
    }
  s_tried = 0;
  s_fail = 0;
  s_seq = 0;
  s_path = 0;
}
