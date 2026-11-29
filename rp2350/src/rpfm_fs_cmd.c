/*
 * rpfm_fs_cmd.c - FS 命令的固件侧实现。
 *
 * 每次下发命令都填 s_reply，下一次 get_report 把它读出去。所以一条命令
 * 配一次上行读，跟现有的 CMD_SID_* 一模一样，上位机不需要学新协议。
 *
 * 三条必须守住的约束：
 *
 * 1. **一次只开一个文件。** OPEN 会隐式关闭上一个（正常写完才允许，
 *    写失败则 abort）。没有句柄表，没有泄漏路径。
 *
 * 2. **写没有缓存，直接进 littlefs。** littlefs 自己有 prog cache，
 *    再套一层只会把"写完"的时刻推后，让上位机无法判断何时安全。
 *
 * 3. **目录遍历用游标，不用一次性全读。** 一个目录可能有几百个条目，
 *    一帧只放得下一个名字，所以 LIST 带一个索引，每次从 0 开始重新
 *    遍历到第 idx 个。这看起来浪费，但目录条目的读取是纯 XIP memcpy，
 *    几百次也只花微秒级，而它换掉了"把整个目录缓存进 RAM"这套状态。
 */
#include "rpfm_fs_cmd.h"
#include "rpfm_fs.h"
#include "protocol.h"

#include <string.h>
#include "hardware/flash.h"

#define PATH_MAX_LEN  96

/* 当前打开的文件 */
static lfs_file_t s_file;
static bool       s_file_open;
static uint32_t   s_file_xfer;     /* 本次打开后读/写的字节数 */

/* 回复缓冲：由 get_report 拷走 */
static uint8_t  s_reply[RPFM_FRAME_SIZE - 8];
static uint32_t s_reply_len;       /* 写入 s_reply 的字节数，0 = 无内容 */

/* ---------------------------------------------------------------- */

static void reply_reset(uint8_t status, uint32_t value, uint32_t aux)
{
    memset(s_reply, 0, sizeof s_reply);
    s_reply[0] = FS_REPLY_MAGIC0;      /* 对应帧字节 8 */
    s_reply[1] = FS_REPLY_MAGIC1;
    s_reply[2] = 1;                    /* version */
    s_reply[3] = status;
    s_reply[4]  = (uint8_t)(value & 0xFF);
    s_reply[5]  = (uint8_t)((value >> 8) & 0xFF);
    s_reply[6]  = (uint8_t)((value >> 16) & 0xFF);
    s_reply[7]  = (uint8_t)((value >> 24) & 0xFF);
    s_reply[8]  = (uint8_t)(aux & 0xFF);
    s_reply[9]  = (uint8_t)((aux >> 8) & 0xFF);
    s_reply[10] = (uint8_t)((aux >> 16) & 0xFF);
    s_reply[11] = (uint8_t)((aux >> 24) & 0xFF);
    s_reply_len = FS_REPLY_HDR - 8;    /* 头已写满，暂时没有 payload */
}

static void reply_put(const void *p, uint32_t n)
{
    uint32_t room = sizeof s_reply - (FS_REPLY_HDR - 8);
    if (n > room) n = room;
    memcpy(s_reply + (FS_REPLY_HDR - 8), p, n);
    s_reply_len = (FS_REPLY_HDR - 8) + n;
}

/* 关闭当前文件。clean=false 时尽量不提交（littlefs 没有真正的中止，
 * 所以这里只是关掉并让上层知道数据已落盘）。 */
static void close_current(void)
{
    if (!s_file_open) return;
    lfs_file_close(rpfm_fs(), &s_file);
    s_file_open = false;
}

static void path_from(const uint8_t *payload, uint8_t len, char *out)
{
    uint8_t n = len;
    if (n >= PATH_MAX_LEN) n = PATH_MAX_LEN - 1;
    memcpy(out, payload, n);
    out[n] = 0;
}

/* ---------------------------------------------------------------- */

/* FS 回复的 12 字节数据槽，供 app_loader 填写 */
void rpfm_fs_put_slot(uint32_t value, uint32_t aux, const void *data, uint32_t n)
{
    reply_reset(0, value, aux);
    if (n) reply_put(data, n);
}

