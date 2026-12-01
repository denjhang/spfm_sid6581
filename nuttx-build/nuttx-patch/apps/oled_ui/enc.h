#ifndef ENC_H
#define ENC_H

/* 旋转编码器：CLK=GPIO18, DT=GPIO19, SW=GPIO22（内部上拉，低有效） */

int  enc_open(void);          /* 0 成功，-1 说明 CLK/DT 打不开（旋钮不可用） */
void enc_close(void);

/* 返回 -1 / 0 / +1：一格机械定位算一步 */
int  enc_poll(void);

/* SW 是否按住（低有效） */
int  enc_sw_pressed(void);

#endif /* ENC_H */
