#!/usr/bin/env node
/* keys_js.js - 从 index.html 里抠出 Keys 类，跑和 keys_ref 完全相同的
 * 电平时间线，输出同样格式的事件行。两份输出 diff 为空才算移植正确。
 *
 * 抠的是"const KEY = {" 到 "const keys = new Keys(true);" 之间的文本，
 * 只包含常数表和 Keys 类，不碰 DOM 那部分，所以 node 里能直接跑。
 */
"use strict";
const fs = require("fs");
const path = require("path");
const vm = require("vm");

const html = fs.readFileSync(path.join(__dirname, "..", "index.html"), "utf8");
const m = html.match(/<script>([\s\S]*?)<\/script>/);
if (!m) { console.error("no <script>"); process.exit(2); }
const src = m[1];

const a = src.indexOf("const KEY = {");
const b = src.indexOf("const keys = new Keys(true);");
if (a < 0 || b < 0) { console.error("Keys block not found in index.html"); process.exit(2); }
const block = src.slice(a, b);

const sandbox = {};
vm.createContext(sandbox);
vm.runInContext(block + "\n;this.Keys = Keys; this.KEY = KEY;", sandbox);
const { Keys, KEY } = sandbox;

const NAME = ["PREV", "NEXT", "OK", "BACK"];

const seq = fs.readFileSync(0, "utf8").split(/\r?\n/).filter(Boolean);
const keys = new Keys(true);
const out = [];
for (const line of seq) {
  const [ts, ms] = line.split(/\s+/);
  const evs = keys.scan(+ms, +ts);
  for (const e of evs) out.push(`${ts} ${NAME[e.key]} ${e.kind}`);
}
process.stdout.write(out.join("\n") + (out.length ? "\n" : ""));
