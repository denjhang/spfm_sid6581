/*
 * rpfm_fs.c - littlefs 的块设备胶水 + 挂载。
 *
 * 只有四个回调，全部是"把块号翻译成 flash 偏移，然后调 SDK"：
 *
 *   read  -> memcpy 从 XIP 窗口，不需要任何 flash 命令，最快
 *   prog  -> flash_range_program()，必须 4 字节对齐、256 字节整页
 *   erase -> flash_range_erase()
 *   sync  -> 空
 *
 * 三个参数的取值是照着物理约束定的，不是随便填：
 *
 *   read_size  = 1        XIP 读可以任意字节对齐，限制最松
 *   prog_size  = 256      NOR 的页编程单位，硬件如此
 *   cache_size = 256      必须同时是 read 和 prog 的倍数，取最小值省 RAM
 *   block_size = 4096     擦除单位，硬件如此
 *
 * 关键：littlefs 保证 prog 的 (off, size) 是 prog_size 对齐的
 * （lfs_bd_prog 里有 LFS_ASSERT(off + size <= block_size)，
 * 并且 prog_cache 按 prog_size 刷出）。所以这里不需要自己做读-改-写，
 * 直接交给 flash_range_program() 即可。
 *
 * XIP 停摆：prog/erase 期间 flash 不可取指，必须走 flash_safe_execute()，
 * 它要求 Core 1 调过 multicore_lockout_victim_init()（main.c 已加）。
 */
#include "rpfm_fs.h"
#include "flash_layout.h"

#include <string.h>
#include "hardware/flash.h"
#include "pico/flash.h"
#include "pico/stdlib.h"

static lfs_t s_lfs;
static bool  s_mounted;

/* littlefs 的读写缓存和 lookahead 都放在静态区，避免 malloc。
 * 三个缓冲区一共 544 字节。 */
static uint8_t s_read_buf[256];
static uint8_t s_prog_buf[256];
static uint8_t s_look_buf[32];

/* ---- flash 操作的安全包装 -------------------------------------------- */

typedef struct {
    uint32_t off;
    const void *data;
    size_t len;
} flash_op_t;

static void do_erase(void *p)
{
    const flash_op_t *op = (const flash_op_t *)p;
    flash_range_erase(op->off, op->len);
}

static void do_prog(void *p)
{
    const flash_op_t *op = (const flash_op_t *)p;
    flash_range_program(op->off, op->data, op->len);
}

/* ---- littlefs 回调 --------------------------------------------------- */

static int bd_read(const struct lfs_config *c, lfs_block_t block,
                   lfs_off_t off, void *buffer, lfs_size_t size)
{
    (void)c;
    uint32_t addr = LFS_OFFSET + block * RPFM_FS_BLOCK_SIZE + off;
    /* XIP 窗口是普通地址空间，直接读。128 MB 窗口里 flash 只占前 16 MB。 */
    memcpy(buffer, (const void *)(XIP_BASE + addr), size);
    return 0;
}

static int bd_prog(const struct lfs_config *c, lfs_block_t block,
                   lfs_off_t off, const void *buffer, lfs_size_t size)
{
    (void)c;
    flash_op_t op;
    op.off  = LFS_OFFSET + block * RPFM_FS_BLOCK_SIZE + off;
    op.data = buffer;
    op.len  = size;

    if (flash_safe_execute(do_prog, &op, 1000) != PICO_OK)
        return LFS_ERR_IO;
    return 0;
}

static int bd_erase(const struct lfs_config *c, lfs_block_t block)
{
    (void)c;
    flash_op_t op;
    op.off  = LFS_OFFSET + block * RPFM_FS_BLOCK_SIZE;
    op.data = NULL;
    op.len  = RPFM_FS_BLOCK_SIZE;

    if (flash_safe_execute(do_erase, &op, 1000) != PICO_OK)
        return LFS_ERR_IO;
    return 0;
}

static int bd_sync(const struct lfs_config *c)
{
    (void)c;
    return 0;
}

/* ---- 配置 ------------------------------------------------------------ */

static const struct lfs_config s_cfg = {
    .read  = bd_read,
    .prog  = bd_prog,
    .erase = bd_erase,
    .sync  = bd_sync,

    .read_size      = 1,
    .prog_size      = 256,
    .block_size     = RPFM_FS_BLOCK_SIZE,
    .block_count    = RPFM_FS_BLOCK_COUNT,
    .cache_size     = 256,
    .lookahead_size = 32,
    /* 400 次擦除后开始把元数据搬到别的块，做块级磨损均衡。
     * littlefs 文档建议 100-1000；400 在 3968 块的卷上意味着
     * 元数据会绕卷走一圈，不会钉在开头几个块。 */
    .block_cycles   = 400,

    .read_buffer = s_read_buf,
    .prog_buffer = s_prog_buf,
    .lookahead_buffer = s_look_buf,
};

/* ---- 对外 ------------------------------------------------------------ */

int rpfm_fs_init(void)
{
    int err = lfs_mount(&s_lfs, &s_cfg);
    if (err == 0) {
        s_mounted = true;
        return 0;
    }

    /* 挂不上就格式化。这只会动 flash 尾部（0x080000 之后），
     * 固件在 0x000000-0x080000，碰不到。 */
    err = lfs_format(&s_lfs, &s_cfg);
    if (err != 0) return err;

    err = lfs_mount(&s_lfs, &s_cfg);
    if (err != 0) return err;

    s_mounted = true;
    return 0;
}

lfs_t *rpfm_fs(void) { return s_mounted ? &s_lfs : NULL; }

/* littlefs 2.x 的 lfs_fs_stat 只报容量，不报已用块数。用 traverse 数一遍：
 * 回调里把 ctx 当作计数器加一，就能得到"被任何对象占用的块数"。 */
static int count_block(void *ctx, lfs_block_t block)
{
    (void)block;
    (*(uint32_t *)ctx)++;
    return 0;
}

void rpfm_fs_stat(uint32_t *total_blocks, uint32_t *used_blocks)
{
    *total_blocks = RPFM_FS_BLOCK_COUNT;
    *used_blocks  = 0;

    if (!s_mounted) return;

    struct lfs_fsinfo info;
    if (lfs_fs_stat(&s_lfs, &info) == 0 && info.block_count)
        *total_blocks = info.block_count;

    uint32_t used = 0;
    if (lfs_fs_traverse(&s_lfs, count_block, &used) == 0)
        *used_blocks = used;
}
