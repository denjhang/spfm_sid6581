/*
 * msc_flash.h - 把 flash 尾部那段空白变成一个 USB 大容量存储卷。
 *
 * 分区只有两段，没有第三段：
 *   0x000000  +512 KB   主固件（现在 32 KB）
 *   0x080000  +15.5 MB  一个 FAT16 卷，电脑通过 MSC 读写
 *
 * 实测芯片是 Boya BY25Q128AS，16 MB，全址可用（见
 * docs/平台化_Flash卷与热加载.md §10）。
 *
 * 设备自己**不写这个卷**。读写都只在电脑挂载期间发生，设备这边只在
 * 卷弹出后（tud_msc_start_stop_cb 的 load_eject）才允许自己读。这条规则
 * 是避免两个写者同时动同一块 flash 的唯一办法。
 */
#ifndef MSC_FLASH_H
#define MSC_FLASH_H

#include <stdint.h>
#include <stdbool.h>

#define MSC_FS_OFFSET   (512u * 1024u)                        /* 0x080000 */
#define MSC_FS_SIZE     (16u * 1024u * 1024u - MSC_FS_OFFSET) /* 15.5 MB   */
#define MSC_BLOCK_SIZE  512u
#define MSC_BLOCK_COUNT (MSC_FS_SIZE / MSC_BLOCK_SIZE)         /* 31744     */

/* 把还没落盘的 4 KB 扇区写下去。tud_msc_start_stop_cb 收到弹出请求时调；
 * 正常路径由 msc_flash_service() 按时间合并。返回 false 表示擦写失败。 */
bool msc_flash_flush(void);

/* 主循环每转一圈调一次。攒够 FLUSH_DELAY_US 就落盘，把电脑连续发来的
 * 多条 WRITE10 合并成一次扇区擦写。 */
bool msc_flash_service(void);

/* 有没有攒着没写的扇区。主循环用它决定要不要调 flush。 */
bool msc_flash_dirty(void);

/* 上一次 flash 操作的耗时（微秒），给上位机看 XIP 停摆的代价。 */
uint32_t msc_flash_last_op_us(void);

#endif /* MSC_FLASH_H */
