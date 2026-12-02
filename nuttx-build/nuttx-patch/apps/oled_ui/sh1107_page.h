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

/* 按脏页位掩码刷新：pages 的第 p 位为 1 就重画第 p 页（128 字节）。
 *
 * 掩码是 16 位，不是 8 位：面板 128 像素高 = 16 页。之前用 uint8_t，
 * 高 8 页永远标不上脏，屏下半截从来没被发出去过。 */
void sh1107_flush_pages(const uint8_t *fb, uint16_t pages);

/* 累计失败的 I2C 事务数（0 = 总线一直健康）。用来区分"屏幕没动"
 * 和"总线出错把这一段跳过了"。 */
int  sh1107_errors(void);

/* 熔断是否处于暂停状态（1 = 当前不发任何面板写入）。 */
int  sh1107_suspended(void);

/* 总线旁路快照：把**真正发给 I2C 控制器的那批数据字节**拷出来。
 *
 * 为什么要这个而不是直接 dump 帧缓冲：帧缓冲只能证明"UI 想画这些"，
 * 而旁路记录证明"驱动真的把这些像素按正确的页/列地址发出去了" ——
 * 分页、8 字节分块、列地址递增都在里面体现。面板是只写设备，
 * 没有摄像头时这是最接近"截图"的东西。
 *
 *   out    128*16 字节，按 SH1107 页格式（out[page*128 + col]）
 *   valid  16 位掩码，第 p 位 = 第 p 页曾被完整写满一次
 */
void sh1107_wire_snapshot(uint8_t *out, uint16_t *valid);

/* 原始 I2C 事务录制（给上位机从机模拟器用）。
 *
 * 录的是**原始消息字节**而不是解码后的位图：
 *   每段 = [长度][字节...]，长度 ≤ 255
 * 上位机拿去做协议解析，自己决定命令怎么解释、数据按页/列往哪落。
 * 这样上位机是真从机模拟器，而不是读 MCU 算好的结果。
 *
 * 上限 8 KB，溢出自动停录（保留前面完整的部分）。 */
void     sh1107_trace_begin(void);
void     sh1107_trace_end(void);

/* 返回内部缓冲指针和长度（只读，零拷贝 —— 4 KB 的副本不值得再占一份 bss，
 * bss 一旦涨到 29 KB，NuttX 的 ELF 装载器就直接 command not found）。 */
const uint8_t *sh1107_trace_data(uint16_t *len);

#endif /* SH1107_PAGE_H */
