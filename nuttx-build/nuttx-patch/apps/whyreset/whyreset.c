/* whyreset.c - 读出上一次复位的原因（POWMAN CHIP_RESET）
 *
 * 起因：屏幕会"随机"整机重启，USB 响两声。NuttX 这边没有 RESET_CAUSE
 * （CONFIG_BOARDCTL_RESET_CAUSE 没开，rp23xx 也没实现），只能自己读硬件。
 * POWMAN_CHIP_RESET (0x4010002c) 一直保留到下一次复位，bit16=POR
 * bit17=BOR bit24=swcore 看门狗 bit28=RSM 看门狗。
 *
 * 判读方法：
 *   - 只有 0x10000 (POR)  => 正常上电 / 拔插
 *   - 0x1000000 (bit24)   => 硬件看门狗把核心复位了 ***这就是嫌疑***
 *   - 0x2000000 (bit25)   => 核心掉电（SWCORE_PD）
 *   - bit0 double_tap     => 双击 BOOTSEL
 *
 * 同时把结果写 /mnt/xipfs/WHY 落盘，重启后还在。
 */
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

#define POWMAN_BASE        0x40100000u
#define CHIP_RESET_REG     (POWMAN_BASE + 0x2cu)
#define WDSEL_REG          (POWMAN_BASE + 0x30u)

static const struct
{
  unsigned bit;
  const char *name;
} g_bits[] =
{
  { 28, "watchdog_reset_rsm" },
  { 27, "hzd_sys_reset_req" },
  { 26, "glitch_detect" },
  { 25, "swcore_pd" },
  { 24, "watchdog_reset_swcore  <== 看门狗硬复位" },
  { 23, "watchdog_reset_powman" },
  { 22, "watchdog_reset_powman_async" },
  { 21, "rescue" },
  { 19, "dp_reset_req" },
  { 18, "run_low" },
  { 17, "bor" },
  { 16, "por" },
  {  4, "rescue_flag" },
  {  0, "double_tap" },
};

int main(int argc, char **argv)
{
  volatile unsigned *chip_reset = (volatile unsigned *)CHIP_RESET_REG;
  volatile unsigned *wdsel = (volatile unsigned *)WDSEL_REG;
  unsigned cr = *chip_reset;
  unsigned ws = *wdsel;
  char line[256];
  int fd;
  int i;

  (void)argc;
  (void)argv;

  printf("CHIP_RESET=%08x WDSEL=%08x\n", cr, ws);

  fd = open("/mnt/xipfs/WHY", O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd >= 0)
    {
      snprintf(line, sizeof(line), "CHIP_RESET=%08x WDSEL=%08x\n", cr, ws);
      write(fd, line, strlen(line));

      for (i = 0; i < (int)(sizeof(g_bits) / sizeof(g_bits[0])); i++)
        {
          if ((cr & (1u << g_bits[i].bit)) != 0)
            {
              snprintf(line, sizeof(line), "  set: %s\n", g_bits[i].name);
              write(fd, line, strlen(line));
              printf("  set: %s\n", g_bits[i].name);
            }
        }

      if (cr == 0)
        {
          const char *z = "  (all zero)\n";

          write(fd, z, strlen(z));
          printf("%s", z);
        }

      close(fd);
    }
  else
    {
      printf("open /mnt/xipfs/WHY failed: %d\n", errno);
    }

  return 0;
}
