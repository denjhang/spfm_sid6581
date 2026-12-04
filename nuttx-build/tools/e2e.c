/* e2e.c - 端到端投屏测试（单进程，串口与 HID 同时握在手里）
 *
 * ## 为什么必须同一个进程
 *
 * 板上 oled_ui 与 mirror 的生命周期受串口 DTR 影响（旧 ELF 上 SIGHUP 会
 * 杀进程）。串口只能被一个进程独占，所以"先起程序、退出、再跑探针"
 * 这个流程本身就会把它们拆掉。这个程序三步都自己做。
 *
 * ## 为什么先盲发 reboot
 *
 * 实测：设备一旦 USB 栈卡住，任何**控制请求**都会永久阻塞
 * （GetCommState / EscapeCommFunction 都卡死）。只有纯 WriteFile 能过。
 * 所以开局的复位只用 WriteFile("reboot\r")，不碰 DCB、不碰控制线。
 *
 * ## 判据
 *   frames>0、bad==0、至少一帧非空白、dump 出 PNG
 */
#include <windows.h>
#include <hidsdi.h>
#include <setupapi.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define PAYLOAD_OFS 20
#define DATA_MAX    38
#define FRAME_BYTES 2048
#define CHUNK_TOTAL 54

static const char PORT[] = {92,92,46,92,67,79,77,55,0};

#define SAY(...) do { printf(__VA_ARGS__); fflush(stdout); } while (0)

/* ---------------- 串口：只用 CreateFile / WriteFile / ReadFile ---------------- */

static HANDLE ser_open(void)
{
    return CreateFileA(PORT, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                       OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
}

/* 读最多 maxMs 毫秒，把收到的字节拷到 out。返回收到的字节数。
 *
 * **必须用 OVERLAPPED。** 匿名（非 overlapped）打开的串口句柄在没设
 * COMMTIMEOUTS 时，ReadFile 会一直阻塞到有数据为止；而设 COMMTIMEOUTS
 * 属于控制请求，在设备 USB 栈卡住时会永久不返回（实测）。
 * OVERLAPPED + WaitForSingleObject 只用本地等待，一次控制请求都不发。 */
static int ser_read(HANDLE h, char *out, int cap, int maxMs)
{
    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!ov.hEvent) return 0;

    DWORD got = 0;
    int total = 0;

    if (!ReadFile(h, out, (DWORD)cap, &got, &ov)) {
        DWORD e = GetLastError();
        if (e != ERROR_IO_PENDING) { CloseHandle(ov.hEvent); return 0; }
        if (WaitForSingleObject(ov.hEvent, (DWORD)maxMs) != WAIT_OBJECT_0) {
            CancelIo(h);
            CloseHandle(ov.hEvent);
            return 0;
        }
        if (!GetOverlappedResult(h, &ov, &got, FALSE)) { CloseHandle(ov.hEvent); return 0; }
    }
    total = (int)got;
    CloseHandle(ov.hEvent);
    return total;
}

static void ser_write(HANDLE h, const char *s)
{
    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);

    DWORD n = 0;
    if (!WriteFile(h, s, (DWORD)strlen(s), &n, &ov)) {
        if (GetLastError() == ERROR_IO_PENDING) {
            WaitForSingleObject(ov.hEvent, 500);
            GetOverlappedResult(h, &ov, &n, FALSE);
        }
    }
    if (ov.hEvent) CloseHandle(ov.hEvent);
}

/* 持续收 maxMs 毫秒；echo=1 时原样打印 */
static void ser_drain(HANDLE h, int ms, int echo)
{
    char b[1024];
    DWORD t0 = GetTickCount();
    while (GetTickCount() - t0 < (DWORD)ms) {
        int n = ser_read(h, b, sizeof(b), 100);
        if (n > 0 && echo) {
            fwrite(b, 1, (size_t)n, stdout);
            fflush(stdout);
        }
    }
}