void rpfm_fs_handle(uint8_t cmd, const uint8_t *payload, uint8_t len)
{
    lfs_t *fs = rpfm_fs();

    /* 每条命令必须先给出一个确定的回复：上位机每条命令都读一次上行，
     * 拿到陈旧数据比拿到错误码糟糕得多。 */
    reply_reset(0, 0, 0);

    switch (cmd) {
    case CMD_FS_LIST: {
        if (!fs) { reply_reset(LFS_ERR_IO, 0, 0); break; }
        if (len < 2) { reply_reset(LFS_ERR_INVAL, 0, 0); break; }

        uint32_t want = (uint32_t)payload[0] | ((uint32_t)payload[1] << 8);

        /* 路径从 payload[2] 开始；为空表示根目录 */
        char path[PATH_MAX_LEN];
        if (len > 2) path_from(payload + 2, (uint8_t)(len - 2), path);
        else strcpy(path, "/");

        lfs_dir_t d;
        int err = lfs_dir_open(fs, &d, path);
        if (err) { reply_reset((uint8_t)(-err), 0, 0); break; }

        struct lfs_info info;
        uint32_t idx = 0, total = 0;
        bool found = false;

        /* 单趟遍历：第 want 个抓名字，同时数总数。 */
        while (lfs_dir_read(fs, &d, &info) > 0) {
            if (!strcmp(info.name, ".") || !strcmp(info.name, "..")) continue;
            if (idx == want) {
                found = true;
                break;
            }
            idx++;
        }
        if (found) {
            /* 继续数完剩下的，同时记下这一条的信息（必须拷贝，
             * 因为后面的 lfs_dir_read 会覆盖 info） */
            struct lfs_info hit = info;
            uint32_t n = idx + 1;
            while (lfs_dir_read(fs, &d, &info) > 0) {
                if (!strcmp(info.name, ".") || !strcmp(info.name, "..")) continue;
                n++;
            }
            lfs_dir_close(fs, &d);

            /* aux = (总数 << 8) | 标志位。标志位不能放在 s_reply[12]，
             * 那里已经是 name 的起点。 */
            uint32_t flags = (hit.type == LFS_TYPE_DIR) ? FS_FLAG_DIR : 0;
            reply_reset(0, hit.size, (n << 8) | flags);
            reply_put(hit.name, (uint32_t)strlen(hit.name) + 1);
        } else {
            lfs_dir_close(fs, &d);
            /* 越界就是"列完了"，不是错误。bit1 = 没有更多。 */
            reply_reset(0, 0, (idx << 8) | FS_FLAG_END);
        }
        break;
    }

    case CMD_FS_OPEN_R:
    case CMD_FS_OPEN_W:
    case CMD_FS_OPEN_A: {
        if (!fs) { reply_reset(LFS_ERR_IO, 0, 0); break; }
        if (len < 1) { reply_reset(LFS_ERR_INVAL, 0, 0); break; }

        char path[PATH_MAX_LEN];
        path_from(payload, len, path);

        close_current();

        int flags = 0;
        if (cmd == CMD_FS_OPEN_R)      flags = LFS_O_RDONLY;
        else if (cmd == CMD_FS_OPEN_W) flags = LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC;
        else                           flags = LFS_O_WRONLY | LFS_O_CREAT | LFS_O_APPEND;

        int err = lfs_file_open(fs, &s_file, path, flags);
        if (err) { reply_reset((uint8_t)(-err), 0, 0); break; }

        s_file_open = true;
        s_file_xfer = 0;
        lfs_soff_t sz = lfs_file_size(fs, &s_file);
        reply_reset(0, (uint32_t)(sz < 0 ? 0 : sz), 0);
        break;
    }

    case CMD_FS_READ: {
        if (!s_file_open) { reply_reset(LFS_ERR_INVAL, 0, 0); break; }
        if (len < 2) { reply_reset(LFS_ERR_INVAL, 0, 0); break; }

        uint32_t n = (uint32_t)payload[0] | ((uint32_t)payload[1] << 8);
        if (n > FS_REPLY_DATA) n = FS_REPLY_DATA;

        static uint8_t tmp[FS_REPLY_DATA];
        lfs_ssize_t got = lfs_file_read(rpfm_fs(), &s_file, tmp, n);
        if (got < 0) { reply_reset((uint8_t)(-got), 0, 0); break; }

        s_file_xfer += (uint32_t)got;
        /* value 放本次读到的字节数，aux 放累计；0 字节 = EOF */
        reply_reset(0, (uint32_t)got, s_file_xfer);
        if (got > 0) reply_put(tmp, (uint32_t)got);
        break;
    }

    case CMD_FS_WRITE: {
        if (!s_file_open) { reply_reset(LFS_ERR_INVAL, 0, 0); break; }
        if (len < 1) { reply_reset(LFS_ERR_INVAL, 0, 0); break; }

        uint32_t n = payload[0];
        if (n > FS_WRITE_MAX) n = FS_WRITE_MAX;
        if ((uint32_t)len < n + 1) { reply_reset(LFS_ERR_INVAL, 0, 0); break; }

        lfs_ssize_t wrote = lfs_file_write(rpfm_fs(), &s_file, payload + 1, n);
        if (wrote < 0) { reply_reset((uint8_t)(-wrote), 0, 0); break; }

        s_file_xfer += (uint32_t)wrote;
        reply_reset(0, (uint32_t)wrote, s_file_xfer);
        break;
    }

    case CMD_FS_CLOSE: {
        if (!s_file_open) { reply_reset(LFS_ERR_INVAL, 0, 0); break; }
        int err = lfs_file_close(rpfm_fs(), &s_file);
        s_file_open = false;
        reply_reset(err ? (uint8_t)(-err) : 0, s_file_xfer, 0);
        break;
    }

    case CMD_FS_ABORT: {
        close_current();
        s_file_xfer = 0;
        reply_reset(0, 0, 0);
        break;
    }

    case CMD_FS_REMOVE: {
        if (!fs) { reply_reset(LFS_ERR_IO, 0, 0); break; }
        if (len < 1) { reply_reset(LFS_ERR_INVAL, 0, 0); break; }
        char path[PATH_MAX_LEN];
        path_from(payload, len, path);
        close_current();
        int err = lfs_remove(fs, path);
        reply_reset(err ? (uint8_t)(-err) : 0, 0, 0);
        break;
    }

    case CMD_FS_MKDIR: {
        if (!fs) { reply_reset(LFS_ERR_IO, 0, 0); break; }
        if (len < 1) { reply_reset(LFS_ERR_INVAL, 0, 0); break; }
        char path[PATH_MAX_LEN];
        path_from(payload, len, path);
        int err = lfs_mkdir(fs, path);
        /* 已存在不算失败：上位机可以无条件 mkdir -p */
        if (err == LFS_ERR_EXIST) err = 0;
        reply_reset(err ? (uint8_t)(-err) : 0, 0, 0);
        break;
    }

    case CMD_FS_STAT: {
        if (!fs) { reply_reset(LFS_ERR_IO, 0, 0); break; }
        if (len < 1) { reply_reset(LFS_ERR_INVAL, 0, 0); break; }
        char path[PATH_MAX_LEN];
        path_from(payload, len, path);

        struct lfs_info info;
        int err = lfs_stat(fs, path, &info);
        if (err) { reply_reset((uint8_t)(-err), 0, 0); break; }
        reply_reset(0, info.size,
                    (info.type == LFS_TYPE_DIR) ? FS_FLAG_DIR : 0);
        break;
    }

    default:
        reply_reset(LFS_ERR_INVAL, 0, 0);
        break;
    }
}

uint32_t rpfm_fs_fill_reply(uint8_t *buffer)
{
    if (!s_reply_len) return 0;
    memcpy(buffer, s_reply, s_reply_len);
    uint32_t n = s_reply_len;
    /* 一帧只对应一次回复，取走就清，避免上位机读到上一次的陈旧数据。 */
    s_reply_len = 0;
    return n;
}
