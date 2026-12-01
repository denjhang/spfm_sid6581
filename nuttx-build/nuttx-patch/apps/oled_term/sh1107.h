/* sh1107.h - SH1107 128x128 I2C 显示驱动（照抄参考代码的结构）
 *
 * 参考：refs/rp2350/模块-4针蓝板模块-SH1107/1.5寸4针参考代码/
 *       1.5GME128128-01-IIC4P/{C51,STM32,Arduino}
 *
 * 那份参考代码的发送原语是：
 *     OLED_send_cmd(c)  -> I2C 事务 (0x00, c)
 *     OLED_send_data(d) -> I2C 事务 (0x40, d)
 *     Column_set(col)   -> 0x10|(col>>4) 然后 0x00|(col&0x0f)
 *     Page_set(page)    -> 0xb0|page
 *     OLED_init()       -> 依次发 25 条命令
 *
 * 关键：**每个字节都是独立的一次 I2C 事务**，不攒长包。
 * NuttX 的 rp23xx I2C 驱动给每次传输挂了 20 ms 看门狗
 * （rp23xx_i2c.c:58 `I2C_TIMEOUT (20*1000/CONFIG_USEC_PER_TICK)`），
 * 一页 129 字节的长包一旦超时就整包 STOP 掉，页只写进前半截，
 * 屏幕上就出现"文字被横切成两半"。参考代码天然不会踩这个坑。
 */
#ifndef OT_SH1107_H
#define OT_SH1107_H

#include <stdint.h>

#define OT_OLED_ADDR            0x3c
#define OT_OLED_COLUMN_NUMBER   128
#define OT_OLED_LINE_NUMBER     128
#define OT_OLED_PAGE_NUMBER     (OT_OLED_LINE_NUMBER / 8)
#define OT_OLED_COLUMN_OFFSET   0
#define OT_OLED_LINE_OFFSET     0

/* 只打开 /dev/i2c0，不发任何命令。 */
int ot_oled_open(void);

/* 打开 /dev/i2c0 并跑完 25 条初始化命令。成功返回 0。 */
int ot_oled_init(void);

/* 关掉设备节点。 */
void ot_oled_close(void);

/* 参考代码的同名原语。 */
void ot_oled_send_cmd(uint8_t cmd);
void ot_oled_send_data(uint8_t data);
void ot_column_set(uint8_t column);
void ot_page_set(uint8_t page);

/* 一条带参数的命令：一次事务发 [0x00, cmd, arg]。
 * 对比度（0x81）这类要参数的命令用它，能省掉一半事务开销 ——
 * 对 kHz 级的调制来说这个差别是决定性的。 */
void ot_oled_cmd3(uint8_t cmd, uint8_t arg);

/* 整屏清零 / 整屏点亮。 */
void ot_oled_clear(void);
void ot_oled_full(void);

/* 改对比度（0x81）。默认 0x7f 是参考代码的值，也是电荷泵负载最大的
 * 一档；白光越多、电流越大，压电啸叫越响。调低能直接减小它。 */
void ot_oled_set_contrast(uint8_t value);

/* 电荷泵档位（0x8d, v）。0x14 = 开且最大；0x10 = 开且较小；
 * 0x00 = 关（屏会全黑，只适合彻底静音调试）。 */
void ot_oled_set_chargepump(uint8_t value);

/* 一页写满 128 字节：先 Page_set(page) + Column_set(0)，再逐字节 send_data。
 * 这是参考代码 Picture_display() 的单页版本。 */
void ot_oled_page(uint8_t page, const uint8_t *data);

/* 只写一页里 [col0, col1] 这一段。局部刷新用。
 * 一个字符只占 6 列，写 6 列和写 128 列在声音上是两回事：
 * 每次 I2C 事务都是一次电流尖峰，128 次连发就是那阵"咔"声的来源。 */
void ot_oled_page_range(uint8_t page, const uint8_t *data,
                        uint8_t col0, uint8_t col1);

#endif /* OT_SH1107_H */
