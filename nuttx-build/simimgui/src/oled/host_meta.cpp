/* host_meta.cpp - 子曲名 / 子曲时长，数据库**内置在 exe 里**
 *
 * ## 为什么内置
 *
 * 之前是从磁盘读 HVSC 的 DOCUMENTS/STIL.txt 和 Songlengths.md5。用相对
 * 路径找不到（cwd 不是仓库根），改成从 exe 目录往上找也一样脆弱：换个
 * 机器、挪个目录、只拷 exe 出去，名字就全没了。用户的原话是
 * "这种数据库应该直接编进模拟器里面去，不论如何，这个东西要内置"。
 *
 * 所以构建时把两个文本文件用 objcopy 变成目标文件，链接进 exe：
 *
 *     _binary_stil_txt_start / _end
 *     _binary_songlen_md5_start / _end
 *
 * 运行时只解析内存里的缓冲区，不碰文件系统。代价是 exe 大约多 8.7 MB。
 *
 * ## 数据从哪来
 *
 * .sid 文件头里只有总标题，没有子曲名。子曲名在 HVSC 的 STIL.txt，
 * 子曲时长在 Songlengths.md5，纯文本，格式见 STIL.faq / Songlengths.faq。
 *
 * ## 怎么把曲子对应到条目
 *
 * STIL 按相对路径索引，用户的曲库不在 HVSC 目录树里，路径对不上。
 * 所以走 MD5：
 *
 *   1. SidTune::createMD5New() 算哈希（新版算法，HVSC#68 起）
 *   2. Songlengths.md5 每行是 "<md5>=<时长> <时长> ..."，它上一条
 *      "; /路径" 注释就是这首曲子的 HVSC 相对路径
 *   3. 拿这个相对路径去 STIL.txt 里找 (#N) 块的 NAME:
 *
 * 内容被改过的曲子查不到 —— 那时只拿文件头的子曲数建列表、名字留空。
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "host_meta.h"

/* 构建时由 objcopy 生成，只有 CMake 找到 refs/hvsc/DOCUMENTS 时才有。
 *
 * **不能用 `__attribute__((weak))` 兜底。** MinGW/PE 上一个"长度未知的
 * 弱数组"生成的是 `.rdata$.refptr.xxx` 重定位，符号不存在时 ld 照样报
 * `undefined reference` —— 弱属性对数组无效。所以改成编译期开关：没有
 * 那两段 blob 时整段代码不参与编译。 */
#ifdef HAVE_META_BLOBS
extern "C" const unsigned char _binary_stil_txt_start[];
extern "C" const unsigned char _binary_stil_txt_end[];
extern "C" const unsigned char _binary_songlen_md5_start[];
extern "C" const unsigned char _binary_songlen_md5_end[];
#endif

#define META_MAX_SUB   16
#define LINE_MAX       1024

