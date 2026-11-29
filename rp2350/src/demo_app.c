/* 位置无关性验证用：故意放一堆需要重定位的东西。
 *
 * 关键在**返回值能区分"套了重定位"和"没套"**。
 * 之前那版把指针地址加进 sum 再取低 8 位，而 APP 区是 0x20040000 —— 低
 * 16 位根本不受基址影响，所以装载器一条重定位都没套也能算出同样的数，测试
 * 是瞎的。
 *
 * 现在取的是绝对指针的**高 16 位**：
 *   套了重定位   -> 0x2004（APP_REGION_START 的高半字）
 *   没套         -> 0x0000（基址 0 链接的原始值）
 * 一眼就能分开。
 *
 * 三类需要重定位的写法都在这里，覆盖装载器的两条路径：
 *   .text 里的字面量池（PC 相对取常量地址）      -> .rel.text
 *   .data 里初始化的指针                          -> .rel.data
 *   .bss 里的数组（同样走字面量池取地址）         -> .rel.text */
#include <stdint.h>

static const char *const s_names[] = { "alpha", "beta", "gamma", "delta" };
static uint32_t s_counters[4];

/* 非 const、volatile 的初始化指针 => 必须落在 .data 并且装载器必须改这一项，
 * 否则它指向基址 0 附近的野地址。
 *
 * volatile 和 noinline 都是必须的：gcc 能看穿 static 变量的初值，直接常量
 * 折叠成地址，于是 .data 变成空段、装载器的 .rel.data 路径一条都不测。 */
static uint32_t *volatile s_dyn_ptr = &s_counters[2];

__attribute__((noinline)) static uint32_t deref(const uint32_t *p) { return *p; }

int app_main(void)
{
    /* 先证明 .bss 确实被清零了：装载器只 memset 了 p_memsz-p_filesz 那一段。 */
    if (s_counters[0] != 0 || s_counters[2] != 0) return 0xDEAD0000;

    /* 写一遍，证明 .bss 可写、且地址算对了（写到自己的数组里）。 */
    for (int i = 0; i < 4; i++) s_counters[i] = (uint32_t)i + 1;

    /* .data 里的指针被重定位过，才指得到 s_counters[2]。 */
    if (deref(s_dyn_ptr) != 3) return 0xDEAD0001;

    /* 高半字：0x2004 = 重定位成功，0x0000 = 一条都没套。 */
    uint32_t hi = (uint32_t)((uintptr_t)s_names[0] >> 16);

    /* 底部带上两个魔数，证明代码从头跑到尾。 */
    return (int)(0xA5A50000u | ((hi & 0xFFu) << 8) | 0x5Au);
}
