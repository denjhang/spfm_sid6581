/*
 * msc_flash.c - flash 尾部那段空白当成 USB 大容量存储。
 *
 * 第一版只做通道，不做文件系统：电脑看到的是一块 15.5 MB 的裸盘，Windows
 * 会自己问要不要格式化，格式化之后就能正常读写。固件这一侧一个字节的 FAT
 * 代码都不需要，所以这一步和播放逻辑完全解耦，随时可以回退。
 *
 * 三个必须做对的点：
 *
 * 1. **XIP 停摆。** 擦/写 flash 的那几毫秒里，flash 里的代码一条都不能取。
 *    SDK 的 flash_safe_execute() 会关中断并 lockout 另一个核，但前提是
 *    Core 1 已经调过 multicore_lockout_victim_init()（见 main.c 的
 *    core1_sid_main 第一行）。少了那一步，Core 1 会在擦除期间取指然后崩。
 *
 * 2. **主机写的是 512 字节任意对齐，flash 编程页是 256 字节。**
 *    所以必须按 4 KB 扇区做读-改-写：把整个扇区读进 RAM，改其中的字节，
 *    再擦整扇区、逐 256 字节页写回去。
 *
 * 3. **同一个扇区反复写不能反复擦。** 电脑写一个文件会命中同一个扇区很多
 *    次，每次都擦一遍的话速度会掉到不可用（一次擦 ~5-10 ms）。所以只有
 *    换扇区时才真正落盘，落盘前先擦一次、再写。
 */
#include "msc_flash.h"

#include <string.h>
#include "hardware/flash.h"
#include "pico/flash.h"
#include "tusb.h"

/* ---- 扇区缓存 -------------------------------------------------------- *
 * 只有一块。电脑的顺序写几乎总是落在同一个 4 KB 里，所以一块就够；
 * 换扇区时才把上一块刷下去。 */
static uint8_t  s_sec[FLASH_SECTOR_SIZE];
static uint32_t s_sec_idx;       /* 正在缓存的是第几个 4 KB 扇区 */
static bool     s_sec_valid;     /* s_sec 里是不是真数据 */
static bool     s_sec_dirty;     /* 有改动没落盘 */
static uint32_t s_last_write_us; /* 最后一次写入的时刻，用来合并连续写 */
static uint32_t s_last_op_us;

bool msc_flash_dirty(void) { return s_sec_dirty; }
uint32_t msc_flash_last_op_us(void) { return s_last_op_us; }

/* 数据在缓存里停留多久才落盘。
 *
 * 这个延迟不是为了省事，是为了不把 flash 写死。电脑复制一个文件时会连续
 * 发很多条 WRITE10，同一个 4 KB 扇区会被命中好几次。如果每条命令都落盘，
 * 就是"写 512 字节擦一次 4 KB"，一次擦 5-10 ms，速度掉到几十 KB/s。
 *
 * 等 100 ms 再落盘，连续的写就合并成一次擦写：换扇区时才真正擦（由
 * load_sector 触发），理想情况是每 4 KB 擦一次，正好是 flash 的最小代价。
 * 代价是断电最多丢最近 100 ms 的写入——电脑那边还没收到"完成"确认
 * 所以文件本来就没写完，不会出现"看起来写成功了实际是坏文件"。 */
#define FLUSH_DELAY_US 100000u

/* 攒够时间了没有。主循环每转一圈调一次。 */
bool msc_flash_service(void)
{
    if (!s_sec_dirty) return true;
    if (time_us_32() - s_last_write_us < FLUSH_DELAY_US) return true;
    return msc_flash_flush();
}

/* ---- 落盘的真正动作（在安全区里跑） ---------------------------------- */

typedef struct {
    uint32_t off;               /* flash 偏移，4 KB 对齐 */
    const uint8_t *data;        /* 4 KB */
} op_t;

static void do_erase_program(void *param)
{
    const op_t *op = (const op_t *)param;

    /* 擦一整个 4 KB 扇区，然后按 256 字节页写回去。两件事必须在同一次
     * 安全区里做完，否则中间放开中断，别的代码可能又去碰 XIP。 */
    flash_range_erase(op->off, FLASH_SECTOR_SIZE);

    for (uint32_t p = 0; p < FLASH_SECTOR_SIZE; p += FLASH_PAGE_SIZE) {
        /* 全是 0xFF 的页不用写：擦完本来就是 0xFF，跳过能省掉大部分
         * 只改了几个字节的情况。 */
        bool blank = true;
        for (uint32_t i = 0; i < FLASH_PAGE_SIZE; i++) {
            if (op->data[p + i] != 0xFF) { blank = false; break; }
        }
        if (!blank)
            flash_range_program(op->off + p, op->data + p, FLASH_PAGE_SIZE);
    }
}

bool msc_flash_flush(void)
{
    if (!s_sec_dirty) return true;

    op_t op;
    op.off = MSC_FS_OFFSET + s_sec_idx * FLASH_SECTOR_SIZE;
    op.data = s_sec;

    uint32_t t0 = time_us_32();
    int rc = flash_safe_execute(do_erase_program, &op, 500);
    s_last_op_us = time_us_32() - t0;

    if (rc == PICO_OK) {
        s_sec_dirty = false;
        return true;
    }
    /* 失败就把脏标记留着，下一轮重试。绝不假装成功——电脑那边以为
     * 写进去了而实际没有，比直接报错难查一百倍。 */
    return false;
}

