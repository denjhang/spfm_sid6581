/*
 * blob_loader.h - "从某处读一段二进制并装载"的抽象，加上按魔数分发的格式表。
 *
 * ## 为什么要有这一层
 *
 * 现在的 app_loader.c 直接从 littlefs 读：`read_at(fs, &f, off, ...)` 把
 * "文件系统"写死在装载器里。下一步 PIO blob 也要从 littlefs 读——
 * 同一个动作要写两遍，而且以后想从 HID 直传的 RAM 缓冲区装、或者直接从
 * XIP 窗口 peek（连拷贝都省了），就得再改一次装载器主流程。
 *
 * 这层抄的是 Zephyr LLEXT 的 `struct llext_loader`（refs/zephyr-llext/
 * include_llext/loader.h）：把"从哪读"抽成五个函数指针，装载器只认这五个。
 *
 *   prepare   打开数据源
 *   read      从当前位置读 len 字节
 *   seek      绝对定位
 *   peek      可选：直接给指针，不拷贝。没有就返回 NULL，装载器退回 read
 *   finalize  收尾（关文件、释放缓冲）
 *
 * ## 为什么 peek 是可选而不是必需
 *
 * littlefs 没有内存映射，拿不到"文件里第 N 字节的指针"，所以它必须返回
 * NULL。而"APP 放在 XIP 可执行的 flash 区"这种部署方式就能直接给指针，
 * 于是常量数据可以原地引用、不用拷一份进 SRAM（LLEXT_STORAGE_PERSISTENT）。
 * 装载器两侧都要能工作，所以 peek 只当优化用。
 *
 * ## 格式分发抄的是 NuttX 的 binfmt
 *
 * refs/nuttx-elf/binfmt/ 里那套的关键不是链表，是 **-ENOEXEC 这个约定**：
 * handler 说"不是我的格式"就换下一个试，而真正的错误（文件不存在、内存
 * 不够）必须原样报出去，不能被后面的 handler 吞掉。见 blob_load()。
 */
#ifndef RPFM_BLOB_LOADER_H
#define RPFM_BLOB_LOADER_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* ---- 错误码 --------------------------------------------------------- *
 * 全部是负数，和 littlefs 的正错误码（LFS_ERR_* = 正的类 errno）刻意区分开：
 * 把 LFS_ERR_IO(5) 和 BLOB_EIO 混起来打印会得到"成功"这种看不懂的话。 */
#define BLOB_OK        0
#define BLOB_ENOEXEC  (-1)   /* 不是我的格式 —— 换下一个 handler 试 */
#define BLOB_EIO      (-2)   /* 读源出错 */
#define BLOB_ENOENT   (-3)   /* 数据源不存在 */
#define BLOB_ERANGE   (-4)   /* 内容越界（段超出目标区、偏移超出文件） */
#define BLOB_EINVAL   (-5)   /* 头/字段不合法 */
#define BLOB_ETOOBIG  (-6)   /* 比目标区大 */

/* 数据源的生命周期语义。装载器据此决定能不能直接引用、还是必须拷贝。 */
typedef enum {
    BLOB_STORAGE_TEMPORARY = 0,  /* load 之后缓冲区就失效，必须自己拷 */
    BLOB_STORAGE_PERSISTENT = 1, /* 整个运行期都有效，常量可以原地引用 */
} blob_storage_t;

typedef struct blob_loader {
    int  (*prepare)(struct blob_loader *l);
    int  (*read)(struct blob_loader *l, void *out, uint32_t len);
    int  (*seek)(struct blob_loader *l, uint32_t pos);
    /* 可选。返回 NULL = 不支持，调用方改用 read。 */
    const void *(*peek)(struct blob_loader *l, uint32_t pos, uint32_t len);
    void (*finalize)(struct blob_loader *l);

    blob_storage_t storage;
    uint32_t size;   /* 总字节数，0 = 未知 */
    void *ctx;       /* 各实现私有 */
} blob_loader_t;

