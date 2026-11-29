/*
 * app_loader.c - 从 littlefs 读 ELF，套重定位，装进 SRAM，跳过去跑，再回来。
 *
 * ## 为什么要重定位
 *
 * APP 链接基址是 0（见 src/app.ld），ELF 里所有地址都是相对基址的偏移。
 * 装载器把段拷到 `base + p_vaddr`，再按 `--emit-relocs` 留下的重定位表
 * 把数据里的绝对地址补上 base。这样：
 *
 *   - APP 不需要知道自己在哪，也不需要知道内核 bss 有多大；
 *   - 内核加功能、业务代码增减导致布局变化时，**APP 不用重新编译**；
 *   - 同一份 ELF 装在任意地址都能跑。
 *
 * 只处理两类重定位，算法都是 `*(u32*)loc += base`：
 *
 *   R_ARM_ABS32      (2)   32 位绝对指针：指针表、字面量池里的 `=sym`
 *   R_ARM_RELATIVE   (23)  相对基址的自引用
 *
 * 代码里的 B/BL 是 PC 相对寻址，本来就不需要重定位；Cortex-M33 的
 * ±16 MB 跨度覆盖整个 SRAM，所以不存在跳太远的问题。遇到别的类型
 * （例如引用 APP 外部符号的 JUMP24）就拒绝运行 —— 那个需要符号解析，
 * 是下一版内核服务表要做的事。
 *
 * ## 三处必须小心
 *
 * 1. **堆要封顶。** SDK 的 `_sbrk` 默认顶到 `__StackLimit`（0x20080000），
 *    会吃掉整个 APP 区。这里用强定义覆盖，上限压到 APP_REGION_START。
 *
 * 2. **APP 要用自己的栈。** Core 0 的栈只有 4 KB（SCRATCH_Y），一个带
 *    局部数组的 APP 很容易顶穿到 Core 1 的栈上。跳转时把 SP 换到 APP 区
 *    顶部，返回前换回来。
 *
 * 3. **跳转前后 DSB + ISB。** 刚写进去的代码在 SRAM 里，流水线里可能还有
 *    旧指令。
 */
#include "app_loader.h"
#include "app_abi.h"
#include "rpfm_fs.h"
#include "protocol.h"

#include <string.h>
#include "pico/stdlib.h"

/* ---- 堆封顶 ---------------------------------------------------------- *
 * 强定义覆盖 SDK 的 __weak _sbrk。上限 = APP 区起点，所以堆永远长不进
 * APP 区；`lcd.c` 里那个 malloc 在 APP 区之下照常可用。 */
extern char end;

void *_sbrk(int incr)
{
    static char *heap_end;
    char *prev;

    if (heap_end == 0)
        heap_end = &end;

    prev = heap_end;
    char *next = heap_end + incr;

    if (next > (char *)APP_REGION_START)
        return (char *)-1;

    heap_end = next;
    return prev;
}

/* ---- ELF 结构（只定义用到的字段） ------------------------------------ */

#define ET_EXEC      2
#define EM_ARM       40
#define PT_LOAD      1
#define SHT_REL      9

#define R_ARM_ABS32      2
#define R_ARM_RELATIVE   23

typedef struct {
    uint8_t  e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint32_t e_entry;
    uint32_t e_phoff;
    uint32_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} elf32_ehdr_t;

typedef struct {
    uint32_t p_type;
    uint32_t p_offset;
    uint32_t p_vaddr;
    uint32_t p_paddr;
    uint32_t p_filesz;
    uint32_t p_memsz;
    uint32_t p_flags;
    uint32_t p_align;
} elf32_phdr_t;

typedef struct {
    uint32_t sh_name;
    uint32_t sh_type;
    uint32_t sh_flags;
    uint32_t sh_addr;
    uint32_t sh_offset;
    uint32_t sh_size;
    uint32_t sh_link;
    uint32_t sh_info;
    uint32_t sh_addralign;
    uint32_t sh_entsize;
} elf32_shdr_t;

typedef struct {
    uint32_t r_offset;
    uint32_t r_info;
} elf32_rel_t;

