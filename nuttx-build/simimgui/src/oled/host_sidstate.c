/* host_sidstate.c - 模拟器里的"板端共享内存"和 SID/播放信息数据源
 *
 * ## 它顶替的是谁
 *
 * 板上 oled_ui.c 通过三件事拿到播放数据（见 mirror_shm.h）：
 *
 *   open("/dev/mirrorshm") + ioctl(MIRRORIOC_GETBUF) -> struct mshm_s *
 *
 * PC 上没有这个设备。做法和 /dev/conmon 一样：**不改 oled_ui.c 一个字**，
 * 在 host_posix 的 open 包装里认出这个路径，返回一个魔法 fd；ioctl 认出
 * MIRRORIOC_GETBUF，把这里的结构体指针写出去。
 *
 * ## 谁往里写
 *
 * 模拟器的 PlayPanel（打开 .sid -> libsidplayfp -> 每帧寄存器写）：
 *
 *   host_sidstate_write(reg, val)     每一条 $D400..$D41F 写
 *   host_sidstate_set_song(...)       曲名 / 目录 / 子曲 / 文件序号
 *   host_sidstate_sync_time()         时间由上位机定期更新
 *
 * ## 为什么结构体定义不能复制一份
 *
 * 它 include 的就是板上的 mirror_shm.h。复制一份到这里就变成两份实现，
 * 字段一改就分叉 —— 这正是这个项目反复踩的坑（oled_ui.c 是直接编板上
 * 原文件，结构体也必须同理）。
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "mirror_shm.h"
#include "host_sidstate.h"

static struct mshm_s s_shm;

void host_sidstate_init(void)
{
    memset(&s_shm, 0, sizeof(s_shm));
    s_shm.magic   = MSHM_MAGIC;
    s_shm.version = MSHM_VERSION;

    /* 0 是"没有 digi"，但 memset 出来的 0 在语义上等于"NONE"。
     * 还没开播时应该显示"未知"，所以显式置 -1。 */
    s_shm.tune_digi = -1;
    host_sidstate_sync_time();
}

struct mshm_s *host_sidstate_get(void)
{
    return &s_shm;
}

int host_sidstate_getbuf(void *out)
{
    if (!out) return -1;
    *(struct mshm_s **)out = &s_shm;
    return 0;
}

void host_sidstate_write(uint8_t reg, uint8_t val)
{
    host_sidstate_write_chip(0, reg, val);
}

void host_sidstate_write_chip(int chip, uint8_t reg, uint8_t val)
{
    if (reg >= MSHM_SID_REGS) return;
    if (chip < 0 || chip >= MSHM_SID_CHIPS) return;

    /* 0x00..0x18 是 SID 自己的寄存器，0x19..0x1F 是读寄存器/镜像，
     * 钢琴和音量条只看 0x00..0x18，全部照存不碍事。 */
    s_shm.sid_reg[chip][reg] = val;
    s_shm.sid_reg_seq++;
}

void host_sidstate_clear_regs(void)
{
    memset((void *)s_shm.sid_reg, 0, sizeof(s_shm.sid_reg));
    s_shm.sid_reg_seq++;
}

/* 本曲用了几块 SID，以及每块的型号。 */
void host_sidstate_set_chips(int n, const int *models)
{
    int i;

    if (n < 1) n = 1;
    if (n > MSHM_SID_CHIPS) n = MSHM_SID_CHIPS;

    for (i = 0; i < MSHM_SID_CHIPS; i++) {
        int m = (models && i < n) ? models[i] : -1;

        s_shm.sid_chip_model[i] = (int8_t)m;
    }

    s_shm.sid_chip_n = (uint8_t)n;
    s_shm.info_seq++;
}

void host_sidstate_set_song(const char *title, const char *dirname,
                            int subsong_cur, int subsong_n,
                            int file_cur, int file_n)
{
    if (title) {
        snprintf((char *)s_shm.title, sizeof(s_shm.title), "%s", title);
    }
    if (dirname) {
        snprintf((char *)s_shm.dirname, sizeof(s_shm.dirname), "%s", dirname);
    }

    s_shm.subsong_cur = (uint16_t)(subsong_cur > 0 ? subsong_cur : 0);
    s_shm.subsong_n   = (uint16_t)(subsong_n   > 0 ? subsong_n   : 0);
    s_shm.file_cur    = (uint16_t)(file_cur    > 0 ? file_cur    : 0);
    s_shm.file_n      = (uint16_t)(file_n      > 0 ? file_n      : 0);

    s_shm.info_seq++;
}

