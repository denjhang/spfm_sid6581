/* rp23xx_blackbox.h - 崩溃黑匣子
 *
 * 两层，不是一个分区：
 *
 *   POWMAN_SCRATCH0..7   32 字节硬件寄存器，跨复位保留。运行期滚动写，
 *                        零磨损，复位后还在 —— "最后一句话"。
 *   /mnt/xipfs/BBOX      现有卷里的一个普通文件，完整历史。**不新建分区、
 *                        不新建挂载点**，存储仍然统一由 xipfs 管。
 *
 * 细节和"会不会占满 flash"的账，见 rp23xx_blackbox.c 的文件头。
 */
#ifndef RPFM_NUTTX_BLACKBOX_H
#define RPFM_NUTTX_BLACKBOX_H

#include <stdint.h>

/* 开机第一件事，**必须排在 usbguard 写 SCRATCH 之前**。
 * 它把上一次运行的现场从 SCRATCH 读出来存进私有变量，然后占住寄存器。 */

void rp23xx_blackbox_boot(void);

/* xipfs 挂好之后调用。只在"上一次没干净关机"时写一行。 */

void rp23xx_blackbox_after_mount(void);

/* 正常关机前调用（board_reset 里），下一次启动就不会记这一条。 */

void rp23xx_blackbox_mark_clean(void);

/* 心跳，都是单条 store。 */

void rp23xx_blackbox_ug_beat(uint32_t hb, uint32_t flags);
void rp23xx_blackbox_core1_beat(uint32_t ticks, uint32_t parks);
void rp23xx_blackbox_core1_fault(uint32_t pc);

uint32_t rp23xx_blackbox_boot_no(void);

#endif /* RPFM_NUTTX_BLACKBOX_H */
