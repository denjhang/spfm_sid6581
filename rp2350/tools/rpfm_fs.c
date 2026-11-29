/* rpfm_fs.exe - 设备文件系统客户端（littlefs over HID）。
 *
 * 板子不暴露 USB 盘：QSPI flash 上是 littlefs，Windows 无法挂载。这个工具
 * 就是全部的文件接口。
 *
 *   rpfm_fs ls [路径]                 列目录
 *   rpfm_fs put <本地> <远端>         上传
 *   rpfm_fs get <远端> <本地>         下载
 *   rpfm_fs rm <远端>                 删除
 *   rpfm_fs mkdir <远端>              建目录（已存在不报错）
 *   rpfm_fs stat <远端>               看大小/类型
 *   rpfm_fs info                      卷容量与已用
 *
 * 路径区分大小写（littlefs 就是这样），必须以 / 开头。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "rpfm_link.h"

/* 固件把 littlefs 的负错误码取反成绝对值放进 reply[3]，所以这里按
 * littlefs 自己的枚举比对（不是 Linux errno，两者不一样：
 * LFS_ERR_IO 是 5 不是 2，LFS_ERR_CORRUPT 是 84 不是 1）。 */
static const char *err_name(int e)
{
    if (e == 0) return "ok";
    switch (e) {
    case 5:   return "LFS_ERR_IO";
    case 84:  return "LFS_ERR_CORRUPT";
    case 2:   return "LFS_ERR_NOENT";
    case 17:  return "LFS_ERR_EXIST";
    case 20:  return "LFS_ERR_NOTDIR";
    case 21:  return "LFS_ERR_ISDIR";
    case 39:  return "LFS_ERR_NOTEMPTY";
    case 9:   return "LFS_ERR_BADF";
    case 27:  return "LFS_ERR_FBIG";
    case 22:  return "LFS_ERR_INVAL";
    case 28:  return "LFS_ERR_NOSPC";
    case 12:  return "LFS_ERR_NOMEM";
    case 61:  return "LFS_ERR_NOATTR";
    case 36:  return "LFS_ERR_NAMETOOLONG";
    default:  return "error";
    }
}

/* APP 加载器的错误码，与 src/app_loader.h 保持一致 */
static const char *app_err_name(int32_t rc)
{
    switch (rc) {
    case -1: return "APP_ERR_NOENT (file not found)";
    case -2: return "APP_ERR_NOTELF (not an ELF)";
    case -3: return "APP_ERR_NOTARM (not ARM)";
    case -4: return "APP_ERR_NOTEXEC (not ET_EXEC)";
    case -5: return "APP_ERR_OUTOFRANGE (segment outside the APP region)";
    case -6: return "APP_ERR_READ (read failed)";
    case -7: return "APP_ERR_NOENTRY (entry not inside the APP region - wrong ELF?)";
    case -8: return "APP_ERR_NOFS (littlefs not mounted)";
    default: return "unknown error";
    }
}

/* rpfm_fs_send 有两条失败路径，要分开报：
 *   - 板子没回帧（HID 被别的进程占着，或板子没响应）
 *   - 回了帧但 littlefs 报错
 * 混在一起会打出 "write failed: ok" 这种看不懂的话。 */
static int fail_reason(bool sent, int lfs_err, const char *what)
{
    if (!sent) {
        fprintf(stderr, "\n%s: no reply from board\n"
                        "  (another program is probably using the HID link;"
                        " close the player first)\n", what);
        return 1;
    }
    fprintf(stderr, "\n%s: %s\n", what, err_name(lfs_err));
    return 1;
}

static int do_mkdir(const char *path)
{
    rpfm_fs_reply_t r;
    if (!rpfm_fs_send(CMD_FS_MKDIR, (const uint8_t *)path, (uint8_t)strlen(path), &r))
        return -1;
    return r.lfs_err;
}