/* 两阶段开串口。
 *
 * 实测：设备 USB 栈一卡，**任何控制请求**都会永久阻塞 —— GetCommState、
 * SetCommState、EscapeCommFunction、SetCommTimeouts 全都试过，都会卡在
 * 那里不返回（进程 CPU=0，纯等待）。只有 CreateFile / WriteFile /
 * ReadFile 能过。
 *
 * 而"打开再关闭"这个动作本身就会让 CDCACM 的 DTR 掉一次，NuttX 因此给
 * 前台进程组发 hangup，卡住的 console 就被抢回来。所以：
 *   第一次 open → 立刻 close   （只为这个 hangup）
 *   第二次 open → 之后只用 WriteFile / ReadFile
 *
 * 中间一次控制请求都不发。这是唯一实测不卡的写法。 */
static HANDLE ser_open_two_stage(int *ok_hangup)
{
    if (ok_hangup) *ok_hangup = 0;

    HANDLE h = ser_open();
    if (h == INVALID_HANDLE_VALUE) return h;

    /* 不发任何控制请求，直接关 —— DTR 自然掉，hangup 就出去了 */
    CloseHandle(h);
    Sleep(500);

    h = ser_open();
    if (h == INVALID_HANDLE_VALUE) return h;

    if (ok_hangup) *ok_hangup = 1;
    return h;
}

/* ---------------- HID ---------------- */