/* 五个转发；缺省实现把可选成员变成"不做/不支持"而不是崩。 */
static inline int blob_prepare(blob_loader_t *l)
{
    return (l && l->prepare) ? l->prepare(l) : BLOB_OK;
}

static inline int blob_read(blob_loader_t *l, void *out, uint32_t len)
{
    return (l && l->read) ? l->read(l, out, len) : BLOB_EIO;
}

static inline int blob_seek(blob_loader_t *l, uint32_t pos)
{
    return (l && l->seek) ? l->seek(l, pos) : BLOB_EIO;
}

static inline const void *blob_peek(blob_loader_t *l, uint32_t pos, uint32_t len)
{
    return (l && l->peek) ? l->peek(l, pos, len) : NULL;
}

static inline void blob_finalize(blob_loader_t *l)
{
    if (l && l->finalize) l->finalize(l);
}

/* "读 pos 起 len 字节到 out"：有 peek 就省一次拷贝，没有就 seek+read。 */
int blob_read_at(blob_loader_t *l, uint32_t pos, void *out, uint32_t len);

/* ---- littlefs 实现 -------------------------------------------------- *
 *
 * 在 blob_loader.c 里，因为目前所有 blob（APP 的 ELF、将来的 PIO 程序）
 * 都来自 littlefs。真出现第二种数据源时把这段拆出去就行。
 *
 * fs / file 用 void* 而不是真实类型，是为了让这个头不依赖 lfs.h：装载器的
 * 使用者（app_loader.c、将来的 pio_loader.c）不该被拖进文件系统。
 *
 * 用法（ctx 必须是 loader 的一部分，不能是独立的栈变量 —— 见 blob_lfs_t）：
 *
 *     blob_lfs_t src;
 *     if (blob_lfs_open(&src, rpfm_fs(), &file) != BLOB_OK) ...
 *     blob_load(&src.l, name, &out, &fmt);
 */
typedef struct {
    void *fs;
    void *file;
} blob_lfs_ctx_t;

typedef struct {
    blob_loader_t   l;
    blob_lfs_ctx_t  ctx;   /* l.ctx 指向这里，所以两者不能分开 */
} blob_lfs_t;

int blob_lfs_open(blob_lfs_t *b, void *fs, void *file);

/* ---- 格式注册表（NuttX binfmt 的做法） ------------------------------- */

typedef struct blob_fmt {
    const char *name;         /* 只为日志/调试 */
    const uint8_t *magic;     /* 文件头魔数 */
    uint8_t  magic_len;       /* 0 = 不看魔数（handler 自己判断） */

    /* 试装。三种返回值：
     *   BLOB_OK       认领了，结果写进 *out
     *   BLOB_ENOEXEC  不是我的格式，换下一个
     *   其它负数       真错误，原样上报（不让后面的 handler 掩盖）
     */
    int  (*load)(blob_loader_t *l, const char *name, void *out);

    /* 卸载。装载时记下来（见 blob_load 的 *used 出参），不查全局表——
     * 同一个文件可能被 A 装上却要用 B 的方法卸。这是 NuttX
     * binfmt_loadmodule.c 里 `bin->unload = binfmt->unload` 的原因。 */
    void (*unload)(void *out);

    struct blob_fmt *next;
} blob_fmt_t;

void blob_fmt_register(blob_fmt_t *f);

/* 按魔数找 handler。找不到返回 NULL。 */
blob_fmt_t *blob_fmt_match(const uint8_t *hdr, uint32_t hdr_len);

/* 装载：prepare → 匹配 → load → finalize。
 * used 非 NULL 时回填实际认领的 handler，卸载时要用它。 */
int blob_load(blob_loader_t *l, const char *name, void *out, blob_fmt_t **used);

#endif /* RPFM_BLOB_LOADER_H */
