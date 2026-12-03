/* host_oled_ui.h - 启动板上的 oled_ui.c 主循环
 *
 * oled_ui.c 一行不改：编译期用 -Dmain=oled_ui_main 把它的 main 改名，
 * 然后在一个**独立线程**里跑。线程里那圈 while(!s_quit) 就是板上那一圈，
 * 一模一样。
 *
 * 为什么用线程而不是把主循环拆成 step()：
 *   拆 step 就要改 oled_ui.c（改判据），那就不叫"同一份代码"了。
 *   线程的代价只是一个 std::thread + 一个退出标志。
 */
#ifndef HOST_OLED_UI_H
#define HOST_OLED_UI_H

#ifdef __cplusplus
extern "C" {
#endif

/* 起 UI。argv 传 NULL 表示不带任何参数（等价板上 `oled_ui`）。
 * 返回 0 成功。 */
int host_oled_ui_start(const char *const *argv, int argc);

/* 让主循环退出并等待线程结束。 */
void host_oled_ui_stop(void);

/* 主循环是否还在跑（0 = 已退出）。 */
int host_oled_ui_running(void);

#ifdef __cplusplus
}
#endif

#endif /* HOST_OLED_UI_H */
