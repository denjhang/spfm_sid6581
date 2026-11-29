/*
 * rpfm_fs.h - 设备侧文件系统（littlefs on QSPI flash）。
 *
 * 命名：**不用 sid 前缀。** 这个项目的终点不是只播放 SID——它会加载 APP、
 * 管屏幕、管 SD 卡、管多个芯片。文件系统这一层跟 SID 一点关系都没有，
 * 所以叫 rpfm_fs，和固件名并列而不是从属。
 *
 * 架构决定：**Windows 看不见这块 flash。** 没有 MSC，没有盘符，没有
 * "此磁盘需要格式化"。所有文件操作走 HID 命令，配一个上位机
 * build/rpfm_fs.exe。原因：
 *
 *   - Windows 认不出 littlefs。要让它"看见"，只能在 SRAM 里维护一份假
 *     FAT，既费 RAM 又只能放一小部分内容，而收益只有"能拖拽"。
 *   - 走 HID 实测不吃亏：6846 帧/s × 52 B ≈ 356 KB/s 理论，
 *     带流控轮询 178 KB/s，和有擦除代价的 MSC 走 flash（235 KB/s）
 *     持平或更快，而且 littlefs 自己合并写，不产生 FAT 表那种磨损热点。
 *   - 少一套 MSC 回调、少一套 SRAM 双缓冲、少一套导入器。
 *
 * 以后上 TF 卡，那才是"正经大容量存储设备"，可以放心挂 MSC 给 Windows：
 * TF 卡自带磨损均衡控制器，而且 FAT 是它的母语。
 */
#ifndef RPFM_FS_H
#define RPFM_FS_H

#include <stdint.h>
#include <stdbool.h>
#include "littlefs/lfs.h"

/* 挂载。卷不存在或损坏时自动格式化（只影响 flash 尾部，不碰固件）。
 * 返回 0 成功。 */
int  rpfm_fs_init(void);

lfs_t *rpfm_fs(void);

/* 卷统计：总块数、已用块数。给上位机显示。 */
void rpfm_fs_stat(uint32_t *total_blocks, uint32_t *used_blocks);

/* 分区常量（见 flash_layout.h） */
#define RPFM_FS_BLOCK_SIZE   4096u
#define RPFM_FS_BLOCK_COUNT  (LFS_SIZE / RPFM_FS_BLOCK_SIZE)   /* 3968 */

#endif /* RPFM_FS_H */
