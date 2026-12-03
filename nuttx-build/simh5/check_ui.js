#!/usr/bin/env node
/* check_ui.js - 用 CDP 在真浏览器里跑一遍界面，把关键 DOM 状态读回来。
 *
 * 为什么要它：simh5/test.js 验证的是"面板模型 + 服务端通道"，不碰 DOM。
 * 但界面最容易坏的地方恰恰在 DOM 那一层（元素 id 改了、事件没绑上、
 * autoLoad 抛异常）。headless 截图看不出来，--dump-dom 在 Edge 上稳定
 * 返回 0 字节，所以直接走 DevTools 协议求值。
 *
 *   node simh5/check_ui.js
 *   EDGE="C:/Program Files/Edge/msedge.exe" node simh5/check_ui.js
 */
"use strict";
const { spawn } = require("child_process");
const fs = require("fs");
const os = require("os");
const path = require("path");

const EDGE = process.env.EDGE || "C:/Program Files/Edge/msedge.exe";
const URL_BASE = process.env.SIM_BASE || "http://127.0.0.1:8765";

const sleep = ms => new Promise(r => setTimeout(r, ms));

async function getJson(url) {
  const r = await fetch(url);
  return r.json();
}

/* 端口必须每次现找。写死 9333 会踩一个很阴的坑：上一次没退干净的 Edge
 * 还在监听 9333，新进程绑不上，于是 CDP 连到了**旧页面** —— 旧页面里
 * 复选框可能已经被上一轮点过了，读回来的状态就驴唇不对马嘴
 * （"只显示命令段"这一项当场翻车，272 行而不是 16 行）。 */
function freePort() {
  return new Promise((res, rej) => {
    const srv = require("net").createServer();
    srv.once("error", rej);
    srv.listen(0, "127.0.0.1", () => {
      const p = srv.address().port;
      srv.close(() => res(p));
    });
  });
}