namespace {

struct Blob
{
    const char *p;
    size_t      n;
};

Blob stil_blob()
{
    Blob b;

#ifdef HAVE_META_BLOBS
    b.p = (const char *)_binary_stil_txt_start;
    b.n = (size_t)(_binary_stil_txt_end - _binary_stil_txt_start);

    if (b.p == NULL || b.n < 32) { b.p = ""; b.n = 0; }
#else
    b.p = "";
    b.n = 0;
#endif
    return b;
}

Blob songlen_blob()
{
    Blob b;

#ifdef HAVE_META_BLOBS
    b.p = (const char *)_binary_songlen_md5_start;
    b.n = (size_t)(_binary_songlen_md5_end
                   - _binary_songlen_md5_start);

    if (b.p == NULL || b.n < 32) { b.p = ""; b.n = 0; }
#else
    b.p = "";
    b.n = 0;
#endif
    return b;
}

/* 从 p 取一行到 buf，返回下一行起点。只读源数据，不改它。 */
const char *next_line(const char *p, const char *end, char *buf, size_t cap)
{
    const char *q = p;
    size_t      n = 0;

    while (q < end && *q != '\n') {
        if (n + 1 < cap) buf[n++] = *q;
        q++;
    }
    buf[n] = '\0';

    if (n > 0 && buf[n - 1] == '\r') buf[n - 1] = '\0';

    if (q < end) q++;
    return q;
}

char *trim(char *s)
{
    char *e;

    while (*s == ' ' || *s == '\t')
        s++;

    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t'))
        *--e = '\0';

    return s;
}

/* "3:27.017" / "0:04.498" / "2:46" -> 毫秒；失败 -1。
 *
 * 必须保留毫秒：截成整秒会让 4.498 秒的曲子在第 4.000 秒就判"放完了"。
 * 小数位解释照 libsidplayfp SidDatabase.cpp:parseTime()：
 * 1 位 x100、2 位 x10、3 位原值。 */
long parse_mmss_ms(const char *s)
{
    int  m = 0;
    int  sec = 0;
    int  n = 0;
    long ms = 0;

    if (sscanf(s, "%d:%d%n", &m, &sec, &n) < 2)
        return -1;

    if (s[n] == '.') {
        char frac[4] = { 0 };
        int  i;

        for (i = 0; i < 3 && s[n + 1 + i] >= '0' && s[n + 1 + i] <= '9'; i++)
            frac[i] = s[n + 1 + i];

        if      (i == 1) ms = (long)(frac[0] - '0') * 100;
        else if (i == 2) ms = (long)(frac[0] - '0') * 100
                              + (long)(frac[1] - '0') * 10;
        else if (i == 3) ms = (long)(frac[0] - '0') * 100
                              + (long)(frac[1] - '0') * 10
                              + (long)(frac[2] - '0');
    }

    return (long)m * 60000L + (long)sec * 1000L + ms;
}

/* Songlengths.md5：
 *
 *   [Database]
 *   ; /DEMOS/0-9/10_Orbyte.sid
 *   5f08a730b280e54fd1e75a7046b93fdc=1:17
 */
int songlengths_lookup(const char *md5, char *rel_out, size_t rel_cap,
                       uint32_t *lens_ms, int max)
{
    Blob        b = songlen_blob();
    const char *p = b.p;
    const char *end = b.p + b.n;
    char        line[LINE_MAX];
    char        rel[512];
    int         found = 0;

    rel[0] = '\0';

    while (p < end) {
        p = next_line(p, end, line, sizeof line);

        if (line[0] == ';') {
            snprintf(rel, sizeof rel, "%s", trim(line + 1));
            continue;
        }

        if (strncmp(line, md5, 32) != 0 || line[32] != '=')
            continue;

        {
            char *q = line + 33;
            int   n = 0;

            while (*q && n < max) {
                long ms = parse_mmss_ms(q);

                if (ms < 0) break;
                lens_ms[n++] = (uint32_t)ms;

                while (*q && *q != ' ') q++;
                while (*q == ' ') q++;
            }

            if (n > 0) {
                snprintf(rel_out, rel_cap, "%s", rel);
                found = n;
            }
        }
        break;
    }

    return found;
}

/* STIL.txt：
 *
 *   /DEMOS/A-F/Bugle_Boy_BASIC.sid
 *   COMMENT: All subtunes start after 7 seconds.
 *   (#1)
 *     NAME: First Call
 *
 * 子曲名在 (#N) 块的 NAME: 行（少数条目写 TITLE:，两个都认）。 */
int stil_lookup(const char *rel, char names[][META_NAME_MAX], int max)
{
    Blob        b = stil_blob();
    const char *p = b.p;
    const char *end = b.p + b.n;
    char        line[LINE_MAX];
    int         in_section = 0;
    int         sub = -1;
    int         got = 0;

    if (rel[0] == '\0' || b.n == 0)
        return 0;

    while (p < end) {
        p = next_line(p, end, line, sizeof line);

        if (line[0] == '/') {
            if (in_section)
                break;

            if (strcmp(trim(line), rel) == 0)
                in_section = 1;
            continue;
        }

        if (!in_section)
            continue;

        if (line[0] == '(' && line[1] == '#') {
            sub = atoi(line + 2) - 1;
            if (sub < 0 || sub >= max) sub = -1;
            continue;
        }

        if (sub >= 0 && line[0] == ' ') {
            char *t = line;

            while (*t == ' ') t++;

            if (strncmp(t, "NAME:", 5) == 0 || strncmp(t, "TITLE:", 6) == 0) {
                char *v = trim(t + 5);

                if (*v && names[sub][0] == '\0') {
                    snprintf(names[sub], META_NAME_MAX, "%s", v);
                    got++;
                }
            }
        }
    }

    return got;
}

} /* namespace */

extern "C" int host_meta_query(const char *md5,
                               host_meta_sub_t *out, int max)
{
    char     names[META_MAX_SUB][META_NAME_MAX];
    uint32_t lens[META_MAX_SUB];
    char     rel[512];
    int      n, i, filled = 0;

    if (max > META_MAX_SUB) max = META_MAX_SUB;
    if (max <= 0) return 0;

    memset(names, 0, sizeof names);
    memset(lens, 0, sizeof lens);
    rel[0] = '\0';

    for (i = 0; i < max; i++) {
        out[i].name[0] = '\0';
        out[i].len_s   = 0;
        out[i].len_ms  = 0;
    }

    if (md5 == NULL || md5[0] == '\0')
        return 0;

    n = songlengths_lookup(md5, rel, sizeof rel, lens, max);
    if (n <= 0)
        return 0;

    stil_lookup(rel, names, n > max ? max : n);

    for (i = 0; i < n && i < max; i++) {
        snprintf(out[i].name, META_NAME_MAX, "%s", names[i]);
        out[i].len_ms = lens[i];
        out[i].len_s  = (uint16_t)(lens[i] / 1000);
        filled++;
    }

    return filled;
}

extern "C" int host_meta_available(void)
{
    return songlen_blob().n > 0 && stil_blob().n > 0;
}
