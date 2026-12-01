/****************************************************************************
 * gpiotest.c - hot-loaded smoke test for /dev/gpioN, /dev/leds0, /dev/i2c0
 *
 * This is an ELF module, not firmware.  Build it, put it on the board with
 * rpfm_fs.exe, run it from NSH.  Nothing about it requires a reflash.
 ****************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>

#include <nuttx/ioexpander/gpio.h>
#include <nuttx/i2c/i2c_master.h>

static int gpio_set(const char *path, bool v)
{
  int fd = open(path, O_RDWR);
  int ret;

  if (fd < 0)
    {
      printf("  %s open failed: %d\n", path, errno);
      return -1;
    }

  ret = ioctl(fd, GPIOC_WRITE, (unsigned long)&v);
  close(fd);
  return ret;
}

static int gpio_get(const char *path)
{
  int fd = open(path, O_RDONLY);
  bool v = false;

  if (fd < 0)
    {
      return -1;
    }

  ioctl(fd, GPIOC_READ, (unsigned long)&v);
  close(fd);
  return v;
}

int main(int argc, char **argv)
{
  int i;

  printf("== GPIO: blink /dev/gpio25 three times ==\n");
  for (i = 0; i < 3; i++)
    {
      gpio_set("/dev/gpio25", true);
      usleep(200000);
      gpio_set("/dev/gpio25", false);
      usleep(200000);
    }

  printf("  gpio25 = %d\n", gpio_get("/dev/gpio25"));

  printf("== WS2812: /dev/leds0, 4 pixels red ==\n");
  {
    int fd = open("/dev/leds0", O_WRONLY);

    if (fd < 0)
      {
        printf("  open failed: %d\n", errno);
      }
    else
      {
        uint8_t px[16];
        int n;

        memset(px, 0, sizeof(px));
        for (i = 0; i < 4; i++)
          {
            px[i * 4 + 1] = 0xff;   /* WWRRGGBB: red */
          }

        n = write(fd, px, sizeof(px));
        printf("  write returned %d, errno %d\n", n, errno);
        close(fd);
      }
  }

  printf("== I2C0: probe SH1107 at 0x3c ==\n");
  {
    int fd = open("/dev/i2c0", O_RDWR);

    if (fd < 0)
      {
        printf("  open failed: %d\n", errno);
      }
    else
      {
        uint8_t disp_off = 0xae;
        struct i2c_msg_s msg;
        struct i2c_transfer_s xfer;
        int ret;

        memset(&msg, 0, sizeof(msg));
        msg.addr   = 0x3c;
        msg.flags  = 0;
        msg.buffer = &disp_off;
        msg.length = 1;

        xfer.msgv = &msg;
        xfer.msgc = 1;

        ret = ioctl(fd, I2CIOC_TRANSFER, (unsigned long)&xfer);
        printf("  ret=%d errno=%d %s\n", ret, errno,
               ret == 0 ? "(ACK)" : "(no ACK)");
        close(fd);
      }
  }

  printf("== done ==\n");
  return 0;
}