#define R_SYM(info)  ((info) >> 8)
#define R_TYPE(info) ((info) & 0xFF)

/* ---- 跳转 trampoline ------------------------------------------------- *
 * r0 = 入口地址，r1 = APP 栈顶。返回值是 app_main() 的返回值。
 *
 * 用 naked 是因为编译器不允许在普通函数中间改 SP：它已经把局部变量和
 * 返回地址放在当前栈上了，改 SP 之后再 return 会飞到别处。
 *
 * 参数直接用 r0/r1（AAPCS 前两个整数参数就是它们），所以不需要任何
 * inline-asm 操作数 —— 带了反而会在 naked 里出符号引用问题。 */
__attribute__((naked)) static int app_trampoline(void *entry, void *sp)
{
    __asm volatile(
        ".syntax unified        \n"
        "push  {r4-r11, lr}     \n"
        "mov   r4, sp           \n"
        "mov   sp, r1           \n"
        "blx   r0               \n"
        "mov   sp, r4           \n"
        "pop   {r4-r11, pc}     \n");
}

/* ---- 状态 ------------------------------------------------------------ */

static app_run_result_t s_last;

const app_run_result_t *app_last_result(void) { return &s_last; }

/* ---- 装载 ------------------------------------------------------------ */

static int read_at(lfs_t *fs, lfs_file_t *f, uint32_t off, void *buf, uint32_t n)
{
    if (lfs_file_seek(fs, f, (lfs_soff_t)off, LFS_SEEK_SET) < 0) return -1;
    if (lfs_file_read(fs, f, buf, n) != (lfs_ssize_t)n) return -1;
    return 0;
}

