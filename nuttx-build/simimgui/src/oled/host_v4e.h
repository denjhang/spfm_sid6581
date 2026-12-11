/* host_v4e.h - PSID/RSID v4E（版本字节 0x4E）在内存里改成官方 v5
 *
 * ## 为什么需要它
 *
 * 曲库里 `_Exotic SID Tunes Collection` 那 10 个文件是 Jürgen Wothke
 * （WebSid）自创的 "SID file format+"，版本字节写 0x4E（ASCII 'N'）。
 * 它解决了官方格式只能硬编码 2SID/3SID 的问题，芯片数任意，还能描述
 * 每块芯片接哪个输出声道。
 *
 * 但我们的播放引擎是 libsidplayfp。3.2.0 的 `PSID::tryLoad()` 里
 *
 *     switch (pHeader.version) { case 1: ... case 5: ... default: throw }
 *
 * 只认 1..5，碰到 0x4E 直接 `Unsupported PSID version`。上游没有、也不
 * 打算有这个格式（sidv4e.txt 自己写着 "This is not an official HVSC
 * format but a 'proprietary' modification"）。
 *
 * 所以问题不是"格式要转换"，是**引擎缺一块能力**。三条路里选的是第二条：
 *
 *   1. 离线转成 .sid 文件落盘   -- 在用户曲库里多出一份文件，脏
 *   2. 加载时在内存里转         -- 这里，盘上一个字节都不动
 *   3. 给 libsidplayfp 打补丁   -- 库分叉，上游一更新就要重打
 *
 * ## 规则的出处（一条都不是我发明的）
 *
 *   v4E 头布局   deepsid_denjhang/web/sidv4e.txt（Wothke 的原始文档）
 *   v5 头布局    libsidplayfp-3.2.0/src/sidtune/PSID.cpp:tryLoad()
 *   v5 基址生成  PSID.cpp:generateSidAddresses() 的 steps[7][2]
 *
 * ## 两个必须注意的差异
 *
 * 1. **v4E 的 bit6 不是 v5 的 bit6。**
 *    v4E：bit6 = 主芯片输出声道（0/1）。
 *    v5 ：bits6-7 = PSID_PANLAYOUT，bits8-9 = PSID_PANMODE。
 *    原样搬过去会把"主芯片在右声道"读成"声像布局 = LCR"。
 *    所以转换时 bits6-9 必须先清零再按 v4E 的声道分布重写。
 *
 * 2. **v5 全曲只认一个型号。**
 *    v5 分支里是 `info->m_sidModels.assign(sids, model)` —— 所有芯片强制
 *    用主芯片的型号。v4E 允许每块单独写。实测这 10 个文件的扩展芯片
 *    model 位全是 0（= 继承主芯片），完全兼容；真有混型号的文件时只能
 *    取主芯片型号，会在 err 里留一行说明。
 */
#ifndef HOST_V4E_H
#define HOST_V4E_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 这段内存是不是 v4E。只看魔数和版本字，不解引用别的东西。 */
int host_v4e_is(const uint8_t *data, size_t len);

/* 把 v4E 缓冲区改成 v5。
 *
 * 成功返回 0，`*out` 是 malloc 出来的新缓冲区（调用方 free），
 * `*outlen` 是它的字节数。失败返回 -1，`err` 里写原因。
 *
 * 纯函数：不读盘、不写盘、不动全局状态。 */
int host_v4e_to_v5(const uint8_t *in, size_t inlen,
                   uint8_t **out, size_t *outlen,
                   char *err, size_t errlen);

#ifdef __cplusplus
}
#endif

#endif /* HOST_V4E_H */
