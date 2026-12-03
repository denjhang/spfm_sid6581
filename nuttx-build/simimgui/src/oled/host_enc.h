/* host_enc.h - 编码器替身对 ImGui 侧的接口
 *
 * 板上 enc.c 有两个入口（与 oled_ui.c 的用法一一对应）：
 *   enc_sw_pressed()  → 走 port_keys 掩码，进 lm_input 的三档按住判定
 *   enc_step_pop()    → 走 pump_encoder 直接投 NEXT/PREV 事件
 * ImGui 侧从这里灌数据。**两条不能合并**，合并会绕开 lm_input。
 */
#ifndef HOST_ENC_H
#define HOST_ENC_H

#ifdef __cplusplus
extern "C" {
#endif

/* 旋钮转格：正 = 下一项，负 = 上一项。排队，逐格吐给 enc_step_pop。 */
void host_enc_post_steps(int n);

/* SW 电平（1 = 按住）。 */
void host_enc_set_sw(int down);

/* 当前队列里还有几格（UI 侧不用，调试用）。 */
int host_enc_pending(void);

#ifdef __cplusplus
}
#endif

#endif /* HOST_ENC_H */
