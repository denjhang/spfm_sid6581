/* host_meta.h - 子曲名 / 子曲时长（HVSC STIL.txt + Songlengths.md5，内置）
 *
 * 两个数据库在构建时被 objcopy 成目标文件链进 exe，不在运行时读磁盘。
 * 见 host_meta.cpp 开头。
 */
#ifndef HOST_META_H
#define HOST_META_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define META_NAME_MAX  64   /* 与 MSHM_SUB_NAME 一致。HVSC 里 19481 条子曲名
                             * 有 13701 条超过 23 字符，最长 81 —— 压在 24
                             * 就会把大多数名字拦腰截断，"滚动"也就无从谈起 */

typedef struct
{
    char     name[META_NAME_MAX];   /* 空串 = 没名字 */
    uint16_t len_s;                 /* 整秒，显示用；0 = 时长未知 */
    uint32_t len_ms;                /* 毫秒，判定何时切曲用 */
} host_meta_sub_t;

/* md5 是 SidTune::createMD5New() 的结果（32 个十六进制字符）。
 * 返回填了几条（0 = 数据库里没有这首）。 */
int host_meta_query(const char *md5, host_meta_sub_t *out, int max);

/* 两个数据库是否都编进来了（0 = 构建时 refs/ 不在）。 */
int host_meta_available(void);

#ifdef __cplusplus
}
#endif

#endif /* HOST_META_H */
