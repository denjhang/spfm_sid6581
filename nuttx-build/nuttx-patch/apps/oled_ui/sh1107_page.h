#ifndef SH1107_PAGE_H
#define SH1107_PAGE_H

#include <stdint.h>

/* 打开 /dev/i2c0 并发完 25 条初始化命令。 */
int  sh1107_open(void);
void sh1107_close(void);

/* 对比度 0x81。默认 0x50。 */
void sh1107_contrast(uint8_t v);

/* 面板开关：0xAF 点亮 / 0xAE 休眠（GRAM 保留）。 */
void sh1107_display(int on);

/* 整屏 16 页写 0。上电后必须做一次，否则面板 GRAM 里的旧内容会叠字。 */
void sh1107_clear(void);

/* 按脏页位掩码刷新：pages 的第 p 位为 1 就重画第 p 页（128 字节）。 */
void sh1107_flush_pages(const uint8_t *fb, uint8_t pages);

/* 累计失败的 I2C 事务数（0 = 总线一直健康）。用来区分"屏幕没动"
 * 和"总线出错把这一段跳过了"。 */
int  sh1107_errors(void);

#endif /* SH1107_PAGE_H */