/* 进度条：这首已经放了 elapsed_s 秒，目标 len_s 秒。 */
void host_sidstate_set_progress(int elapsed_s, int len_s)
{
    s_shm.elapsed_s = (uint16_t)(elapsed_s > 0 ? elapsed_s : 0);
    s_shm.len_s     = (uint16_t)(len_s > 0 ? len_s : 0);
}

/* 曲目本身的属性：型号 / 格式 / 中断源（播放器页顶部那一行）。
 *
 *   model  0=6581 1=8580 -1=文件头没写
 *   format 0=PSID 1=RSID -1=其它
 *   speed  0=VBI  1=CIA  -1=未知
 *
 * 写最后一步才 info_seq++，读方不会读到半截。 */
void host_sidstate_set_tune_info(int format, int speed)
{
    s_shm.tune_format = (int8_t)format;
    s_shm.tune_speed  = (int8_t)speed;
    s_shm.info_seq++;
}

/* digi 类型 / 速率。WebSid 那边**每帧**调一次（类型可能中途变），
 * 所以这里不碰 info_seq —— 那个序号是给"曲名/进度"那批低频字段用的，
 * 每帧 +1 会让读方以为整批都换了。 */
void host_sidstate_set_digi(int type, unsigned rate)
{
    if (type < -1 || type > 5) type = -1;
    if (rate > 0xffffu) rate = 0xffffu;

    s_shm.tune_digi      = (int8_t)type;
    s_shm.tune_digi_rate = (uint16_t)rate;
}

/* 文件列表：同一个目录里扫出来的 .sid（去掉扩展名）。
 *
 * 顺序照 mirror_shm.h 的约定：先写文本，再写 file_list_n，最后
 * file_seq++。 */
void host_sidstate_set_file_list(const char *const *names, int n)
{
    int i;

    if (n > MSHM_FILE_SLOTS) n = MSHM_FILE_SLOTS;
    if (n < 0) n = 0;

    for (i = 0; i < MSHM_FILE_SLOTS; i++)
    {
        const char *src = (i < n && names) ? names[i] : NULL;
        snprintf((char *)s_shm.file_name[i], MSHM_SUB_NAME, "%s",
                 src ? src : "");
    }

    s_shm.file_list_n = (uint8_t)n;
    s_shm.file_seq++;
}

/* 子曲名列表。主机（模拟器）查完 HVSC 的 STIL/Songlengths 后灌进来。
 *
 * 顺序必须照 mirror_shm.h 的约定：先写文本，再写 sub_n，最后 sub_seq++，
 * 板端只认 sub_seq 变化。 */
void host_sidstate_set_subsongs(const char *const *names,
                                const uint16_t *len_s, int n)
{
    int i;

    if (n > MSHM_SUB_SLOTS) n = MSHM_SUB_SLOTS;
    if (n < 0) n = 0;

    for (i = 0; i < MSHM_SUB_SLOTS; i++)
    {
        const char *src = (i < n && names) ? names[i] : NULL;
        snprintf((char *)s_shm.sub_name[i], MSHM_SUB_NAME, "%s",
                 src ? src : "");
        s_shm.sub_len_s[i] = (i < n && len_s) ? len_s[i] : 0;
    }

    s_shm.sub_n = (uint8_t)n;
    s_shm.sub_seq++;
}

void host_sidstate_sync_time(void)
{
    time_t now = time(NULL);
    struct tm local;
    if (now <= 0 || (uint32_t)now == s_shm.unix_time) return;
    if (localtime_s(&local, &now) != 0) return;
    time_t wall = _mkgmtime(&local);
    if (wall == (time_t)-1) return;
    s_shm.tz_off_min = (int32_t)((wall - now) / 60);
    s_shm.unix_time = (uint32_t)now;
}

void host_sidstate_request_player(void)
{
    s_shm.ui_req = MSHM_UI_REQ_PLAYER;
}

int host_sidstate_nav_pop(uint8_t *op, int16_t *arg)
{
    return mshm_nav_pop(&s_shm, op, arg);
}
