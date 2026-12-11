/* mirror_shm.c - 投屏共享内存的字符设备 + 内核侧取址
 *
 * 见 mirror_shm.h 的注释：为什么是共享内存而不是设备文件读写。
 *
 * 这个文件只做三件事：
 *   1. 注册 /dev/mirrorshm，让 ELF（oled_ui、mirror.elf）能 open + ioctl 拿指针
 *   2. 提供 mirror_shm_get()，给 EP0 中断里的 rpfm_getreport 直接调
 *   3. 把结构体清零
 *
 * **它不认识像素，也不搬数据。** 生产者和消费者都是 app。
 */
#include <nuttx/config.h>

#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <debug.h>

#include <nuttx/fs/fs.h>
#include <nuttx/irq.h>

#include "mirror_shm.h"

#if defined(CONFIG_USBHIDDEV) && defined(CONFIG_USBHIDDEV_COMPOSITE)

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct mshm_s g_shm;
static bool          g_registered;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int mshm_open(FAR struct file *filep)
{
  return OK;
}

static int mshm_close(FAR struct file *filep)
{
  return OK;
}

static int mshm_ioctl(FAR struct file *filep, int cmd, unsigned long arg)
{
  switch (cmd)
    {
      case MIRRORIOC_GETBUF:
        {
          /* CONFIG_BUILD_FLAT：内核和 app 共用地址空间，直接给指针。
           * 换成 PROTECTED/KERNEL 就必须走 mmap 或 copy，那种配置下
           * 投屏这件事本身也不成立了（中断里拿不到 app 的内存）。
           */

          FAR struct mshm_s **pp = (FAR struct mshm_s **)(uintptr_t)arg;
          if (pp == NULL)
            {
              return -EINVAL;
            }

          *pp = &g_shm;
          return OK;
        }

      default:
        return -ENOTTY;
    }
}

static const struct file_operations g_mshm_ops =
{
  mshm_open,    /* open */
  mshm_close,   /* close */
  NULL,         /* read */
  NULL,         /* write */
  NULL,         /* seek */
  mshm_ioctl,   /* ioctl */
  NULL,         /* mmap */
  NULL,         /* truncate */
  NULL,         /* poll */
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

FAR struct mshm_s *mirror_shm_get(void)
{
  return g_registered ? &g_shm : NULL;
}

int mirror_shm_initialize(void)
{
  int ret;

  if (g_registered)
    {
      return OK;
    }

  memset(&g_shm, 0, sizeof(g_shm));
  g_shm.magic   = MSHM_MAGIC;
  g_shm.version = MSHM_VERSION;

  /* 0 表示"没有 digi"，但 memset 出来的 0 会被误读成 NONE。
   * 还没收到主机信息时应该是"未知"（-1），屏幕那一行就不写 digi 段。 */
  g_shm.tune_digi = -1;

  ret = register_driver("/dev/mirrorshm", &g_mshm_ops, 0666, NULL);
  if (ret < 0)
    {
      _err("ERROR: register /dev/mirrorshm failed: %d\n", ret);
      return ret;
    }

  g_registered = true;
  return OK;
}

#endif /* CONFIG_USBHIDDEV && CONFIG_USBHIDDEV_COMPOSITE */
