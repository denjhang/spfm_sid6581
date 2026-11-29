/*
 * app_abi.h - 内核与 APP 之间唯一的约定。**故意只有三条。**
 *
 * 现在还不知道将来要做什么功能（播放列表？屏幕 UI？多芯片切换？网络？），
 * 所以不定义 API 表、不定义函数指针数组、不定义版本协商。第一版只解决
 * "能传、能跑、能回来"这三件事。
 *
 * 三条约定：
 *
 * 1. **APP 是一个 ELF，所有 PT_LOAD 段都落在 `APP_REGION_START` 起的
 *    256 KB 里**（`0x20040000`..`0x2007FFFF`）。这段是 SRAM，内核的
 *    bss 到 `0x2001AEA4` 就结束了，中间夹着一段堆（被 `_sbrk` 封顶在
 *    `APP_REGION_START`），所以不会撞上。
 *
 * 2. **APP 导出一个符号 `app_main`**，签名 `int app_main(void)`。
 *    返回值会回给上位机，用来验证跳转确实发生过。
 *
 * 3. **APP 跑完必须返回。** 它运行期间 Core 0 的 `tud_task()` 不被调用，
 *    USB 是停的；所以第一版只适合短任务，长任务要等下一版加"内核服务表"。
 *
 * 为什么不重定位：Cortex-M33 的 BL 跨度 ±16 MB，整个 520 KB SRAM 都在
 * `0x20000000` 一段里，所以固定链接之后**不需要任何重定位表**。装载器
 * 就是"逐段拷到 p_paddr、清 .bss、跳 entry"。
 */
#ifndef APP_ABI_H
#define APP_ABI_H

/* APP 的落点与容量。
 *
 *   0x20040000 .. 0x2007BFFF   代码 + rodata + data + bss（240 KB）
 *   0x2007C000 .. 0x2007FFFF   APP 自己的栈（16 KB，向下生长）
 *   0x20080000                 内核 Core 1 的栈（SCRATCH_X），不能越
 *
 * 内核的 bss 到 0x2001AEA4 就结束，中间是堆；堆被 app_loader.c 里的
 * `_sbrk` 封顶在 0x20040000，所以不会长进 APP 区。 */
#define APP_REGION_START   0x20040000u
#define APP_REGION_END     0x20080000u          /* SCRATCH_X 起点，不能越 */
#define APP_STACK_SIZE     (16u * 1024u)
#define APP_DATA_END       (APP_REGION_END - APP_STACK_SIZE)
#define APP_STACK_TOP      APP_REGION_END
#define APP_REGION_SIZE    (APP_REGION_END - APP_REGION_START)

/* APP 的入口符号名。装载器按名字找，找不到就拒绝运行——这样"传错文件"
 * 只会报错，不会跳进一段随机代码。 */
#define APP_ENTRY_SYMBOL   "app_main"

#endif /* APP_ABI_H */
