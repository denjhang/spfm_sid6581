/* host_panel.h - 面板数据从 C 侧交给 ImGui 侧的唯一接口
 *
 * sh1107 替身每次 flush 都把「整幅逻辑帧 + 旋转角 + 面板开关 + 对比度」
 * 拷进来。ImGui 每帧读一次拿去画。
 *
 * 为什么不让 ImGui 直接读 lm_gfx_screen()：
 *   1. 逻辑帧是旋转前的，画之前必须过一遍 sh1107_page_bytes；
 *   2. LUMEN 的 gfx 只在 lm_ui_tick 里被写，跨线程读不安全；
 *   3. 板上的真实语义是「驱动收到什么」，替身记录的就是这个，逐像素可对拍。
 */
#ifndef HOST_PANEL_H
#define HOST_PANEL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* sh1107_flush_pages / sh1107_clear 调用 */
void host_panel_publish(const uint8_t *fb, int bytes, int rot, int display_on, int contrast);
void host_panel_clear(void);

/* ImGui 侧取：返回 1 表示有数据，0 表示还没有过一次 flush。
 * 帧缓冲按 SH1107 页格式（fb[page*128 + col]），未旋转。 */
int host_panel_get(uint8_t *out_fb, int bytes, int *rot, int *display_on, int *contrast);

/* 面板当前显示的像素（含旋转）。x/y 是**逻辑**坐标 0..127。
 * ImGui 侧每帧逐像素调太慢，所以它自己按页调用 host_panel_page()。 */
void host_panel_page(int page, uint8_t *out_cols128);

/* 面板上的字符指纹，用来判断"画面有没有变"——避免每帧都重建纹理。 */
uint32_t host_panel_hash(void);

/* 帧缓冲是否全 0（一个字都没点亮）。自检用它判"黑屏"。 */
int host_panel_blank(void);

/* publish 累计次数。判"oled_ui 线程还在不在刷"比判 hash 变没变更可靠：
 * 画面可以合法地静止（停在同一页），但线程停不停是另一回事。 */
int host_panel_frames(void);

/* 强杀 oled_ui 线程后重建锁。见 host_panel.c 的说明：不重建就会永久死锁。 */
void host_panel_recover(void);

#ifdef __cplusplus
}
#endif

#endif /* HOST_PANEL_H */
