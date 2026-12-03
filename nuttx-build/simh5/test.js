#!/usr/bin/env node
/* test.js - 从 index.html 里把面板模型抽出来，用真实 WTRACE 数据跑一遍。
 *
 * 目的不是测 UI，而是证明「浏览器里那份 SH1107 解析」和固件的字节流
 * 是同一个意思：把 WTRACE 喂进 index.html 的 Panel，渲染成位图，
 * 再和 walkout/WSHOTnn.txt（固件自己算的逻辑帧）逐点比。
 *
 * 用法： node simh5/test.js
 */
"use strict";
const fs = require("fs");
const path = require("path");
const vm = require("vm");

const HERE = __dirname;
const WALK = path.join(path.dirname(HERE), "walkout");

/* ---- 把 index.html 的 <script> 抠出来 ---- */
const html = fs.readFileSync(path.join(HERE, "index.html"), "utf8");
const m = html.match(/<script>([\s\S]*?)<\/script>/);
if (!m) { console.error("no <script> in index.html"); process.exit(2); }
let src = m[1];

/* 只取到 "面板模型" 那部分之前 —— 后面的代码全是 DOM 操作，node 里没有。
 * 所以切成两段：模型段照抄，渲染各自实现。 */
const cut = src.indexOf("/* ============================================================ 渲染 */");
if (cut < 0) { console.error("marker not found"); process.exit(2); }
const modelSrc = src.slice(0, cut);

const sandbox = {};
vm.createContext(sandbox);
vm.runInContext(modelSrc + "\n;this.Panel = Panel; this.panelToLogical = panelToLogical;",
                sandbox);
const Panel = sandbox.Panel;
const panelToLogical = sandbox.panelToLogical;
if (!Panel || !panelToLogical) {
  console.error("Panel / panelToLogical not exported (index.html layout changed?)");
  process.exit(2);
}

/* ---- 和 index.html 里 panelToLogical 同一份代码（从 model 段抠出来的） ---- */

function loadAscii(p) {
  const rows = fs.readFileSync(p, "utf8").split(/\r?\n/).filter(l => l.length);
  return rows;
}

function feedFile(p, panel) {
  const b = new Uint8Array(fs.readFileSync(p));
  return panel.feed(b);
}

/* 走查日志里的角度 -> 截图序号 */
function rotShots() {
  const log = fs.readFileSync(path.join(WALK, "WALKLOG"), "utf8").split(/\r?\n/);
  const notes = { "rot90 screenshot": 90, "rot180 screenshot": 180,
                  "rot270 screenshot": 270, "rot0 screenshot again": 0 };
  const want = {};
  let pending = null;
  for (const line of log) {
    const body = line.trim();
    for (const k of Object.keys(notes)) {
      if (body.includes(" " + k + " ") || body.startsWith(k + " ")) pending = notes[k];
    }
    if (pending !== null && body.includes(" shot ") && body.includes(" -> ")) {
      want[pending] = parseInt(body.split(" shot ")[1].split(" -> ")[0], 10);
      pending = null;
    }
  }
  return want;
}

/* ============================================================ 自动载入通道
 *
 * 浏览器里的 autoLoad() 走 walkout.json + fetch('walkout/<rel>')，这条链路
 * 只有起服务才走得到，没法用静态检查覆盖。这里用 node 的内置 fetch 把
 * 同样的 URL 序列打一遍 —— 服务没起就跳过。
 */
async function checkServer() {
  const base = process.env.SIM_BASE || "http://127.0.0.1:8765";
  let list;
  try {
    const r = await fetch(base + "/walkout.json");
    if (!r.ok) throw new Error("HTTP " + r.status);
    list = await r.json();
  } catch (e) {
    console.log("\n[skip] serve.py not running at " + base + " (" + e.message + ")");
    return true;
  }

  const bins = list.filter(n => /\.bin$/i.test(n));
  const txts = list.filter(n => /\.txt$/i.test(n));
  let bad = 0;
  for (const rel of [bins[0], txts[0]].filter(Boolean)) {
    const url = base + "/walkout/" + encodeURIComponent(rel);
    const r = await fetch(url);
    const b = new Uint8Array(await r.arrayBuffer());
    const ok = r.ok && b.length > 0 && b.length === (await (await fetch(url)).arrayBuffer()).byteLength;
    console.log(`[auto] ${rel} -> ${r.status} ${b.length} B ${ok ? "ok" : "BAD"}`);
    if (!ok) bad++;
  }
  console.log(`[auto] ${bins.length} bin, ${txts.length} txt listed`);
  return bad === 0;
}

/* ---- 主流程 ---- */
async function main() {
  let fails = 0;
  const want = rotShots();
  if (Object.keys(want).length < 4) {
    console.error("could not locate the four rotation shots in WALKLOG");
    process.exit(2);
  }

  const refShot = want[0];
  const ref = loadAscii(path.join(WALK, `WSHOT${String(refShot).padStart(2, "0")}.txt`));

  console.log("reference frame: WSHOT" + String(refShot).padStart(2, "0") + " (rot 0)");

  for (const rot of [90, 180, 270, 0]) {
    const n = want[rot];
    const tracePath = path.join(WALK, "trace", `WTRACE${String(n).padStart(2, "0")}.BIN`);
    const panel = new Panel();
    const segs = feedFile(tracePath, panel);

    let diff = 0, outside = 0;
    const marks = [];
    for (let row = 0; row < 128; row++) {
      for (let col = 0; col < 128; col++) {
        const [lx, ly] = panelToLogical(col, row, rot);
        const a = panel.gramBit(col, row);
        const b = ref[ly] && ref[ly][lx] === "#" ? 1 : 0;
        if (a !== b) {
          diff++;
          /* 选项数值那一格随时间变化，不算转置错误 */
          const inCell = ly >= 78 && lx >= 92;
          if (!inCell) { outside++; marks.push([col, row]); }
        }
      }
    }

    const ok = outside === 0;
    if (!ok) fails++;
    const pad = (v, n) => String(v).padStart(n);
    console.log(
      `rot ${pad(rot, 3)}  shot ${pad(n, 2)}  ${pad(segs, 3)} segs  ` +
      `${pad(fs.statSync(tracePath).size, 5)} B  ` +
      `diff ${pad(diff, 4)}  outside-value-cell ${pad(outside, 3)}  -> ` +
      (ok ? "ok" : "MISMATCH  first few: " +
        marks.slice(0, 5).map(p => p.join(",")).join(" ")));
  }

  console.log(fails ? `\nFAILED (${fails})` : "\nall four angles match");

  const srvOk = await checkServer();
  /* 不要用 process.exit()：Windows 上 node 的 fetch 还挂着 keep-alive 句柄，
   * 硬退会撞 libuv 的 UV_HANDLE_CLOSING 断言并以 127 退出，把 PASS 变成假失败。 */
  process.exitCode = (fails || !srvOk) ? 1 : 0;
}

main().catch(e => { console.error(e); process.exit(2); });
