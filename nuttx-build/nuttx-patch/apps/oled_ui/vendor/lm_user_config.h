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

#endif /* LM_USER_CONFIG_H */
