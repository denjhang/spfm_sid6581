/*
 * blob_loader.c - 数据源抽象 + 格式注册表。
 *
 * 设计来源写在 blob_loader.h 里（Zephyr LLEXT 的 loader vtable + NuttX
 * binfmt 的 -ENOEXEC 分发）。这里只补三件实现上的事。
 *
 * ## 1. 魔数匹配和 handler 自判的分工
 *
 * 注册时给了 magic 的，先按魔数筛；没给 magic 的（magic_len == 0）直接
 * 交给 handler。这样"ELF"这种魔数明确的可以快速跳过，而将来"PIO blob 需要
 * 看 version 字段才能确定"这种就自己判。
 *
 * ## 2. -ENOEXEC 不能被吞掉
 *
 * binfmt_loadmodule.c 里有个 `first` 变量专门保住第一个非 -ENOEXEC 的错误：
 *
 *     int first = -ENOEXEC;
 *     ...
 *     if (first == -ENOEXEC && ret != -ENOEXEC) first = ret;
 *     ...
 *     return first;
 *
 * 不这么做的话，handler A 报"文件读失败"，handler B 说"不是我的格式"，
 * 最终错误就变成"格式不认识"——真正的原因被最后一个 handler 掩盖了。
 *
 * ## 3. unload 跟着装载它的 handler 走
 *
 * `blob_load()` 通过 *used 把认领的 handler 回填给调用方，卸载时用它。
 * 不查全局表，因为同一个文件可能被 A 装上却要用 B 的方法卸（NuttX 的注释
 * 举的例子是脚本格式加载解释器）。
 */
#include "blob_loader.h"

#include <string.h>
#include "littlefs/lfs.h"

/* ---- 注册表 ---------------------------------------------------------- */

static blob_fmt_t *s_fmts;

void blob_fmt_register(blob_fmt_t *f)
{
    if (!f) return;
    f->next  = s_fmts;
    s_fmts   = f;
}

blob_fmt_t *blob_fmt_match(const uint8_t *hdr, uint32_t hdr_len)
{
    for (blob_fmt_t *f = s_fmts; f; f = f->next) {
        if (f->magic_len == 0) return f;          /* 自判型，直接给它 */
        if (hdr_len < f->magic_len) continue;
        if (memcmp(hdr, f->magic, f->magic_len) == 0) return f;
    }
    return NULL;
}

/* ---- 读位置的统一入口 ------------------------------------------------ */

int blob_read_at(blob_loader_t *l, uint32_t pos, void *out, uint32_t len)
{
    if (!l) return BLOB_EIO;

    /* 有 peek 就零拷贝：直接 memcpy 出指针指向的内容。
     * 不用"返回指针让调用方直接用"，是因为 peek 的生命周期只在
     * storage == PERSISTENT 时才有保证，TEMPORARY 下立刻失效。 */
    const void *p = blob_peek(l, pos, len);
    if (p) {
        memcpy(out, p, len);
        return BLOB_OK;
    }

    if (blob_seek(l, pos) != BLOB_OK) return BLOB_EIO;
    return blob_read(l, out, len);
}

/* ---- littlefs 实现 --------------------------------------------------- *
 *
 * littlefs 没有内存映射，所以 peek 留空 —— 装载器会自动退回 seek+read。
 * 这不是缺陷：区块设备上面本来就没有"第 N 字节的指针"这种东西。 */

static int lfs_prepare(blob_loader_t *l)
{
    blob_lfs_ctx_t *c = l->ctx;
    if (!c || !c->fs || !c->file) return BLOB_EIO;

    lfs_soff_t sz = lfs_file_size((lfs_t *)c->fs, (lfs_file_t *)c->file);
    if (sz < 0) return BLOB_EIO;

    l->size    = (uint32_t)sz;
    l->storage = BLOB_STORAGE_TEMPORARY;   /* 文件句柄关掉就没了 */
    return BLOB_OK;
}

static int lfs_read_impl(blob_loader_t *l, void *out, uint32_t len)
{
    blob_lfs_ctx_t *c = l->ctx;
    if (!c || !c->fs || !c->file) return BLOB_EIO;

    lfs_ssize_t n = lfs_file_read((lfs_t *)c->fs, (lfs_file_t *)c->file,
                                  out, len);
    return (n == (lfs_ssize_t)len) ? BLOB_OK : BLOB_EIO;
}

static int lfs_seek_impl(blob_loader_t *l, uint32_t pos)
{
    blob_lfs_ctx_t *c = l->ctx;
    if (!c || !c->fs || !c->file) return BLOB_EIO;

    /* lfs_file_seek 的返回值不能只判 < 0：它成功时返回**新的绝对位置**，
     * 而 lfs_v1 里位置 0 是合法结果。只判符号是对的（<0 才是错误），
     * 但这里用 lfs_file_seek 而不是 lfs_file_seek_to，因为后者不存在。 */
    return (lfs_file_seek((lfs_t *)c->fs, (lfs_file_t *)c->file,
                          (lfs_soff_t)pos, LFS_SEEK_SET) < 0)
           ? BLOB_EIO : BLOB_OK;
}

static void lfs_finalize(blob_loader_t *l)
{
    blob_lfs_ctx_t *c = l->ctx;
    if (!c) return;
    if (c->fs && c->file)
        lfs_file_close((lfs_t *)c->fs, (lfs_file_t *)c->file);
}

int blob_lfs_open(blob_lfs_t *b, void *fs, void *file)
{
    if (!b || !fs || !file) return BLOB_EINVAL;

    memset(&b->l, 0, sizeof b->l);
    b->ctx.fs   = fs;
    b->ctx.file = file;

    b->l.prepare  = lfs_prepare;
    b->l.read     = lfs_read_impl;
    b->l.seek     = lfs_seek_impl;
    b->l.peek     = NULL;          /* 块设备没有内存映射 */
    b->l.finalize = lfs_finalize;
    b->l.size     = 0;             /* prepare 里填 */
    b->l.storage  = BLOB_STORAGE_TEMPORARY;
    b->l.ctx      = &b->ctx;
    return BLOB_OK;
}

/* ---- blob_load ------------------------------------------------------- */

int blob_load(blob_loader_t *l, const char *name, void *out, blob_fmt_t **used)
{
    if (!l || !out) return BLOB_EINVAL;
    if (used) *used = NULL;

    int rc = blob_prepare(l);
    if (rc != BLOB_OK) return rc;

    /* 读文件头给魔数匹配用。不用 len 是因为各格式头长不同，取够
     * 最长魔数的长度即可（目前最长 4 字节）。 */
    uint8_t hdr[8];
    uint32_t want = sizeof hdr;
    if (l->size && l->size < want) want = l->size;
    rc = blob_read_at(l, 0, hdr, want);
    if (rc != BLOB_OK) return rc;

    int first = BLOB_ENOEXEC;   /* 第一个"真错误"，见文件头注释 §2 */

    for (blob_fmt_t *f = s_fmts; f; f = f->next) {
        /* 有魔数且不匹配就直接跳过，不必惊动 handler。 */
        if (f->magic_len) {
            if (f->magic_len > want) continue;
            if (memcmp(hdr, f->magic, f->magic_len) != 0) continue;
        }

        rc = f->load(l, name, out);
        if (rc == BLOB_OK) {
            if (used) *used = f;
            return BLOB_OK;
        }
        if (first == BLOB_ENOEXEC && rc != BLOB_ENOEXEC) first = rc;
    }

    return first;
}
