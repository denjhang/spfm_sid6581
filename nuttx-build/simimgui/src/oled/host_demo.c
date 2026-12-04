/* host_demo.c - PC 侧的"自走演示"驱动
 *
 * ## 为什么不在 PC 上用板上的 --demo
 *
 * 板上 --demo 是 oled_ui.c 内部的一个循环，靠**重启进程**开关。PC 端没有
 * 进程可重启：oled_ui_main 跑在一个线程里，而 s_demo / s_quit 都是
 * file-static —— 旧线程没死透、新线程又把 s_quit 清 0，旧线程就"复活"
 * 继续跑它自己那份 demo。两套状态互相踩，表现就是
 * **"不管切哪个模式，自动演示都停不下来"**。
 *
 * ## 现在的做法：谁驱动编码器，谁就是"模式"
 *
 * 编码器在 PC 端本来就是替身（host_enc.c）。所以：
 *
 *   手动  = 人按键  → host_enc_post_steps / host_enc_set_sw
 *   演示  = 脚本按键 → 这个文件，按固定节奏调用同一组函数
 *
 * 两种模式走的是**同一条**数据通路，切换只是停不停这个定时脚本，
 * 不重启任何线程、不碰任何 static、瞬时生效。
 *
 * 顺带解决键盘问题：PumpKeyboard() 原先 `if (s_demo) return;`，
 * demo 关不掉 ⇒ 键盘永远被早退。现在模式只是一个脚本开关，
 * 手动模式下键盘立刻可用。
 */
#include "host_demo.h"
#include "host_enc.h"

#include <windows.h>

static int      s_on;
static unsigned s_nextAt;
static int      s_phase;
static unsigned s_swReleaseAt;   /* 0 = 没按着 */

void host_demo_set(int on)
{
    if ((on != 0) == (s_on != 0)) return;

    s_on = (on != 0) ? 1 : 0;
    s_phase = 0;
    s_nextAt = GetTickCount();
    s_swReleaseAt = 0;

    /* 关掉时立刻松手，否则 SW 会一直处于"按住"电平，
     * lm_input 那边会当成按住 1200ms 触发回主页。 */
    if (!s_on) host_enc_set_sw(0);
}

int host_demo_is_on(void)
{
    return s_on;
}

void host_demo_tick(void)
{
    unsigned now = GetTickCount();

    /* 松手必须每帧检查：它和"下一步动作"是两条独立的时间线 */
    if (s_swReleaseAt && (int)(now - s_swReleaseAt) >= 0) {
        host_enc_set_sw(0);
        s_swReleaseAt = 0;
    }

    if (!s_on) return;
    if ((int)(now - s_nextAt) < 0) return;

    /* 一轮的节奏：
     *   转两格 → 短按（OK）→ 转回一格 → 长按（BACK）→ 循环
     * 转两格是让人一眼看出"它在自己动"；OK/BACK 保证各页面都会被进出，
     * 不只是一个方向平移。
     *
     * 时长要对上 lm_input 的三档：< 400ms = OK，400~1200ms = BACK。 */
    switch (s_phase) {
        case 0:
            host_enc_post_steps(1);
            s_nextAt = now + 420;
            s_phase = 1;
            break;

        case 1:
            host_enc_post_steps(1);
            s_nextAt = now + 420;
            s_phase = 2;
            break;

        case 2:
            host_enc_set_sw(1);            /* 短按 → OK */
            s_swReleaseAt = now + 120;
            s_nextAt = now + 1500;
            s_phase = 3;
            break;

        case 3:
            host_enc_post_steps(-1);
            s_nextAt = now + 420;
            s_phase = 4;
            break;

        case 4:
            host_enc_set_sw(1);            /* 700ms → BACK */
            s_swReleaseAt = now + 700;
            s_nextAt = now + 2100;
            s_phase = 0;
            break;

        default:
            s_phase = 0;
            s_nextAt = now + 420;
            break;
    }
}