static int cmd_ls(const char *path)
{
    int idx = 0;
    size_t plen = strlen(path);
    if (plen > 90) plen = 90;

    for (;;) {
        uint8_t pl[96];
        pl[0] = (uint8_t)(idx & 0xFF);
        pl[1] = (uint8_t)((idx >> 8) & 0xFF);
        memcpy(pl + 2, path, plen);

        rpfm_fs_reply_t r;
        if (!rpfm_fs_send(CMD_FS_LIST, pl, (uint8_t)(2 + plen), &r)) {
            fprintf(stderr, "list failed (no reply)\n");
            return 1;
        }
        if (r.lfs_err) {
            fprintf(stderr, "list %s: %s\n", path, err_name(r.lfs_err));
            return 1;
        }

        uint32_t flags = r.aux & 0xFF;
        uint32_t total = r.aux >> 8;

        if (flags & 0x02) break;          /* FS_FLAG_END: 列完了 */

        const char *name = (const char *)r.data;
        if (!name[0]) break;

        if (flags & 0x01)
            printf("d  %-24s /\n", name);
        else
            printf("-  %-24s %u bytes\n", name, r.value);

        idx++;
        if (total && (uint32_t)idx >= total) break;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr,
            "usage:\n"
            "  rpfm_fs ls [path]\n"
            "  rpfm_fs put <local> <remote>\n"
            "  rpfm_fs get <remote> <local>\n"
            "  rpfm_fs rm <remote>\n"
            "  rpfm_fs mkdir <remote>\n"
            "  rpfm_fs stat <remote>\n"
            "  rpfm_fs run <remote ELF>\n");
        return 2;
    }

    if (rpfm_link_open() != 0) {
        fprintf(stderr, "board not found (VID 2E8A PID 1090)\n");
        return 1;
    }

    const char *cmd = argv[1];
    int rc = 0;

    if (!strcmp(cmd, "ls")) {
        rc = cmd_ls(argc > 2 ? argv[2] : "/");
    } else if (!strcmp(cmd, "mkdir")) {
        if (argc < 3) { fprintf(stderr, "mkdir needs a path\n"); rc = 2; }
        else {
            int e = do_mkdir(argv[2]);
            if (e) { fprintf(stderr, "mkdir: %s\n", err_name(e)); rc = 1; }
        }
    } else if (!strcmp(cmd, "stat")) {
        if (argc < 3) { fprintf(stderr, "stat needs a path\n"); rc = 2; }
        else {
            rpfm_fs_reply_t r;
            if (!rpfm_fs_send(CMD_FS_STAT, (const uint8_t *)argv[2],
                              (uint8_t)strlen(argv[2]), &r)) rc = 1;
            else if (r.lfs_err) { fprintf(stderr, "stat: %s\n", err_name(r.lfs_err)); rc = 1; }
            else printf("%s  %u bytes\n", (r.aux & 0x01) ? "dir " : "file", r.value);
        }
    } else if (!strcmp(cmd, "rm")) {
        if (argc < 3) { fprintf(stderr, "rm needs a path\n"); rc = 2; }
        else {
            rpfm_fs_reply_t r;
            if (!rpfm_fs_send(CMD_FS_REMOVE, (const uint8_t *)argv[2],
                              (uint8_t)strlen(argv[2]), &r)) rc = 1;
            else if (r.lfs_err) { fprintf(stderr, "rm: %s\n", err_name(r.lfs_err)); rc = 1; }
        }
    } else if (!strcmp(cmd, "put")) {
        if (argc < 4) { fprintf(stderr, "put needs <local> <remote>\n"); rc = 2; goto done; }
        FILE *f = fopen(argv[2], "rb");
        if (!f) { fprintf(stderr, "open %s failed\n", argv[2]); rc = 1; goto done; }
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);

        rpfm_fs_reply_t r;
        bool sent_ok = rpfm_fs_send(CMD_FS_OPEN_W, (const uint8_t *)argv[3],
                                    (uint8_t)strlen(argv[3]), &r);
        if (!sent_ok || r.lfs_err) {
            fprintf(stderr, "open %s: ", argv[3]);
            fail_reason(sent_ok, r.lfs_err, "open");
            fclose(f); rc = 1; goto done;
        }

        long sent = 0;
        int64_t t0 = rpfm_now_us();
        uint8_t buf[56];
        while (sent < sz) {
            size_t n = (size_t)(sz - sent);
            if (n > sizeof buf) n = sizeof buf;
            if (fread(buf, 1, n, f) != n) break;

            uint8_t pl[1 + 56];
            pl[0] = (uint8_t)n;
            memcpy(pl + 1, buf, n);

            bool wok = rpfm_fs_send(CMD_FS_WRITE, pl, (uint8_t)(1 + n), &r);
            if (!wok || r.lfs_err) {
                fail_reason(wok, r.lfs_err, "write");
                /* 只在不涉及另一个写者时才收拾现场：如果板子根本没回帧，
                 * 说明 HID 被别的进程占着，发 ABORT 也到不了。 */
                if (wok) rpfm_fs_send(CMD_FS_ABORT, NULL, 0, NULL);
                fclose(f); rc = 1; goto done;
            }
            sent += (long)n;

            if (sz > 200000 && (sent % 51200) < 56)
                printf("\r  %ld / %ld KB", sent / 1024, sz / 1024);
        }
        fclose(f);

        bool cok = rpfm_fs_send(CMD_FS_CLOSE, NULL, 0, &r);
        if (!cok || r.lfs_err) {
            fail_reason(cok, r.lfs_err, "close");
            rc = 1; goto done;
        }

        int64_t dt = rpfm_now_us() - t0;
        if (sz > 200000) printf("\r");
        printf("put %s -> %s  %ld bytes in %.0f ms (%.0f KB/s)\n",
               argv[2], argv[3], sent, dt / 1000.0,
               dt > 0 ? sent / 1024.0 * 1e6 / dt : 0.0);

    } else if (!strcmp(cmd, "get")) {
        if (argc < 4) { fprintf(stderr, "get needs <remote> <local>\n"); rc = 2; goto done; }

        rpfm_fs_reply_t r;
        bool ok = rpfm_fs_send(CMD_FS_OPEN_R, (const uint8_t *)argv[2],
                               (uint8_t)strlen(argv[2]), &r);
        if (!ok || r.lfs_err) {
            fail_reason(ok, r.lfs_err, "open");
            rc = 1; goto done;
        }
        uint32_t expect = r.value;

        FILE *f = fopen(argv[3], "wb");
        if (!f) { fprintf(stderr, "create %s failed\n", argv[3]); rc = 1; goto done; }

        uint32_t got_total = 0;
        int64_t t0 = rpfm_now_us();
        for (;;) {
            uint8_t pl[2] = { 44, 0 };   /* 每帧最多 44 字节 */
            bool rok = rpfm_fs_send(CMD_FS_READ, pl, 2, &r);
            if (!rok || r.lfs_err) {
                fail_reason(rok, r.lfs_err, "read");
                rc = 1; break;
            }
            uint32_t n = r.value;
            if (n == 0) break;
            if (n > r.data_len) n = r.data_len;
            fwrite(r.data, 1, n, f);
            got_total += n;

            if (expect > 200000 && (got_total % 51200) < 44)
                printf("\r  %u / %u KB", got_total / 1024, expect / 1024);
        }
        fclose(f);
        rpfm_fs_send(CMD_FS_CLOSE, NULL, 0, NULL);

        int64_t dt = rpfm_now_us() - t0;
        if (expect > 200000) printf("\r");
        printf("get %s -> %s  %u bytes in %.0f ms (%.0f KB/s)\n",
               argv[2], argv[3], got_total, dt / 1000.0,
               dt > 0 ? got_total / 1024.0 * 1e6 / dt : 0.0);
        if (expect && got_total != expect) {
            fprintf(stderr, "WARNING: expected %u bytes, got %u\n", expect, got_total);
            rc = 1;
        }

    } else if (!strcmp(cmd, "run")) {
        if (argc < 3) { fprintf(stderr, "run needs a remote ELF path\n"); rc = 2; goto done; }
        rpfm_app_result_t a;
        bool got = rpfm_app_run(argv[2], &a);
        /* Print the header first: stderr is unbuffered and would otherwise
         * appear above it and read like a failure of the wrong thing. */
        fflush(stderr);
        printf("run %s\n", argv[2]);
        if (!got) {
            fprintf(stderr, "  no reply from board\n");
            rc = 1; goto done;
        }
        if (a.rc != 0) {
            printf("  FAILED   : %s\n", app_err_name(a.rc));
            rc = 1;
            goto done;
        }
        printf("  entry    : 0x%08X\n", a.entry);
        printf("  segments : %u\n", a.segs);
        printf("  copied   : %u bytes\n", a.bytes);
        printf("  app_main : 0x%08X (%d)\n", (uint32_t)a.ret, a.ret);
        printf("  OK\n");

    } else {
        fprintf(stderr, "unknown command: %s\n", cmd);
        rc = 2;
    }

done:
    rpfm_link_close();
    return rc;
}