async function main() {
  const profile = fs.mkdtempSync(path.join(os.tmpdir(), "edge-cdp-"));
  const PORT = await freePort();
  /* 唯一标记：只认 URL 里带这个 nonce 的 target，进一步排除连错实例 */
  const nonce = "cdp" + Date.now().toString(36);
  const pageUrl = URL_BASE + "/?probe=" + nonce;

  const args = [
    "--headless=new", "--disable-gpu", "--no-sandbox", "--no-first-run",
    "--disable-extensions", "--disable-features=Translate",
    "--remote-debugging-port=" + PORT,
    "--user-data-dir=" + profile,
    "--window-size=1400,900",
    pageUrl,
  ];
  const child = spawn(EDGE, args, { stdio: "ignore" });

  let page = null;
  for (let i = 0; i < 40 && !page; i++) {
    await sleep(250);
    try {
      const targets = await getJson(`http://127.0.0.1:${PORT}/json/list`);
      page = targets.find(t => t.type === "page" &&
                               t.webSocketDebuggerUrl &&
                               t.url.includes(nonce));
    } catch (e) { /* 还没起来 */ }
  }
  if (!page) {
    child.kill();
    throw new Error("devtools never came up on port " + PORT);
  }

  const ws = new WebSocket(page.webSocketDebuggerUrl);
  await new Promise((res, rej) => {
    ws.onopen = res;
    ws.onerror = () => rej(new Error("ws error"));
  });

  let id = 0;
  const pending = new Map();
  ws.onmessage = ev => {
    const msg = JSON.parse(ev.data);
    if (msg.id && pending.has(msg.id)) {
      const { res, rej } = pending.get(msg.id);
      pending.delete(msg.id);
      msg.error ? rej(new Error(msg.error.message)) : res(msg.result);
    }
  };
  const send = (method, params = {}) => new Promise((res, rej) => {
    const n = ++id;
    pending.set(n, { res, rej });
    ws.send(JSON.stringify({ id: n, method, params }));
  });

  const evalJs = async expr => {
    const r = await send("Runtime.evaluate", {
      expression: expr, returnByValue: true, awaitPromise: true,
    });
    if (r.exceptionDetails) {
      throw new Error("page threw: " +
        (r.exceptionDetails.exception?.description || r.exceptionDetails.text));
    }
    return r.result.value;
  };

  await send("Runtime.enable");
  await send("Page.enable");

  /* 等 autoLoad 把证据拉完（24 个 BIN + 29 个 txt，本地很快） */
  let ready = false;
  for (let i = 0; i < 60; i++) {
    await sleep(250);
    try {
      ready = await evalJs("document.querySelectorAll('#fileList .f').length > 0");
      if (ready) break;
    } catch (e) { /* 页面还在跳 */ }
  }

  const probe = await evalJs(`(() => {
    const files = [...document.querySelectorAll('#fileList .f span.n')].map(e => e.textContent);
    return {
      files: files.slice(0, 3),
      fileCount: files.length,
      badge: document.getElementById('badge').textContent,
      canvas: [document.getElementById('cv').width, document.getElementById('cv').height],
      lit: (() => {
        const c = document.getElementById('cv');
        const d = c.getContext('2d').getImageData(0, 0, c.width, c.height).data;
        let n = 0;
        for (let i = 0; i < d.length; i += 4) if (d[i] > 120) n++;
        return n;
      })(),
      statRows: document.querySelectorAll('#statTbl tr').length,
      statFirst: [...document.querySelectorAll('#statTbl tr')]
        .slice(0, 3).map(tr => tr.textContent.replace(/\\s+/g, ' ').trim()),
    };
  })()`);

  /* 对拍要拿"同一帧"的 BIN 和 WSHOT 比：参考默认挑 WSHOT20（rot0 拍的），
   * 所以只有 WTRACE20 配 0 度、WTRACE14 配 90 度才是真能对上的组合。
   * 第一版直接拿 WTRACE00 配 WSHOT20，比的是两张不同界面，"不一致"
   * 毫无意义 —— 这也是为什么这里必须先点名选帧。 */
  const pickFrame = n => evalJs(`(() => {
    const want = '${n}';
    const els = [...document.querySelectorAll('#fileList .f')];
    const names = els.map(e => e.querySelector('span.n').textContent);
    const i = names.indexOf(want);
    if (i >= 0) els[i].click();
    return { picked: names[i] || null, badge: document.getElementById('badge').textContent };
  })()`);

  const runDiff = rot => evalJs(`(() => {
    document.getElementById('sRot').value = '${rot}';
    document.getElementById('bDiff').click();
    return document.getElementById('diffOut').textContent.replace(/\\s+/g, ' ').trim();
  })()`);

  const pick20 = await pickFrame("WTRACE20.BIN");
  const diffRot0 = await runDiff(0);          // 0 度帧 vs 0 度参考 → 必须一致
  const diffWrong = await runDiff(90);        // 0 度帧当 90 度比 → 必须不一致

  const pick14 = await pickFrame("WTRACE14.BIN");
  const diffRot90 = await runDiff(90);        // 90 度帧 vs 0 度参考 → 必须一致

  /* 命令流 tab：默认勾了"只显示命令段"，一帧里正好 16 条定位命令 */
  const cmds = await evalJs(`(() => {
    const t = [...document.querySelectorAll('.tabs div')].find(d => d.dataset.tab === 'cmds');
    t.click();
    const onlyCmd = document.getElementById('cmds').textContent.split('\\n').length;
    document.getElementById('cOnlyCmd').checked = false;
    document.getElementById('cOnlyCmd').dispatchEvent(new Event('change'));
    const all = document.getElementById('cmds').textContent.split('\\n').length;
    return { onlyCmd, all };
  })()`);

  /* 回到第一帧、切到状态页，再截一张整体的图留档。
   * headless 的 --screenshot 在虚拟时间预算下抓到的常常是 autoLoad
   * 还没跑完的空页面，所以截图必须走 CDP，在求值之后抓。 */
  await evalJs(`(() => {
    const els = [...document.querySelectorAll('#fileList .f')];
    if (els[0]) els[0].click();
    document.getElementById('cGrid').checked = false;
    document.getElementById('cGrid').dispatchEvent(new Event('change'));
    return true;
  })()`);
  await sleep(300);

  const shotDir = path.join(__dirname, "..", "tmp");
  fs.mkdirSync(shotDir, { recursive: true });
  const shotPath = path.join(shotDir, "simh5-shot.png");
  const cap = await send("Page.captureScreenshot", { format: "png" });
  fs.writeFileSync(shotPath, Buffer.from(cap.data, "base64"));

  ws.close();
  child.kill();

  let bad = 0;
  const check = (name, ok, detail) => {
    console.log(`${ok ? "  ok  " : " FAIL "} ${name}: ${detail}`);
    if (!ok) bad++;
  };

  console.log("== browser ==");
  check("autoload", probe.fileCount > 0,
        probe.fileCount + " frames, first " + JSON.stringify(probe.files));
  check("canvas", probe.canvas[0] === 384 && probe.canvas[1] === 384,
        probe.canvas.join("x"));
  check("rendered", probe.lit > 500, probe.lit + " lit pixels on canvas");
  check("stats", probe.statRows >= 12, probe.statRows + " rows, " +
        JSON.stringify(probe.statFirst[0] || ""));
  check("frame pick", pick20.picked === "WTRACE20.BIN", pick20.badge);
  check("diff rot0 vs rot0 shot", !/不一致/.test(diffRot0), diffRot0);
  check("diff 90 on a rot0 frame", /不一致/.test(diffWrong), diffWrong);
  check("diff rot90 vs rot0 shot", !/不一致/.test(diffRot90),
        pick14.badge + " | " + diffRot90);
  check("cmd log", cmds.onlyCmd === 16 && cmds.all === 272,
        cmds.onlyCmd + " cmd-only lines, " + cmds.all + " with data");
  console.log("  screenshot -> " + shotPath);

  console.log(bad ? `\nFAILED (${bad})` : "\nUI OK");
  process.exitCode = bad ? 1 : 0;
}

main().catch(e => { console.error(e.message || e); process.exitCode = 2; });
