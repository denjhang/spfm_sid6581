/* host_meta.h - 子曲名 / 子曲时长（HVSC STIL.txt + Songlengths.md5）
 *
 * 两个数据库都是 HVSC 的纯文本文件，路径见 host_meta.cpp 开头。
 * 查不到就返回 0 —— 页面不画列表，不猜。
 */
#ifndef HOST_META_H
#define HOST_META_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define META_NAME_MAX  24

typedef struct
{
    char     name[META_NAME_MAX];   /* 空串 = 没名字 */
    uint16_t len_s;                 /* 0 = 时长未知 */
} host_meta_sub_t;

/* md5 是 SidTune::createMD5() 的结果（32 个十六进制字符）。
 * 返回填了几条（0 = 数据库里没有这首）。 */
int host_meta_query(const char *sid_path, const char *md5,
                    const char *stil_path, const char *songlengths_path,
                    host_meta_sub_t *out, int max);

#ifdef __cplusplus
}
#endif

#endif /* HOST_META_H */
