#ifndef ENC_H
#define ENC_H

/* 旋转编码器：CLK=GPIO18, DT=GPIO19, SW=GPIO22（内部上拉，低有效） */

int  enc_open(void);          /* 0 成功，-1 说明 CLK/DT 打不开（旋钮不可用） */
void enc_close(void);

/* 采样一次，返回欠账的格数（-N..+N，0 = 没有新格）。
 * 位置按四分之一步整数记账，欠账不会被丢掉，所以慢转也不会丢格。 */
int  enc_poll(void);

/* 采样一次，攒够一格就投进内部队列。
 * 由刷屏路径（sh1107_page 每段 I2C 之前）调用：这颗固件的系统 tick 是
 * 10 ms，usleep 拿不到亚毫秒粒度，起线程只会空转偷 UI 的时间；
 * 而一页 16 段 I2C 之间天然就是 200 µs 级的空隙。 */
void enc_pump_hw(void);

/* 取一格（-1 / +1），0 表示队列空。 */
int  enc_step_pop(void);

/* 画面静止时没有 I2C 空隙可挂，用这段时间（µs）自己忙采样。 */
void enc_burst_us(int us);

/* SW 是否按住（低有效） */
int  enc_sw_pressed(void);

#endif /* ENC_H */
