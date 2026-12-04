/* host_demo.h - 自走演示的开关（PC 侧，与板上 --demo 无关）
 *
 * 板上 --demo 是进程内的循环，靠重启进程开关；PC 端没法重启线程里的
 * main 而不留后患，所以演示改在这里做：脚本按节奏往同一个编码器替身
 * 里投按键。切换瞬时生效，不重启线程。
 */
#ifndef HOST_DEMO_H
#define HOST_DEMO_H

#ifdef __cplusplus
extern "C" {
#endif

void host_demo_set(int on);   /* 1 = 开，0 = 关（关时立刻松开 SW） */
int  host_demo_is_on(void);

/* 每帧调一次（主循环里，ImGui NewFrame 之后） */
void host_demo_tick(void);

#ifdef __cplusplus
}
#endif

#endif
