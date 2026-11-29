/*
 * app.ld - APP 的链接脚本。**链接基址是 0，实际落点由装载器决定。**
 *
 * 为什么基址 0：APP 必须位置无关。业务代码一增长、内核 bss 一变化，
 * "APP 区从哪开始、有多大"就变了；如果 APP 固定链接在某个绝对地址，
 * 每次变化都要重新编译 APP。基址 0 之后，ELF 里所有地址都是"相对基址
 * 的偏移"，装载器把它拷到任意地址、再用 --emit-relocs 留下的重定位表
 * 打一遍补丁，同一份 ELF 就能在任何位置跑。
 *
 * 保留的重定位只有两类（都是数据里的绝对地址）：
 *   R_ARM_ABS32      32 位绝对指针 —— 指针表、`ldr r0, =sym` 的字面量池
 *   R_ARM_RELATIVE   相对基址的自引用
 * 代码里的 B/BL 是 PC 相对寻址，不需要重定位；Cortex-M33 的 ±16 MB 跨度
 * 覆盖整个 SRAM，所以也不存在"跳太远"的问题。
 *
 * 代价是 APP 里不能有 .ARM.exidx（异常展开表）——它引用绝对地址，而
 * 我们不用 C++ 异常，直接丢掉。
 */
ENTRY(app_main)

MEMORY
{
    /* 基址 0，长度只用来给 ld 做溢出检查。真正的容量由装载器在运行时算，
     * 所以这里放宽到 1 MB，让它永远不会因为布局变化而链接失败。 */
    APP_RAM(rwx) : ORIGIN = 0x00000000, LENGTH = 0x100000
}

SECTIONS
{
    .text : {
        KEEP(*(.text.app_main))
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
    } > APP_RAM

    .data : {
        *(.data .data.*)
        . = ALIGN(4);
    } > APP_RAM

    .bss (NOLOAD) : {
        __bss_start__ = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end__ = .;
    } > APP_RAM

    /DISCARD/ : {
        *(.ARM.exidx*)
        *(.ARM.extab*)
        *(.comment)
        *(.note*)
        *(.interp)
        *(.dynamic)
        *(.dynsym)
        *(.dynstr)
        *(.hash)
        *(.gnu.hash)
    }
}
