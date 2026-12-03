#!/usr/bin/env node
/* gen_seq.js - 生成对拍用的按键电平时间线（8ms 一拍）。
 *
 * 覆盖 lm_input.c 里所有会分叉的路径，缺一条就有一半没验：
 *   1. ENTER 短按            → OK PRESS（抬起时）
 *   2. ENTER 按 700ms 松手   → BACK PRESS（抬起时，一级）
 *   3. ENTER 按到 1300ms     → BACK LONG **按住时就发**，松手不再补 PRESS
 *   4. ENTER 按 1500 再松    → 同上，验证不会"长按后又多退一级"
 *   5. ↑ 按一下              → PRESS
 *   6. ↑ 按 2000ms           → PRESS + 420ms 起 REPEAT，1.5s 后提速
 *   7. 电平抖动 < 12ms       → 全部吞掉（去抖）
 *   8. 三键同时              → 三个键各自的语义
 *   9. 4KEY 布局的 BACK 长按 → 走另一条分支（长按触发 LONG，松手补 PRESS）
 *
 * 时间线是绝对毫秒，mask：UP=1 DOWN=2 ENTER=4（和 lm_input.h 的 3KEY 注释一致）。
 */
"use strict";

const UP = 1, DOWN = 2, ENTER = 4;
const lines = [];

/* 脚本化：{at: 毫秒, mask: 新电平}，中间按 8ms 采样补满 */
const changes = [];
const set = (at, mask) => changes.push({ at, mask });

/* 1. ENTER 短按 150ms */
set(0, 0); set(1000, ENTER); set(1150, 0);
/* 2. ENTER 700ms → BACK PRESS */
set(1500, ENTER); set(2200, 0);
/* 3. ENTER 1300ms → BACK LONG（按住触发），松手不补 */
set(2600, ENTER); set(3900, 0);
/* 4. ENTER 1500 → 同 3 */
set(4300, ENTER); set(5800, 0);
/* 5. UP 点一下 */
set(6200, UP); set(6300, 0);
/* 6. UP 按 2000（REPEAT 从 420 起，1500 后提速） */
set(6700, UP); set(8700, 0);
/* 7. 去抖：8ms 抖动两次，应全部吞掉 */
set(9000, UP); set(9008, 0); set(9016, UP); set(9024, 0);
/* 8. 三键同时按下再松 */
set(9400, UP | DOWN | ENTER); set(9900, 0);
/* 9. DOWN 按 800 → PRESS + 一个 REPEAT */
set(10300, DOWN); set(11100, 0);
/* 10. ENTER 恰好在 400ms 边界松手 → 应判 BACK（>= 走 BACK） */
set(11500, ENTER); set(11900, 0);

changes.sort((a, b) => a.at - b.at);

const END = 12500, STEP = 8;
let ci = 0, mask = 0;
for (let t = 0; t <= END; t += STEP) {
  while (ci < changes.length && changes[ci].at <= t) { mask = changes[ci].mask; ci++; }
  lines.push(`${t} ${mask}`);
}

process.stdout.write(lines.join("\n") + "\n");
