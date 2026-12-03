/* host_enc.c - 旋转编码器的 PC 端替身
 *
 * 顶替板上 enc.c 的对外接口。板上那两条路径在这里保持**一模一样地分开**：
 *
 *   enc_sw_pressed()  读一个由 ImGui 灌进来的电平 —— 对应板上 GPIO22，
 *                     进 oled_ui.c 的 port_keys() 掩码，再由 lm_input 做
 *                     三档按住判定（短按 OK / 400ms BACK / 1200ms 回主页）。
 *
 *   enc_step_pop()    从队列里一格一格吐 —— 对应板上 CLK/DT 的格计数，
 *                     由 pump_encoder() 转成 NEXT/PREV 事件直接投。
 *
 * 千万不能合并成一条：把 SW 也做成事件直投会绕开 lm_input 的按住时长判定，
 * 三档就全退化成"每次按下都算 OK"。
 */
#include <stdint.h>

#include "enc.h"
#include "host_enc.h"

/* ---- SW 电平（ImGui 写，port_keys 读）---- */
static volatile int s_sw_down;

/* ---- 旋钮格队列（ImGui 写，enc_step_pop 读）---- */
#define QCAP 256

static volatile int s_q[QCAP];
static volatile int s_head;
static volatile int s_tail;

void host_enc_post_steps(int n)
{
    int i;

    if (n > 0) {
        for (i = 0; i < n; i++) {
            int next = (s_tail + 1) % QCAP;
            if (next == s_head) break;      /* 满了就丢，和板上一样不阻塞 */
            s_q[s_tail] = 1;
            s_tail = next;
        }
    } else {
        for (i = 0; i < -n; i++) {
            int next = (s_tail + 1) % QCAP;
            if (next == s_head) break;
            s_q[s_tail] = -1;
            s_tail = next;
        }
    }
}

void host_enc_set_sw(int down)
{
    s_sw_down = down ? 1 : 0;
}

int host_enc_pending(void)
{
    int n = s_tail - s_head;
    if (n < 0) n += QCAP;
    return n;
}

/* ===== 板上 enc.h 的接口 ===== */

int enc_open(void)  { return 0; }   /* 假装旋钮可用，主循环才走 pump_encoder */
void enc_close(void) {}

int enc_poll(void)  { return 0; }   /* 板上这里返回欠账格数；我们用队列代替 */
void enc_pump_hw(void) {}

int enc_step_pop(void)
{
    if (s_head == s_tail) return 0;
    int v = s_q[s_head];
    s_head = (s_head + 1) % QCAP;
    return v;
}

int enc_sw_pressed(void)
{
    return s_sw_down;
}

/* 板上这里是"画面静止时忙采样 500 µs"。
 * PC 端没有 GPIO 要采样，直接让出 CPU —— 也就是什么都不做。
 * 注意不能 usleep(500)：Win32 的 Sleep 最小分辨率 1 ms，会把主循环
 * 拖成 60 fps 都不到的假象；让给 ImGui 的 Sleep(16) 就够了。 */
void enc_burst_us(int us)
{
    (void)us;
}