app_run_result_t app_run(const char *path)
{
    app_run_result_t r;
    memset(&r, 0, sizeof r);
    r.rc = APP_OK;

    lfs_t *fs = rpfm_fs();
    if (!fs) { r.rc = APP_ERR_NOFS; s_last = r; return r; }

    lfs_file_t f;
    if (lfs_file_open(fs, &f, path, LFS_O_RDONLY) != 0) {
        r.rc = APP_ERR_NOENT; s_last = r; return r;
    }

    elf32_ehdr_t eh;
    if (lfs_file_read(fs, &f, &eh, sizeof eh) != (lfs_ssize_t)sizeof eh) {
        /* 短到装不下 ELF 头的文件不是 ELF。报 READ 会让人去查 flash。 */
        r.rc = APP_ERR_NOTELF; goto out;
    }

    if (eh.e_ident[0] != 0x7F || eh.e_ident[1] != 'E' ||
        eh.e_ident[2] != 'L'  || eh.e_ident[3] != 'F') {
        r.rc = APP_ERR_NOTELF; goto out;
    }
    if (eh.e_machine != EM_ARM)  { r.rc = APP_ERR_NOTARM;  goto out; }
    if (eh.e_type    != ET_EXEC) { r.rc = APP_ERR_NOTEXEC; goto out; }
    if (eh.e_phentsize != sizeof(elf32_phdr_t) ||
        eh.e_shentsize != sizeof(elf32_shdr_t)) {
        r.rc = APP_ERR_NOTELF; goto out;
    }

    /* 基址是运行时算的：APP 位置无关，所以将来把 APP 区挪走（例如给屏幕
     * 帧缓冲让路）只改一个宏，APP 不用重编译。 */
    const uint32_t base = APP_REGION_START;

    /* 第一遍：只检查，不写。半个 APP 比不装更危险。 */
    uint32_t max_end = 0;
    for (uint16_t i = 0; i < eh.e_phnum; i++) {
        elf32_phdr_t ph;
        if (read_at(fs, &f, eh.e_phoff + (uint32_t)i * eh.e_phentsize,
                    &ph, sizeof ph) != 0) {
            r.rc = APP_ERR_READ; goto out;
        }
        if (ph.p_type != PT_LOAD || ph.p_memsz == 0) continue;

        /* 基址 0 链接 => p_vaddr 是偏移，越界检查按"偏移 + 大小"，
         * 写成减法形式避免加法溢出。 */
        if (ph.p_vaddr >= APP_REGION_SIZE ||
            ph.p_memsz > APP_REGION_SIZE - ph.p_vaddr) {
            r.rc = APP_ERR_OUTOFRANGE; goto out;
        }
        uint32_t end = ph.p_vaddr + ph.p_memsz;
        if (end > max_end) max_end = end;
    }
    if (max_end == 0) { r.rc = APP_ERR_NOTEXEC; goto out; }

    /* 栈放在所有段之上，8 字节对齐（AAPCS 要求）。 */
    uint32_t stack_low = (max_end + 7u) & ~7u;
    uint32_t stack_top = stack_low + APP_STACK_SIZE;
    if (stack_top > APP_REGION_SIZE) { r.rc = APP_ERR_OUTOFRANGE; goto out; }

    /* 入口：基址 0 链接 => e_entry 是偏移。 */
    if (eh.e_entry >= APP_REGION_SIZE) { r.rc = APP_ERR_NOENTRY; goto out; }

    /* 第二遍：真正拷贝。 */
    for (uint16_t i = 0; i < eh.e_phnum; i++) {
        elf32_phdr_t ph;
        if (read_at(fs, &f, eh.e_phoff + (uint32_t)i * eh.e_phentsize,
                    &ph, sizeof ph) != 0) {
            r.rc = APP_ERR_READ; goto out;
        }
        if (ph.p_type != PT_LOAD || ph.p_memsz == 0) continue;

        uint8_t *dst = (uint8_t *)(base + ph.p_vaddr);

        if (ph.p_filesz) {
            if (read_at(fs, &f, ph.p_offset, dst, ph.p_filesz) != 0) {
                r.rc = APP_ERR_READ; goto out;
            }
            r.bytes += ph.p_filesz;
        }
        if (ph.p_memsz > ph.p_filesz)
            memset(dst + ph.p_filesz, 0, ph.p_memsz - ph.p_filesz);

        r.segs++;
    }

    /* 第三遍：套重定位表。--emit-relocs 会留下 .rel.text/.rel.data 之类，
     * 全是 SHT_REL。 */
    for (uint16_t i = 0; i < eh.e_shnum; i++) {
        elf32_shdr_t sh;
        if (read_at(fs, &f, eh.e_shoff + (uint32_t)i * eh.e_shentsize,
                    &sh, sizeof sh) != 0) {
            r.rc = APP_ERR_READ; goto out;
        }
        if (sh.sh_type != SHT_REL || sh.sh_size == 0) continue;

        uint32_t n = sh.sh_size / sizeof(elf32_rel_t);
        for (uint32_t k = 0; k < n; k++) {
            elf32_rel_t rel;
            if (read_at(fs, &f, sh.sh_offset + k * sizeof(elf32_rel_t),
                        &rel, sizeof rel) != 0) {
                r.rc = APP_ERR_READ; goto out;
            }

            uint32_t type = R_TYPE(rel.r_info);

            /* 只处理"基址加数"这一类。其余（包括引用 APP 外部符号的）
             * 需要符号解析，第一版不做，直接拒绝 —— 让它在这里失败，
             * 而不是跳到一段错地址上。 */
            if (type != R_ARM_ABS32 && type != R_ARM_RELATIVE) {
                r.rc = APP_ERR_RELOC; goto out;
            }
            if (rel.r_offset >= APP_REGION_SIZE - 3) {
                r.rc = APP_ERR_OUTOFRANGE; goto out;
            }

            uint32_t *loc = (uint32_t *)(base + rel.r_offset);
            *loc += base;
            r.relocs++;
        }
    }

out:
    lfs_file_close(fs, &f);

    if (r.rc != APP_OK) { s_last = r; return r; }
    if (r.segs == 0)    { r.rc = APP_ERR_NOTEXEC; s_last = r; return r; }

    /* 刚写进去的代码在 SRAM 里，流水线里可能还有旧指令。 */
    __asm volatile("dsb 0xF" ::: "memory");
    __asm volatile("isb 0xF" ::: "memory");

    r.entry = base + eh.e_entry;
    r.ret = app_trampoline((void *)r.entry, (void *)(base + stack_top));

    s_last = r;
    return r;
}
