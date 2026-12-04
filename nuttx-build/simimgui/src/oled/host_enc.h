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

/* SW 电平（1 = 按住）。**必须分来源**，见 host_enc.c 里的说明：
 * 三个来源共用一个变量会互相覆盖，表现为"回车按了没反应"。 */
#define HOST_SW_KBD     0   /* 键盘 Enter / Space */
#define HOST_SW_BUTTON  1   /* 面板上的 SW 按钮 */
#define HOST_SW_SCRIPT  2   /* 自走演示脚本 */

void host_enc_set_sw_src(int src, int down);

/* 兼容旧调用：等价于 host_enc_set_sw_src(HOST_SW_SCRIPT, down)。
 * 新代码请用 _src 版本，说明你是哪一路。 */
void host_enc_set_sw(int down);

/* 当前队列里还有几格（UI 侧不用，调试用）。 */
int host_enc_pending(void);

/* 累计"被消费掉的格数"和"SW 按下次数"。
 *
 * 自检用它们区分两件事：演示没关掉（这两个数还在涨）
 * vs. LUMEN 首页自己的弹簧动画（画面在变但这俩不动）。 */
int host_enc_steps_taken(void);
int host_enc_sw_edges(void);

#ifdef __cplusplus
}
#endif

#endif /* HOST_ENC_H */
