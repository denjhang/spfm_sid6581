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
#include <windows.h>

#include "enc.h"
#include "host_enc.h"

/* ---- SW 电平 ----
 *
 * **三个来源必须分开存，不能共用一个变量。**
 *
 * 踩过的坑：键盘（Enter/Space）、面板上的 SW 按钮、自走演示脚本
 * 三方都去写同一个 s_sw_down。人按 Enter 把它置 1，同一帧渲染面板时
 * 按钮不是 active，就把"按钮那一路"的 0 写回去 —— 按键在同一帧里
 * 按下又松开，短于 lm_input 的 12 ms 去抖窗口，整个事件被丢掉。
 * 表现：方向键好使，回车永远进不去。
 *
 * 所以：谁按的谁负责自己的那一位，enc_sw_pressed() 返回三者的或。
 */
static volatile int s_sw_kbd;      /* 键盘 Enter / Space */
static volatile int s_sw_btn;      /* 面板上的 SW 按钮 */
static volatile int s_sw_script;   /* 自走演示脚本 */

/* ---- 旋钮格队列（ImGui 写，enc_step_pop 读）---- */
#define QCAP 256

static volatile int s_q[QCAP];
static volatile LONG s_head;
static volatile LONG s_tail;

/* 观测计数器：谁在驱动旋钮，看这两个数就够。
 *
 * 自检用它区分两件完全不同的事：
 *   「演示没关掉」   → 格数/电平还在被脚本喂，计数器持续增长
 *   「LUMEN 自己在动」→ 首页有 pulse / phase 弹簧动画，画面 hash 一直在变，
 *                       但没人按旋钮 —— 计数器不动
 * 只看画面 hash 是分不开这两件事的（第一版就错在这里）。 */
static volatile LONG s_stepsTaken;
static volatile LONG s_swEdges;

void host_enc_post_steps(int n)
{
    if (n == 0) return;

    int v = (n > 0) ? 1 : -1;
    int cnt = (n > 0) ? n : -n;

    for (int i = 0; i < cnt; i++) {
        LONG tail = s_tail;
        LONG next = (tail + 1) % QCAP;
        if (next == s_head) break;          /* 满了就丢，和板上一样不阻塞 */
        s_q[tail] = v;
        InterlockedExchange(&s_tail, next);
    }
}

void host_enc_set_sw(int down)
{
    host_enc_set_sw_src(HOST_SW_SCRIPT, down);
}

void host_enc_set_sw_src(int src, int down)
{
    int d = down ? 1 : 0;
    volatile int *slot = NULL;

    switch (src) {
        case HOST_SW_KBD:    slot = &s_sw_kbd;    break;
        case HOST_SW_BUTTON: slot = &s_sw_btn;    break;
        default:             slot = &s_sw_script; break;
    }

    if (*slot == d) return;

    *slot = d;

    /* 只在"这一路从松到按"时计数，判"有没有人按过"用 */
    if (d) InterlockedIncrement(&s_swEdges);
}

int host_enc_steps_taken(void)
{
    return (int)InterlockedCompareExchange(&s_stepsTaken, 0, 0);
}

int host_enc_sw_edges(void)
{
    return (int)InterlockedCompareExchange(&s_swEdges, 0, 0);
}

int host_enc_pending(void)
{
    int n = (int)(s_tail - s_head);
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
    for (;;) {
        LONG head = s_head;
        if (head == s_tail) return 0;
        int v = s_q[head];
        LONG next = (head + 1) % QCAP;
        if (InterlockedCompareExchange(&s_head, next, head) == head) {
            InterlockedIncrement(&s_stepsTaken);
            return v;
        }
    }
}

int enc_sw_pressed(void)
{
    return (s_sw_kbd || s_sw_btn || s_sw_script) ? 1 : 0;
}

/* 板上这里是"画面静止时忙采样 500 µs"（真的在轮询 GPIO）。
 *
 * **PC 端必须睡一下，不能空转。** 这里没有 GPIO 要采样，如果什么都不做，
 * 手动模式下 oled_ui 线程就会以 100% CPU 空转整圈主循环 —— 它把
 * ImGui 主线程饿死，窗口不响应、自检也跑不动（实测直接 HUNG）。
 *
 * 之前这里写的是"什么都不做，让给 ImGui 的 Sleep(16)"，那个前提不成立：
 * 两个线程是**各自独立**的，oled_ui 线程空转不会自动把 CPU 让出去。
 *
 * Sleep(1) 的量级和板上 500 µs 同阶；Windows 定时器精度粗一点（1~15 ms），
 * 对"人按键"这个场景完全够 —— 按键本身有 12 ms 去抖窗口。 */
void enc_burst_us(int us)
{
    (void)us;
    Sleep(1);
}