static HANDLE hid_open(void)
{
    GUID g; HidD_GetHidGuid(&g);
    HDEVINFO di = SetupDiGetClassDevsA(&g, NULL, NULL,
                                       DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (di == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;

    SP_DEVICE_INTERFACE_DATA ifc; ifc.cbSize = sizeof(ifc);
    HANDLE found = INVALID_HANDLE_VALUE;

    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(di, NULL, &g, i, &ifc); i++) {
        DWORD req = 0;
        SetupDiGetDeviceInterfaceDetailA(di, &ifc, NULL, 0, &req, NULL);
        PSP_DEVICE_INTERFACE_DETAIL_DATA_A det =
            (PSP_DEVICE_INTERFACE_DETAIL_DATA_A)malloc(req);
        if (!det) continue;
        det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
        if (!SetupDiGetDeviceInterfaceDetailA(di, &ifc, det, req, NULL, NULL)) {
            free(det); continue;
        }
        HANDLE t = CreateFileA(det->DevicePath, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE,
                               NULL, OPEN_EXISTING, 0, NULL);
        free(det);
        if (t == INVALID_HANDLE_VALUE) continue;
        HIDD_ATTRIBUTES a; a.Size = sizeof(a);
        if (HidD_GetAttributes(t, &a) && a.VendorID == 0x2E8A && a.ProductID == 0x1090) {
            found = t; break;
        }
        CloseHandle(t);
    }
    SetupDiDestroyDeviceInfoList(di);
    return found;
}

/* ---------------- 遥控：SET_REPORT 发按键 ---------------- */

static unsigned char crc8f(const unsigned char *d, int n)
{
    unsigned char c = 0;
    for (int i = 0; i < n; i++) {
        c ^= d[i];
        for (int j = 0; j < 8; j++)
            c = (c & 0x80) ? (unsigned char)((c << 1) ^ 0x31)
                           : (unsigned char)(c << 1);
    }
    return c;
}

static unsigned seq_out = 0;

/* key: 0 PREV / 1 NEXT / 2 OK / 3 BACK ; kind: 0 PRESS / 1 LONG
 * 帧和 rpfm_fs 一样：65 字节，首字节 report id=0，[1]cmd [2]seq [3]plen
 * [4..]payload，[64] = crc8(1..63)。板端会推共享内存按键环。 */
static int hid_send_key(HANDLE h, int key, int kind)
{
    unsigned char b[65];
    memset(b, 0, sizeof(b));
    b[0] = 0;
    b[1] = 0x38;                       /* CMD_UI_KEY */
    b[2] = (unsigned char)(seq_out++ & 0xff);
    b[3] = 1;
    b[4] = (unsigned char)(((kind & 0xf) << 4) | (key & 0xf));
    b[64] = crc8f(b + 1, 63);

    DWORD n = 0;
    return WriteFile(h, b, sizeof(b), &n, NULL) != 0;
}

/* ---------------- PNG ---------------- */

static unsigned crc_table[256];
static void crc_init(void)
{
    for (unsigned n = 0; n < 256; n++) {
        unsigned c = n;
        for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_table[n] = c;
    }
}
static unsigned crc_update(unsigned c, const unsigned char *b, size_t len)
{
    for (size_t i = 0; i < len; i++) c = crc_table[(c ^ b[i]) & 0xff] ^ (c >> 8);
    return c;
}
static void be32(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);  p[3] = (unsigned char)v;
}
static void chunk_out(FILE *f, const char *type, const unsigned char *data, unsigned len)
{
    unsigned char hdr[8];
    be32(hdr, len);
    memcpy(hdr + 4, type, 4);
    fwrite(hdr, 1, 8, f);
    if (len) fwrite(data, 1, len, f);
    unsigned c = crc_update(0xFFFFFFFFu, (const unsigned char *)type, 4);
    if (len) c = crc_update(c, data, len);
    c ^= 0xFFFFFFFFu;
    unsigned char cb[4]; be32(cb, c); fwrite(cb, 1, 4, f);
}
static int write_png(const char *path, const unsigned char *rgba, int w, int h)
{
    static unsigned char raw[128 * (128 * 4 + 1)];
    for (int y = 0; y < h; y++) {
        raw[y * (w * 4 + 1)] = 0;
        memcpy(raw + y * (w * 4 + 1) + 1, rgba + (size_t)y * w * 4, (size_t)w * 4);
    }
    unsigned rawLen = (unsigned)h * (unsigned)(w * 4 + 1);

    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    static const unsigned char sig[8] = {137,80,78,71,13,10,26,10};
    fwrite(sig, 1, 8, f);
    unsigned char ihdr[13];
    be32(ihdr, (unsigned)w); be32(ihdr + 4, (unsigned)h);
    ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    chunk_out(f, "IHDR", ihdr, 13);

    unsigned char *z = (unsigned char *)malloc(rawLen + rawLen / 65535 * 5 + 16);
    unsigned zn = 0;
    z[zn++] = 0x78; z[zn++] = 0x01;
    unsigned off = 0;
    while (off < rawLen) {
        unsigned n = rawLen - off; if (n > 65535) n = 65535;
        z[zn++] = (off + n >= rawLen) ? 1 : 0;
        z[zn++] = (unsigned char)(n & 0xff);
        z[zn++] = (unsigned char)(n >> 8);
        z[zn++] = (unsigned char)(~n & 0xff);
        z[zn++] = (unsigned char)((~n >> 8) & 0xff);
        memcpy(z + zn, raw + off, n);
        zn += n; off += n;
    }
    unsigned a = 1, b = 0;
    for (unsigned i = 0; i < rawLen; i++) { a = (a + raw[i]) % 65521; b = (b + a) % 65521; }
    be32(z + zn, (b << 16) | a); zn += 4;
    chunk_out(f, "IDAT", z, zn);
    free(z);
    chunk_out(f, "IEND", NULL, 0);
    fclose(f);
    return 0;
}

/* ---------------- main ---------------- */

