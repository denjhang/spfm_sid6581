/* lm_user_config.h - 把 LUMEN 从 128x64 改成 128x128
 *
 * LUMEN 上游是照着 SSD1306 128x64 写的，但分辨率在 lm_config.h 里被写成
 * 无条件的 #define。这里靠它自带的 LM_USER_CONFIG 机制覆盖：
 * lm_config.h 开头就是 `#ifdef LM_USER_CONFIG / #include "lm_user_config.h"`。
 *
 * 编译器需要 -DLM_USER_CONFIG，且这个目录要在 include path 上。
 */
#ifndef LM_USER_CONFIG_H
#define LM_USER_CONFIG_H

/* 面板：SH1107 128x128，页格式仍旧是 8 像素一页，所以 16 页 */
#define LM_W        128
#define LM_H        128

/* 128 高之后屏幕够大，菜单行可以高一点（默认 12 太挤）。
 * 这个只影响 lm_menu.c 的排版，改的是常量宏，不是变量。 */

/* 3 键 ENTER 的两段长按（用户要求的秒数）：
 *
 *   松开时 < 500 ms        -> OK PRESS        （播放光标那一项）
 *   松开时 500..1500 ms    -> BACK PRESS      （子曲列表 <-> 文件列表）
 *   按住到 1500 ms         -> BACK LONG       （回主界面）
 *
 * LUMEN 上游默认是 400 / 1200。按用户给的"0.5 s 到 1 s 切列表、1.5 s
 * 以上回主界面"改成 500 / 1500。底部那条按住进度条的分段刻度由
 * lm_keys_hold_mark() 按 BACK_MS/HOME_MS 算，所以自动落在 0.33 处
 * —— 也就是"跑到第一段"就表示"现在松手是切列表"。 */
#define LM_KEY3_BACK_MS    500
#define LM_KEY3_HOME_MS   1500

#endif /* LM_USER_CONFIG_H */
