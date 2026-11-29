/*
 * flash_layout.h - 16 MB QSPI flash 的分区，唯一一处定义。
 *
 * 实测芯片：Boya BY25Q128AS，JEDEC 68 40 18，16 MB 全址可用
 * （见 docs/平台化_Flash卷与热加载.md §10）。
 *
 *     0x000000  +512 KB   主固件
 *     0x080000  +15.5 MB  littlefs —— 唯一持久存储
 *
 * 没有第三段，也没有 MSC 窗口。原因（2026-11-29 决定）：
 *
 *   - Windows 认不出 littlefs。要让它"看见"，只能在 SRAM 里维护一份假
 *     FAT，既费 RAM 又只能放一小部分内容，而收益只有"能拖拽"。
 *   - 走 HID 传文件实测不吃亏：6846 帧/s × 52 B ≈ 356 KB/s 理论，
 *     带流控轮询 178 KB/s，和有擦除代价的 MSC 走 flash（235 KB/s）
 *     持平或更快，而且 littlefs 自己合并写，不产生 FAT 表那种磨损热点。
 *   - 少一套 MSC 回调、少一套 SRAM 双缓冲、少一套导入器。
 *
 * 以后上 TF 卡，那才是"正经大容量存储设备"，可以放心挂 MSC 给 Windows：
 * TF 卡自带磨损均衡控制器，而且 FAT 是它的母语。
 */
#ifndef FLASH_LAYOUT_H
#define FLASH_LAYOUT_H

#define FLASH_TOTAL_BYTES   (16u * 1024u * 1024u)

/* 主固件。现在 38 KB，留 13 倍余量。 */
#define FW_OFFSET           0x000000u
#define FW_SIZE             (512u * 1024u)

/* littlefs：15.5 MB，3968 个 4 KB 块。 */
#define LFS_OFFSET          0x080000u
#define LFS_SIZE            (FLASH_TOTAL_BYTES - LFS_OFFSET)

#endif /* FLASH_LAYOUT_H */