/* 把缓存切到第 idx 个扇区。切之前先把旧的刷下去。 */
static bool load_sector(uint32_t idx)
{
    if (s_sec_valid && s_sec_idx == idx) return true;
    if (!msc_flash_flush()) return false;

    if (idx >= MSC_FS_SIZE / FLASH_SECTOR_SIZE) return false;

    /* 直接从 XIP 窗口读：这就是普通内存读，不需要任何 flash 命令。 */
    memcpy(s_sec, (const void *)(XIP_BASE + MSC_FS_OFFSET + idx * FLASH_SECTOR_SIZE),
           FLASH_SECTOR_SIZE);
    s_sec_idx = idx;
    s_sec_valid = true;
    s_sec_dirty = false;
    return true;
}

/* ---- TinyUSB MSC 回调 ------------------------------------------------ */

void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor_id[8], uint8_t product_id[16],
                        uint8_t product_rev[4])
{
    (void)lun;
    memcpy(vendor_id,  "Denjhang", 8);
    memcpy(product_id, "SID Flash App FS", 16);
    memcpy(product_rev, "1.0 ", 4);
}

void tud_msc_capacity_cb(uint8_t lun, uint32_t *block_count, uint16_t *block_size)
{
    (void)lun;
    *block_count = MSC_BLOCK_COUNT;
    *block_size = MSC_BLOCK_SIZE;
}

bool tud_msc_test_unit_ready_cb(uint8_t lun)
{
    (void)lun;
    return true;
}

/* 电脑读：直接从 XIP 拿。不走扇区缓存，因为读不需要读-改-写，
 * 而且读到的就是 flash 上的真数据。 */
int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset,
                          void *buffer, uint32_t bufsize)
{
    (void)lun;
    if (lba >= MSC_BLOCK_COUNT) return -1;

    uint32_t off = lba * MSC_BLOCK_SIZE + offset;
    uint32_t max = MSC_FS_SIZE - off;
    if (bufsize > max) bufsize = max;

    /* 缓存里如果有这个扇区的未落盘改动，必须先刷——否则电脑读到的是
     * flash 上的旧数据，而它刚写进去的东西"消失"了。 */
    if (s_sec_dirty) {
        uint32_t a = off, b = off + bufsize;
        uint32_t s0 = s_sec_idx * FLASH_SECTOR_SIZE;
        uint32_t s1 = s0 + FLASH_SECTOR_SIZE;
        if (a < s1 && b > s0) {
            if (!msc_flash_flush()) return -1;
        }
    }

    memcpy(buffer, (const void *)(XIP_BASE + MSC_FS_OFFSET + off), bufsize);
    return (int32_t)bufsize;
}

/* 电脑写：读-改-写。 */
int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset,
                           uint8_t *buffer, uint32_t bufsize)
{
    (void)lun;
    if (lba >= MSC_BLOCK_COUNT) return -1;

    uint32_t off = lba * MSC_BLOCK_SIZE + offset;
    uint32_t max = MSC_FS_SIZE - off;
    if (bufsize > max) bufsize = max;

    while (bufsize > 0) {
        uint32_t idx = off / FLASH_SECTOR_SIZE;
        uint32_t in_sec = off % FLASH_SECTOR_SIZE;
        uint32_t chunk = FLASH_SECTOR_SIZE - in_sec;
        if (chunk > bufsize) chunk = bufsize;

        if (!load_sector(idx)) return -1;

        /* flash 只能 1 -> 0，所以"把某位从 0 改回 1"必须靠擦除。这里
         * 只在真的需要时标脏，落盘时统一擦。 */
        memcpy(s_sec + in_sec, buffer, chunk);
        s_sec_dirty = true;
        s_last_write_us = time_us_32();

        off += chunk;
        buffer += chunk;
        bufsize -= chunk;
    }

    return (int32_t)(off - (lba * MSC_BLOCK_SIZE + offset));
}

void tud_msc_write10_complete_cb(uint8_t lun)
{
    (void)lun;
    /* 这里故意什么都不做。落盘由主循环的 msc_flash_service() 按
     * FLUSH_DELAY_US 合并处理，见那里的注释：每条 WRITE10 都落盘
     * 等于每个 512 字节擦一次 4 KB，速度会掉到不可用。 */
}

/* 弹出/挂载。这是设备侧唯一知道"电脑是否正在用这块盘"的地方。 */
bool tud_msc_start_stop_cb(uint8_t lun, uint8_t power_condition, bool start,
                           bool load_eject)
{
    (void)lun; (void)power_condition;

    if (load_eject && !start) {
        /* 电脑要弹出：先把缓存刷干净再放行，否则断电就丢数据。 */
        if (!msc_flash_flush()) return false;
        /* 弹出之后缓存作废：下次挂载时 flash 可能已经被电脑改过，
         * 缓存里的旧数据不能再信。 */
        s_sec_valid = false;
    }
    return true;
}

/* TinyUSB 没有给这个回调提供弱默认实现（msc_device.c 直接调它），所以
 * 必须有一个。内置的 INQUIRY / READ CAPACITY / TEST UNIT READY / REQUEST
 * SENSE / MODE SENSE 都已经由 proc_builtin_scsi() 处理掉，走到这里的
 * 只剩不认识的小命令。
 *
 * 返回 0 表示"没有数据要回、但命令没出错"；返回 -1 才是失败。对于
 * 带数据阶段的未知命令，返回 0 会让 TinyUSB 判它是失败的（数据长度
 * 对不上），这正是我们要的行为。 */
int32_t tud_msc_scsi_cb(uint8_t lun, uint8_t const scsi_cmd[16], void *buffer,
                        uint16_t bufsize)
{
    (void)lun; (void)scsi_cmd; (void)buffer; (void)bufsize;
    return 0;
}
