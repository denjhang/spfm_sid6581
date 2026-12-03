/* bridge.c - WASM 导出层：把 oled_ui.c 的内部状态暴露给 JS
 *
 * ## 一个重要的发现：不需要 host_port.c
 *
 * 计划里写的是"写 host_port.c 实现九根 lm_port_t 指针"。实际读 oled_ui.c 才
 * 发现**它自己已经实现了**（port_millis / port_keys / port_flush /
 * port_contrast / port_power，2240 行文件里的 2036-2050 那一小段），而那五个
 * 函数只调 sh1107_* 和 enc_* —— 也就是平台原语，不是 lm_port_t 本身。
 *
 * 所以只要 stubs.c 顶替 sh1107_page.c + enc.c，oled_ui.c 一行不改就能编，
 * 连 port 都不用重写。这比"再写一份 host_port.c"更符合 M2 的判据：
 * 证明的是同一份代码、同一条路径，而不是"我另写了一个能在浏览器里跑的版本"。
 *
 * ## main() 怎么处理
 *
 * oled_ui.c 有 main()，里面有完整的一次性初始化（页面对象、port 表、
 * lm_ui_init、--rot 写入、lm_ui_start）和主循环。那 40 行初始化没法从外面
 * 单独调，所以这里**直接把 main() 当入口用**，靠编译期改名避开与 emscripten
 * 的 main 冲突：
 *
 *     emcc ... -Dmain=oled_ui_main
 *
 * 主循环里每一个 while 迭代都会走到 enc_burst_us()（就是板上"画面静止时
 * 忙采样编码器"那个点），stubs.c 把它实现成 emscripten_sleep(0) —— 于是
 * 配合 -sASYNCIFY，这圈循环变成一个由浏览器事件循环驱动的协程：
 * 每次 yield 回到 JS 一帧，JS 就能喂按键、读帧缓冲。
 *
 * 这仍然是**板上那一份完全相同的控制流**，不是另写的驱动。
 */
#include <stdint.h>
#include <string.h>

/* stubs.c 里提供的读取口 */
extern const uint8_t *sim_fb_ptr(void);
extern int      sim_rot(void);
extern uint16_t sim_dirty(void);
extern uint32_t sim_flush_count(void);
extern int      sim_display_on(void);
extern uint8_t  sim_contrast(void);

/* oled_ui.c 的 main（编译期被 -Dmain=oled_ui_main 改过名） */
int oled_ui_main(int argc, char **argv);

/* stubs.c 里的编码器假件要读这两个状态 */
int  g_sim_enter_down;        /* 1 = SW 按住 */
static int s_sim_steps;       /* 待投的旋钮格数（正=下，负=上） */

int sim_enter_down(void)      { return g_sim_enter_down; }

/* 板上 enc_step_pop() 的契约是"每次返回 -1/0/+1"（pump_encoder 是
 * `while ((step = enc_step_pop()) != 0)`）。所以这里也必须一格一格吐，
 * 不能把 sim_post_step(3) 存成 3 再整块返回 —— 那样 pump_encoder 只投
 * 一次 NEXT，另外两格丢了。 */
int sim_take_step(void)
{
  if (s_sim_steps > 0) { s_sim_steps--; return 1; }
  if (s_sim_steps < 0) { s_sim_steps++; return -1; }
  return 0;
}

/* ---- 导出给 JS ---- */

/* 起 UI。第一次调用会进 oled_ui_main 的主循环，遇到第一个 yield 就返回，
 * 之后由浏览器的 setTimeout/ASYNCIFY 调度继续跑。 */
void sim_boot(void)
{
  static char a0[] = "oled_ui";
  char *argv[1] = { a0 };
  oled_ui_main(1, argv);
}

/* 按键电平。**只设 Enter(SW)**：3 键布局下旋钮产的是 PRESS 事件（见
 * sim_post_step），SW 才是那条走 lm_input 的掩码路径。 */
void sim_set_enter(int down) { g_sim_enter_down = down ? 1 : 0; }

/* 旋钮转格：正数 = 下一项。板上 pump_encoder 每轮把它们转成
 * lm_ui_post(LM_KEY_NEXT/PREV, LM_PRESS)，这里只排队。 */
void sim_post_step(int n) { s_sim_steps += n; }

/* 帧缓冲（128x16 页格式，逻辑坐标，未旋转） */
const uint8_t *sim_fb(void)  { return sim_fb_ptr(); }

/* 面板第 (x,y) 个像素，已按当前旋转角度换算。JS 侧直接问这个，
 * 不自己写转置 —— 两边各写一份必然会差一个镜像。 */
int sim_pixel_xy(int x, int y)
{
  extern int sim_pixel(int x, int y);
  return sim_pixel(x, y);
}

/* 一次性把整幅 128x128 抖成 JS 的像素数组（1 字节一个像素）。
 * 按行优先，out 由 JS 提供（Module.HEAPU8 上的缓冲）。 */
void sim_dump_frame(uint8_t *out)
{
  extern void sim_dump(uint8_t *out);
  sim_dump(out);
}

/* 状态给 JS 看：旋转 / 脏页 / 帧号 / 面板开关 / 对比度 */
int sim_state(int what)
{
  switch (what)
    {
      case 0: return sim_rot();
      case 1: return (int)sim_dirty();
      case 2: return (int)sim_flush_count();
      case 3: return sim_display_on();
      case 4: return (int)sim_contrast();
      default: return 0;
    }
}
