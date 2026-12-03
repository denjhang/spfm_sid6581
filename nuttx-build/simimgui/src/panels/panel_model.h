/* panel_model.h - SH1107 面板模型（跑 WTRACE*.BIN 用）
 *
 * 这是 simh5/index.html 里 Panel 类的**逐行 C 翻译**，不是重写：
 *
 *   JS                          →  C
 *   this.gram / page / col      →  同名字段
 *   commands(bytes)             →  pm_commands()
 *   data(bytes)                 →  pm_data()
 *   feed(raw)                   →  pm_feed()       // [len][bytes] 段流
 *   pixel(x,y)                  →  pm_pixel()
 *   panelToLogical(col,row,rot) →  pm_to_logical()
 *
 * 为什么要在 PC 端再写一份：h5 那份是 JS，跑在浏览器里；现在已经不用
 * 浏览器了（见 docs/SDK_应用层分离与模拟器框架.md §12）。但 .bin 回放的
 * **语义**必须一样 —— 命令参数跨事务、0x40 起始行、段重映射这些坑，
 * 一条一条照抄。
 */
#ifndef PANEL_MODEL_H
#define PANEL_MODEL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PM_W      128
#define PM_H      128
#define PM_PAGES  (PM_H / 8)
#define PM_BYTES  (PM_W * PM_PAGES)

typedef struct {
    uint8_t gram[PM_BYTES];
    int     page;
    int     col;

    int     on;          /* 0xAE / 0xAF */
    int     contrast;    /* 0x81 */
    int     addrMode;    /* 0x20: 0=水平 1=垂直 2=页 */
    int     startLine;   /* 0x40-0x7F */
    int     segRemap;    /* 0xA0 / 0xA1 */
    int     comRemap;    /* 0xC0 / 0xC8 */
    int     inverse;     /* 0xA6 / 0xA7 */
    int     entireOn;    /* 0xA4 / 0xA5 */
    int     mux;         /* 0xA8 */
    int     offset;      /* 0xD3 */
    int     chargePump;  /* 0x8D */

    /* 命令参数是跨事务的：0xD5 和它的参数 0x50 可能落在两笔事务里，
     * 面板内部会把还没收满参数的命令挂着等下一个字节。 */
    int     argLeft;
    int     pendingCmd;

    /* 统计 */
    uint32_t segs;
    uint32_t dataBytes;
    uint32_t cmdBytes;
} pm_t;

/* 复位成上电状态（GRAM 清空、页 0 列 0、开显示） */
void pm_reset(pm_t *pm);

/* 回放一段 [len][bytes] 段流，返回段数。列 0 就是 PCM 的"打开文件"。
 * 一次文件可能有多帧（WTRACE 里是一整场走查），调用方可以分段喂。 */
int  pm_feed(pm_t *pm, const uint8_t *raw, int n);

/* 面板第 (x,y) 个像素**实际显示**什么（计入起始行 / COM / 段重映射 / 反显） */
int  pm_pixel(const pm_t *pm, int x, int y);

/* 原始 GRAM 位，不做任何重映射 —— 对拍用这个 */
int  pm_gram_bit(const pm_t *pm, int col, int row);

/* 板上 sh1107_page_bytes 的逆运算：面板坐标 → 逻辑坐标。
 * 和 host_sh1107.c 的四个角度映射必须完全一致。 */
void pm_to_logical(int col, int row, int rot, int *lx, int *ly);

/* 把当前 GRAM 按 rot 转成逻辑帧（128x16 页格式），供与板上帧缓冲逐字节比 */
void pm_to_logical_frame(const pm_t *pm, int rot, uint8_t *out_fb);

#ifdef __cplusplus
}
#endif

#endif /* PANEL_MODEL_H */
