/* host_chips.h - 只读文件头，数出一首曲子用了几块 SID、各在哪、各是什么型号
 *
 * ## 为什么需要它
 *
 * 两个音频核心（libsidplayfp / WebSid）都能自己报告"用了几块芯片"，但
 * **报告不出来"每块在哪"**：
 *
 *   libsidplayfp  SidTuneInfo::sidChipBase(i)  有，但拿不到 WebSid 那份
 *   WebSid        SID::getNumberUsedChips()    只有个数，基址是 static
 *
 * 界面要按芯片分组显示寄存器（钢琴要画第 2..10 块的音高），就必须知道
 * 基址。而基址完全由文件头决定，读一遍头就有了 —— 不需要问任何一个引擎。
 *
 * ## 支持的版本
 *
 *   1/2   单芯片 $D400
 *   3     第二块在 +122（$D000|byte<<4）
 *   4     第三块在 +123
 *   5     官方多芯片：0x7A=(config<<4)|count、0x7B=startByte，
 *         地址由 PSID.cpp:generateSidAddresses() 的 steps[7][2] 生成
 *   0x4E  WebSid 的 "format+"：0x7A 起一串 word，0 终止
 *
 * 这是一份**只读**解析，不修改任何数据。v4E→v5 的改写仍在 host_v4e.c。
 */
#ifndef HOST_CHIPS_H
#define HOST_CHIPS_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HOST_CHIPS_MAX 16

typedef struct
{
    int      count;                       /* 实际块数，1..HOST_CHIPS_MAX */
    uint16_t base[HOST_CHIPS_MAX];        /* 每块的基址（$D400 / $D420 …） */
    int8_t   model[HOST_CHIPS_MAX];       /* 0=6581 1=8580 -1=文件头没写 */
    int      version;                     /* 版本字节（0x4E 表示 v4E） */
    int      is_rsid;                     /* 1 = RSID */
    int      is_v4e;                      /* 1 = 需要内存转换才能喂 libsidplayfp */
    int      is_v5;                       /* 1 = 官方多芯片格式 */
} host_chips_t;

/* 成功返回 0 并填满 *out；不是 PSID/RSID 或太短返回 -1。 */
int host_chips_parse(const uint8_t *data, size_t len, host_chips_t *out);

/* 便捷版：直接给路径。 */
int host_chips_parse_file(const char *path, host_chips_t *out);

#ifdef __cplusplus
}
#endif

#endif /* HOST_CHIPS_H */