int main(int argc, char **argv)
{
    int do_reboot = 1;
    int settle_ms = 16000;
    int seconds   = 20;
    int do_spawn  = 0;
    int no_serial = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--noreboot")) do_reboot = 0;
        else if (!strcmp(argv[i], "--spawn")) do_spawn = 1;
        else if (!strcmp(argv[i], "--noser")) no_serial = 1;
        else if (!strcmp(argv[i], "--settle") && i + 1 < argc) settle_ms = atoi(argv[++i]);
        else seconds = atoi(argv[i]);
    }

    /* --noser：完全不碰串口。
     *
     * 实测（v5）：一边握着 CDC 一边高频 GET_REPORT，几分钟内设备会整个卡死
     * —— 之后连 GET_REPORT 都回 5 秒超时，只有重新上电/复位才回来。
     * v5 固件开机就把 oled_ui + mirror 起好了，所以这个测试**不需要**串口：
     * 收帧和发键都走 HID。串口只在 --spawn / 需要 ps 的流程里用。 */
    if (no_serial) do_reboot = 0;

    crc_init();

    /* ---- 1. 复位（只写，不读，不碰控制线）---- */
    if (do_reboot) {
        SAY("[1] 盲发 reboot\n");
        HANDLE h = ser_open();
        if (h == INVALID_HANDLE_VALUE) { SAY("    open err=%lu\n", (unsigned long)GetLastError()); return 1; }
        ser_write(h, "\x03");
        Sleep(200);
        ser_write(h, "reboot");
        Sleep(150);
        ser_write(h, "\r");
        Sleep(400);
        CloseHandle(h);
        SAY("    sent, waiting %d ms for boot\n", settle_ms);
        Sleep(settle_ms);
    } else {
        SAY("[1] 跳过 reboot\n");
    }

    /* ---- 2. 串口（--noser 时整段跳过）---- */
    HANDLE ser = INVALID_HANDLE_VALUE;

    if (!no_serial) {
        SAY("[2] 两阶段打开串口\n");
        int hung = 0;
        ser = ser_open_two_stage(&hung);
        if (ser == INVALID_HANDLE_VALUE) { SAY("    open err=%lu\n", (unsigned long)GetLastError()); return 1; }
        SAY("    ok\n");

        ser_drain(ser, 1200, 1);

        SAY("\n[3] Ctrl-C 清掉前台任务\n");
        ser_write(ser, "\x03");
        Sleep(400);
        ser_drain(ser, 600, 1);

        SAY("\n[4] ps\n");
        ser_write(ser, "ps");
        Sleep(100);
        ser_write(ser, "\n");
        ser_drain(ser, 2000, 1);

        SAY("\n[5] oled_ui / mirror\n");
        /* 默认不自己起：v5 固件在 usbguard 里开机就把两个进程拉起来了
         * （rp23xx_mirror_autostart.py）。再 runelf 一遍会变成两个实例抢同
         * 一个 /dev/mirrorshm —— 帧号互相打架，主机永远拼不齐。
         * 只有 --spawn 才退回到"手动起"的老流程（老固件用）。 */
        if (do_spawn) {
            ser_write(ser, "runelf /mnt/xipfs/oled_ui --rot=90 &");
            Sleep(100);
            ser_write(ser, "\n");
            ser_drain(ser, 3500, 1);

            ser_write(ser, "runelf /mnt/xipfs/mirror &");
            Sleep(100);
            ser_write(ser, "\n");
            ser_drain(ser, 2500, 1);
        } else {
            SAY("    用开机自启的实例（--spawn 可退回手动起）\n");
            Sleep(2000);
        }
    } else {
        SAY("[2-5] --noser：完全不碰串口（HID 收帧 + 遥控）\n");
    }

    /* ---- 3. HID 收帧 ---- */
    SAY("\n[7] 打开 HID\n");
    HANDLE hid = hid_open();
    if (hid == INVALID_HANDLE_VALUE) {
        SAY("    HID open FAILED\n");
        CloseHandle(ser);
        return 1;
    }
    SAY("    2E8A:1090 open ok\n");

    unsigned char partial[FRAME_BYTES];
    unsigned char fb[FRAME_BYTES];
    unsigned char got[CHUNK_TOTAL];
    int curSeq = -1, gotCount = 0;
    unsigned frames = 0, chunks = 0, bad = 0, half = 0, fails = 0;
    int shots = 0, blank = 0, nonblank = 0;
    unsigned char lastfb[FRAME_BYTES];
    unsigned distinct = 0;
    memset(lastfb, 0, sizeof(lastfb));

    /* 遥控测试计划：在收帧的同时按几个键，验证**画面确实跟着变**。
     * 只比较"发键之后有没有出现新帧内容"，不猜应该是哪一页 ——
     * 猜页面会把测试和菜单顺序绑死，菜单一改测试就假挂。 */
    static const struct { unsigned at; int key; int kind; const char *name; } plan[] = {
        {  4000, 1, 0, "NEXT"  },
        {  7000, 1, 0, "NEXT"  },
        { 10000, 2, 0, "OK"    },
        { 14000, 3, 0, "BACK"  },
    };
    const int nplan = (int)(sizeof(plan) / sizeof(plan[0]));
    int planDone[8] = {0};
    int keySent = 0, keyChanged = 0;
    unsigned waitForChange = 0;   /* 发完键后等新内容的截止时刻 */
    const char *waitName = "";

    SAY("\n[5] 收帧 %d s（只走 HID）\n", seconds);

    DWORD t0 = GetTickCount();
    unsigned lastReport = 0;
    /* **每次取样之间必须让出一点时间。**
     *
     * HudD_GetInputReport 是同步控制传输，中间不 Sleep 的话这个循环能跑
     * 到几千次/秒，把板子的 EP0 打满：实测连续 12 次之后设备就开始回
     * ERROR_SEM_TIMEOUT（5 秒），而且之后**再也答不上来**，只能重新上电。
     * 4 ms 间隔实测 500 次 0 失败（64 gets/s ≈ 1.2 屏/s），够验证协议了；
     * GUI 那边也是 2~4 ms 的节奏，和这里一致。 */
    while (GetTickCount() - t0 < (DWORD)seconds * 1000) {
        DWORD el = GetTickCount() - t0;
        Sleep(2);   /* 见上面的注释：不是可选的节流 */

        /* 到点就发键。发完给 2 秒窗口看画面有没有变。 */
        for (int i = 0; i < nplan; i++) {
            if (!planDone[i] && el >= plan[i].at) {
                planDone[i] = 1;
                if (hid_send_key(hid, plan[i].key, plan[i].kind)) {
                    keySent++;
                    waitForChange = el + 2000;
                    waitName = plan[i].name;
                    SAY("    [%lu ms] 发键 %s\n", (unsigned long)el, plan[i].name);
                } else {
                    SAY("    [%lu ms] 发键 %s 失败\n", (unsigned long)el, plan[i].name);
                }
            }
        }

        unsigned char r[65];
        memset(r, 0, sizeof(r));
        r[0] = 0;
        if (!HidD_GetInputReport(hid, r, sizeof(r))) {
            fails++;
            if (el - lastReport >= 2000) {
                lastReport = el;
                SAY("    [%lu ms] gets failed (total fails=%u, chunks=%u, frames=%u)\n",
                    (unsigned long)el, fails, chunks, frames);
            }
            Sleep(20);
            continue;
        }

        const unsigned char *pay = r + 1 + PAYLOAD_OFS;
        if (pay[0] != 'M' || pay[1] != 'R') continue;

        int fs = pay[2], ci = pay[3], ct = pay[4], cl = pay[5];
        if (ct <= 0 || ct > CHUNK_TOTAL || ci < 0 || ci >= ct || cl <= 0 || cl > DATA_MAX) {
            bad++; continue;
        }
        chunks++;

        if (fs != curSeq) {
            if (curSeq >= 0 && gotCount > 0 && gotCount < ct) half++;
            curSeq = fs; gotCount = 0;
            memset(got, 0, sizeof(got));
            memset(partial, 0, sizeof(partial));
        }
        if (!got[ci]) { got[ci] = 1; gotCount++; }

        int off = ci * DATA_MAX;
        int n = cl;
        if (off >= FRAME_BYTES) continue;
        if (n > FRAME_BYTES - off) n = FRAME_BYTES - off;
        memcpy(partial + off, pay + 6, (size_t)n);

        if (gotCount >= ct) {
            memcpy(fb, partial, sizeof(fb));
            frames++;

            int allZero = 1;
            for (int i = 0; i < FRAME_BYTES; i++) if (fb[i]) { allZero = 0; break; }
            if (allZero) blank++; else nonblank++;
            if (memcmp(fb, lastfb, sizeof(fb))) {
                distinct++;
                memcpy(lastfb, fb, sizeof(fb));

                /* 发键后 2 秒内出现新内容 ⇒ 这一下按键真的改变了板子上的界面 */
                if (waitForChange && el <= waitForChange) {
                    keyChanged++;
                    SAY("    [%lu ms] 画面已变（%s）\n",
                        (unsigned long)el, waitName);
                    waitForChange = 0;
                }
            }

            if (shots < 5) {
                static unsigned char rgba[128 * 128 * 4];
                for (int y = 0; y < 128; y++)
                    for (int x = 0; x < 128; x++) {
                        int on = (fb[(y >> 3) * 128 + x] >> (y & 7)) & 1;
                        unsigned char *p = rgba + (y * 128 + x) * 4;
                        if (on) { p[0]=0xD0; p[1]=0xEE; p[2]=0xFF; p[3]=255; }
                        else    { p[0]=0x08; p[1]=0x0E; p[2]=0x14; p[3]=255; }
                    }
                char path[64];
                snprintf(path, sizeof(path), "e2e_%02d.png", shots);
                if (write_png(path, rgba, 128, 128) == 0) {
                    SAY("    frame #%u -> %s%s\n", frames, path, allZero ? " (BLANK)" : "");
                    shots++;
                }
            }
            gotCount = 0;
            memset(got, 0, sizeof(got));
            memset(partial, 0, sizeof(partial));
            curSeq = -1;
        }
    }

    SAY("\n[6] 结果\n");
    SAY("    frames    %u\n", frames);
    SAY("    chunks    %u\n", chunks);
    SAY("    bad       %u\n", bad);
    SAY("    half      %u\n", half);
    SAY("    fails     %u\n", fails);
    SAY("    distinct  %u\n", distinct);
    SAY("    blank/ok  %d / %d\n", blank, nonblank);
    SAY("    png       %d\n", shots);
    SAY("    遥控发键  %d（画面跟着变 %d 次）\n", keySent, keyChanged);

    CloseHandle(hid);

    if (ser != INVALID_HANDLE_VALUE) {
        SAY("\n[8] 板上状态\n");
        ser_write(ser, "ps");
        Sleep(100);
        ser_write(ser, "\r\n");
        ser_drain(ser, 2500, 1);
        CloseHandle(ser);
    }

    if (frames == 0) { SAY("\nRESULT: FAIL - 一帧都没收到\n"); return 1; }
    if (nonblank == 0) { SAY("\nRESULT: FAIL - 全空白\n"); return 1; }
    if (bad != 0) { SAY("\nRESULT: FAIL - %u 个坏 chunk\n", bad); return 1; }
    if (keySent == 0) { SAY("\nRESULT: FAIL - 一个按键都没发出去\n"); return 1; }
    if (keyChanged == 0) { SAY("\nRESULT: FAIL - 发了键但画面没变（遥控不通）\n"); return 1; }
    SAY("\nRESULT: PASS - %u 帧（%u 帧不同，%d 张 PNG），bad=0，遥控 %d/%d 生效\n",
        frames, distinct, shots, keyChanged, keySent);
    return 0;
}
