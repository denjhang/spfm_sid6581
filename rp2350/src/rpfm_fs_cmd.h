/*
 * rpfm_fs_cmd.h - FS 命令的固件侧实现（littlefs over HID）。
 *
 * 单独一个文件，不塞进 main.c：main.c 已经 990 行，而这一块是自包含的
 * 状态机（当前打开的文件 + 一个目录遍历游标），跟播放逻辑没有任何交集。
 *
 * 关键设计：**没有句柄表。** 一次只允许打开一个文件，下一次 OPEN 会隐式
 * 关闭上一个。传输本来就是串行的，句柄表只会带来状态机 bug。
 */
#ifndef RPFM_FS_CMD_H
#define RPFM_FS_CMD_H

#include <stdint.h>

/* 在 HID 下行帧里被调用。payload 已经通过 CRC 校验，len 是有效字节数。 */
void rpfm_fs_handle(uint8_t cmd, const uint8_t *payload, uint8_t len);

/* 把一段结果填进待发回复槽。value -> 字节 12..15，aux -> 16..19，
 * data -> 20 起。给 APP 加载器复用同一套上行解析用。 */
void rpfm_fs_put_slot(uint32_t value, uint32_t aux, const void *data, uint32_t n);

/* 上行帧的 FS 部分由 get_report 调用填充。返回从 buffer+8 起写入的字节数
 * （不含标准 8 字节头），0 表示没有 FS 内容要回。 */
uint32_t rpfm_fs_fill_reply(uint8_t *buffer);

#endif /* RPFM_FS_CMD_H */
