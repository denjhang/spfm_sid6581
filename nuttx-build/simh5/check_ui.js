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

  /* ---- M0：收起面板 + 自动缩放 ----
   * 判据是文档里那句"窗口缩到 600 px 宽，画面仍然完整且最大"。
   * 完整性用 overflow 判（#stage 是 overflow:hidden，溢出=画面被切），
   * "最大"用 bezel 是否填满舞台高度判（差一档缩放就会多出 128px 的空白）。 */
  const layout = async (w, h) => {
    await send("Emulation.setDeviceMetricsOverride", {
      width: w, height: h, deviceScaleFactor: 1, mobile: false,
    });
    await sleep(250);
    return evalJs(`(() => {
      const st = document.getElementById('stage');
      const bz = document.getElementById('bezel').getBoundingClientRect();
      const sr = st.getBoundingClientRect();
      return {
        cv: document.getElementById('cv').width,
        overflowX: Math.round(bz.right - sr.right),
        overflowY: Math.round(bz.bottom - sr.bottom),
        slackY: Math.round(sr.bottom - bz.bottom),
        sideOff: document.body.classList.contains('side-off'),
      };
    })()`);
  };

  const wideOpen = await layout(1400, 900);
  await evalJs("document.getElementById('bSide').click()");
  const wideOff = await layout(1400, 900);
  await evalJs("document.getElementById('bSide').click()");
  const narrowOn = await layout(600, 800);
  const narrowOnOpen = await evalJs("document.getElementById('bSide').click()");
  await evalJs("document.getElementById('bSide').click()");
  await evalJs("document.getElementById('bSide').click()");
  const narrowOff = await layout(600, 800);
  await evalJs("document.getElementById('bSide').click()");
  const narrowBack = await layout(600, 800);
  await send("Emulation.clearDeviceMetricsOverride");

  /* ---- 拖拽调宽 ----
   * 真的用 pointer 事件拖分隔条，然后读 CSS 变量 + aside 实际宽度 + canvas。
   * 只断言"变量变了"是不够的：aside 用的是 flex-basis，如果 CSS 没跟上，
   * 变量改了而布局不变，那还是坏的。 */
  await send("Emulation.setDeviceMetricsOverride", {
    /* 高度给到 1200：1400x900 时**高度**才是那个"放不下的方向"，
     * 面板宽窄变化根本影响不到 canvas（都是 768）—— 断言写在那个尺寸上
     * 永远绿，等于没验。1200 高时高度能容下 8 倍，宽度重新成为瓶颈。 */
    width: 1400, height: 1200, deviceScaleFactor: 1, mobile: false,
  });
  await sleep(200);
  /* 拖拽语义是"位移量"：手指往左移 190px 面板就宽 190px。
   * 所以目标位置必须从"当前起点 + 宽度差"算，不能拿 window.innerWidth 当锚
   * —— 后者隐含"分隔条正中心恰好等于 窗口宽-面板宽"，实际差着滚动条和半个条
   * （第一次改完立刻撞上：想拖 520，量出来 514）。 */
  const dragAside = async (targetW) => evalJs(`(async () => {
    const sp = document.getElementById('splitter');
    const r = sp.getBoundingClientRect();
    const x0 = r.left + r.width / 2, y = r.top + 40;
    const w0 = Math.round(document.querySelector('aside').getBoundingClientRect().width);
    const x1 = x0 + (w0 - ${targetW});
    sp.dispatchEvent(new PointerEvent('pointerdown', {pointerId:1,clientX:x0,clientY:y,bubbles:true}));
    /* 按 8px 插值但**保证最后一定落在 x1**：用 n 步等分，不能写
     * "x !== x1; x += 8"，步长跨过目标就死循环（第一次跑就卡在这）。 */
    const steps = 12;
    for (let i = 1; i <= steps; i++) {
      const x = x0 + (x1 - x0) * i / steps;
      sp.dispatchEvent(new PointerEvent('pointermove', {pointerId:1,clientX:x,clientY:y,bubbles:true}));
    }
    sp.dispatchEvent(new PointerEvent('pointerup', {pointerId:1,clientX:x1,clientY:y,bubbles:true}));
    await new Promise(r => requestAnimationFrame(r));
    const a = document.querySelector('aside').getBoundingClientRect();
    const st = document.getElementById('stage').getBoundingClientRect();
    return {
      varW: getComputedStyle(document.documentElement).getPropertyValue('--aside-w').trim(),
      asideW: Math.round(a.width),
      stageW: Math.round(st.width),
      cv: document.getElementById('cv').width,
    };
  })()`);

  const minW = await evalJs("MIN_W");
  const dragWide = await dragAside(520);
  const dragMin = await dragAside(60);        // 想拖到 60 → 必须被夹到 MIN_W
  const dragMax = await dragAside(5000);      // 想拖到 5000(负数目标) → 夹到上限
  await evalJs("document.getElementById('splitter').dispatchEvent(new MouseEvent('dblclick',{bubbles:true}))");
  await sleep(120);
  const afterDbl = await evalJs(`({
    asideW: Math.round(document.querySelector('aside').getBoundingClientRect().width),
    cv: document.getElementById('cv').width,
  })`);
  await send("Emulation.clearDeviceMetricsOverride");
  await sleep(150);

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

  let bad = 0;  const check = (name, ok, detail) => {
    console.log(`${ok ? "  ok  " : " FAIL "} ${name}: ${detail}`);
    if (!ok) bad++;
  };

  console.log("== browser ==");
  check("autoload", probe.fileCount > 0,
        probe.fileCount + " frames, first " + JSON.stringify(probe.files));
  /* canvas 边长由自动缩放决定，不再是固定 384。能断言的是：正方形、
   * 128 的整数倍、在 1..8 倍范围内。 */
  check("canvas is N x 128", probe.canvas[0] === probe.canvas[1] &&
        probe.canvas[0] % 128 === 0 && probe.canvas[0] >= 128 && probe.canvas[0] <= 1024,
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

  console.log("== layout (M0) ==");
  const fits = r => r.overflowX <= 0 && r.overflowY <= 0;
  /* 「最大」的判据：再加一档（+128px）就会溢出。只看「收起后变大」是错的 ——
   * 窗口窄到 760px 以下时 aside 变成覆盖层（媒体查询），舞台宽度本来就已经
   * 通吃，收起与否 cv 相同。所以正确的不变量是「8 个方向都不能再大」：
   * 只要 slack 小于 PANEL，就说明已经取到能放下的最大整数倍。 */
  const maximal = r => r.slackY < 128 && r.overflowX <= 0;

  check("1400 wide, side open fits", fits(wideOpen), JSON.stringify(wideOpen));
  check("1400 wide, side off fits", fits(wideOff), JSON.stringify(wideOff));
  check("1400 side off is maximal", maximal(wideOff), "slackY = " + wideOff.slackY);
  check("600 wide, side open fits", fits(narrowOn), JSON.stringify(narrowOn));
  check("600 wide, side off fits", fits(narrowOff), JSON.stringify(narrowOff));
  /* 600px 宽是文档里的硬判据：画面完整（不溢出）且最大（slack < 128） */
  check("600 wide side off maximal", maximal(narrowOff),
        `${narrowOff.cv}px canvas, slackY ${narrowOff.slackY}`);
  check("600 wide side off not smaller than open", narrowOff.cv >= narrowOn.cv,
        `${narrowOn.cv} -> ${narrowOff.cv}`);
  check("side off hides aside", narrowOff.sideOff, "side-off class present");
  check("side restored to same width", narrowBack.cv === narrowOn.cv,
        `${narrowOn.cv} -> ${narrowBack.cv}`);

  console.log("== splitter ==");
  /* 拖拽必须同时改动：CSS 变量、aside 实际宽度、canvas 缩放。
   * 只断言"变量变了"不够 —— aside 用 flex-basis，CSS 没跟上时变量改了
   * 而布局不变，那还是坏的；所以三条一起看。 */
  check("drag to 520px", Math.abs(dragWide.asideW - 520) <= 1, JSON.stringify(dragWide));
  check("drag var matches box", dragWide.varW === dragWide.asideW + "px", dragWide.varW);
  /* 面板越窄，舞台越宽，画面能放下的档越大。1400x1200 下：
   * 面板 520 → 舞台 874 → 6 倍(768)；面板 330 → 舞台 1064 → 7 倍(896)；
   * 面板 180 → 舞台 1214 → 8 倍(1024，上限)。所以"变窄 → 变大"必须成立，
   * 反过来也成立 —— 这条同时验了 ResizeObserver 和 fitCanvas 都还在跑。 */
  check("narrower panel -> bigger canvas", afterDbl.cv > dragWide.cv && dragMin.cv > afterDbl.cv,
        `520px->${dragWide.cv}px, 330px->${afterDbl.cv}px, ${minW}px->${dragMin.cv}px`);
  /* 夹边界：拖到 60 应被夹到 180；拖到负数应被夹到上限且舞台留够 */
  /* MIN_W 是 index.html 里的常量（160），上面已经从页面读出来了，别在这里抄一份 */
  check("drag clamps to MIN_W", dragMin.asideW === minW, `aside ${dragMin.asideW}, MIN_W ${minW}`);
  check("drag clamps to max, stage keeps 400",
        dragMax.asideW <= 760 && dragMax.stageW >= 400,
        `aside ${dragMax.asideW}, stage ${dragMax.stageW}`);
  check("dblclick restores 330", afterDbl.asideW === 330, JSON.stringify(afterDbl));

  /* 面板拖到最窄时，标签不能被压成一团，内容也不能横向溢出 */
  const narrowTabs = await evalJs(`(() => {
    document.documentElement.style.setProperty('--aside-w', MIN_W + 'px');
    /* 必须先切回「帧列表」—— 前面测命令流时切到了 cmds，那一页是非活动的
     * display:none，量出来的高度全是 0（第一次跑就是这么假绿的）。 */
    [...document.querySelectorAll('.tabs div')]
      .find(d => d.dataset.tab === 'files').click();
    const t = document.querySelector('.tabs');
    const kids = [...t.children].map(c => c.getBoundingClientRect().width);
    const body = document.querySelector('aside .body');
    const rows = [...document.querySelectorAll('#pFiles .row')];
    return {
      minTab: Math.round(Math.min(...kids)),
      scrollable: t.scrollWidth > t.clientWidth + 1,
      bodyOverflow: body.scrollWidth - body.clientWidth,
      rowsWrapped: rows.map(r => Math.round(r.getBoundingClientRect().height)),
    };
  })()`);
  check("tabs keep readable width at 160px", narrowTabs.minTab >= 40,
        "min tab " + narrowTabs.minTab + "px, scrollable " + narrowTabs.scrollable);
  check("body has no horizontal overflow", narrowTabs.bodyOverflow <= 1,
        narrowTabs.bodyOverflow + "px overflow");
  check("toolbar row wraps at narrow width", narrowTabs.rowsWrapped.some(h => h > 30),
        "row heights " + JSON.stringify(narrowTabs.rowsWrapped));
  await evalJs("document.documentElement.style.setProperty('--aside-w','330px')");

  /* ---- 真鼠标：抓"拖不动"这类只有真事件才暴露的 bug ----
   * 上面那组 dragAside 是合成的 PointerEvent，它绕过了 setPointerCapture、
   * 命中测试和 button 的 pointer-events。用户报"分割线拖不动"就是被
   * `if (e.target.id === 'bSide') return` 挡掉的 —— 那条只在真鼠标按在
   * 正中胶囊上时才触发，合成事件不会经过这段分支，所以之前全绿。
   * 这里用 Input.dispatchMouseEvent 真按真放。 */
  const mouse = async (type, x, y, buttons = 0, clickCount = 0) =>
    send("Input.dispatchMouseEvent", {
      type, x: Math.round(x), y: Math.round(y), button: type === "mouseMoved" ? "none" : "left",
      buttons, clickCount,
    });
  const realDrag = async (pickY, dx) => {
    const g = await evalJs(`(() => {
      const sp = document.getElementById('splitter').getBoundingClientRect();
      const b = document.getElementById('bSide').getBoundingClientRect();
      return { cx: sp.left + sp.width / 2, top: sp.top, capTop: b.top, capBot: b.bottom,
               asideW: Math.round(document.querySelector('aside').getBoundingClientRect().width) };
    })()`);
    const y = pickY === "cap" ? (g.capTop + g.capBot) / 2 : g.top + 100;
    await mouse("mouseMoved", g.cx, y);
    await mouse("mousePressed", g.cx, y, 1, 1);
    for (let i = 1; i <= 8; i++) {
      await mouse("mouseMoved", g.cx + dx * i / 8, y, 1);
      await sleep(20);
    }
    await mouse("mouseReleased", g.cx + dx, y, 0, 1);
    await sleep(120);
    return {
      from: g.asideW,
      to: await evalJs("Math.round(document.querySelector('aside').getBoundingClientRect().width)"),
      sideOff: await evalJs("document.body.classList.contains('side-off')"),
    };
  };

  /* 真实故障回归：任何一个窗口尺寸下，"可拖范围"都不能是 0。
   * 这就是用户看到"永远 180px、纹丝不动"的根因 —— maxAsideW() 因为
   * 写死的 stageMin(400) 退化成等于 MIN_W，夹取函数把每次拖动都夹回同一点。 */
  const ranges = [];
  for (const w of [340, 400, 460, 520, 600, 700, 800, 1000, 1260, 1400]) {
    await send("Emulation.setDeviceMetricsOverride", { width: w, height: 800, deviceScaleFactor: 1, mobile: false });
    await sleep(180);
    const r = await evalJs(`({ min: MIN_W, max: maxAsideW(), wrapW: document.getElementById('wrap').clientWidth })`);
    ranges.push({ w, ...r, span: r.max - r.min });
  }
  const degenerate = ranges.filter(r => r.span < 40);
  check("width range is never degenerate (any viewport)", degenerate.length === 0,
        ranges.map(r => `${r.w}:${r.min}-${r.max}`).join(" "));

  /* 同样回归：在 520px 这种窄窗口里真拖，宽度必须真的变 */
  await send("Emulation.setDeviceMetricsOverride", { width: 520, height: 800, deviceScaleFactor: 1, mobile: false });
  await sleep(200);
  await evalJs("document.documentElement.style.setProperty('--aside-w','200px')");
  await sleep(80);
  const narrowDrag0 = await evalJs("Math.round(document.querySelector('aside').getBoundingClientRect().width)");
  await mouse("mouseMoved", 520 - 200, 200);
  await send("Input.dispatchMouseEvent", { type: "mousePressed", x: 320, y: 200, button: "left", buttons: 1, clickCount: 1 });
  for (let i = 1; i <= 5; i++) {
    await send("Input.dispatchMouseEvent", { type: "mouseMoved", x: 320 - i * 15, y: 200, button: "left", buttons: 1 });
    await sleep(25);
  }
  await send("Input.dispatchMouseEvent", { type: "mouseReleased", x: 245, y: 200, button: "left", buttons: 0, clickCount: 1 });
  await sleep(150);
  const narrowDrag1 = await evalJs("Math.round(document.querySelector('aside').getBoundingClientRect().width)");
  check("drag works in a 520px viewport", narrowDrag1 > narrowDrag0 + 40, `${narrowDrag0} -> ${narrowDrag1}`);
  await send("Emulation.clearDeviceMetricsOverride");
  await sleep(250);
  await evalJs("document.documentElement.style.setProperty('--aside-w','330px')");
  await sleep(100);

  /* 拖动结束后不能留着 resizing 标记（读数是常显的依据） */
  const stuck = await evalJs("document.body.classList.contains('resizing')");
  check("no stuck resizing state after drag", !stuck, "resizing = " + stuck);

  console.log("== splitter (real mouse) ==");
  const rOff = await realDrag("line", -120);
  check("drag on the line itself works", !rOff.sideOff && Math.abs(rOff.to - (rOff.from + 120)) <= 2,
        `${rOff.from} -> ${rOff.to}`);
  const rCap = await realDrag("cap", -100);
  check("drag starting ON the capsule resizes, not collapses",
        !rCap.sideOff && Math.abs(rCap.to - (rCap.from + 100)) <= 2,
        `${rCap.from} -> ${rCap.to}, sideOff ${rCap.sideOff}`);

  const capRect = await evalJs(`(() => {
    const b = document.getElementById('bSide').getBoundingClientRect();
    return { x: b.left + b.width / 2, y: b.top + b.height / 2 };
  })()`);
  await mouse("mouseMoved", capRect.x, capRect.y);
  await mouse("mousePressed", capRect.x, capRect.y, 1, 1);
  await sleep(20);
  await mouse("mouseReleased", capRect.x, capRect.y, 0, 1);
  await sleep(150);
  const clickedOff = await evalJs("document.body.classList.contains('side-off')");
  check("click the capsule collapses", clickedOff, "side-off = " + clickedOff);
  const capRect2 = await evalJs(`(() => {
    const b = document.getElementById('bSide').getBoundingClientRect();
    return { x: b.left + b.width / 2, y: b.top + b.height / 2 };
  })()`);
  await mouse("mouseMoved", capRect2.x, capRect2.y);
  await mouse("mousePressed", capRect2.x, capRect2.y, 1, 1);
  await sleep(20);
  await mouse("mouseReleased", capRect2.x, capRect2.y, 0, 1);
  await sleep(150);
  const clickedBack = await evalJs("document.body.classList.contains('side-off')");
  check("click again expands", !clickedBack, "side-off = " + clickedBack);
  await evalJs("document.documentElement.style.setProperty('--aside-w','330px')");

  console.log("  screenshot -> " + shotPath);

  /* ---- M0：按键电平 ---- 
   * 这是 "JS 不能发事件、必须发电平" 那条的唯一实测。
   * 三级判定全在 WASM/JS 侧按 now_ms 算，所以这里只按真实时间按住/松开，
   * 断言的是"按住时长 → 哪一级"，中间不注入任何事件。 */
  const key = (type, k) => evalJs(`(() => {
    window.dispatchEvent(new KeyboardEvent('${type}', {key:'${k}',bubbles:true}));
    return true;
  })()`);
  const isSideOff = () => evalJs("document.body.classList.contains('side-off')");
  const frameIdx = () => evalJs(`(() => {
    const els=[...document.querySelectorAll('#fileList .f')];
    return els.findIndex(e=>e.classList.contains('sel'));
  })()`);

  await evalJs("document.getElementById('fps').value='1'");

  // 1) ENTER 短按 150ms → OK PRESS。回放映射里 OK = 播放/暂停
  const playBefore = await evalJs("document.getElementById('bPlay').classList.contains('on')");
  await key("keydown", "Enter"); await sleep(150); await key("keyup", "Enter");
  await sleep(120);
  const playAfter = await evalJs("document.getElementById('bPlay').classList.contains('on')");
  if (playAfter) { await evalJs("document.getElementById('bPlay').click()"); }
  await sleep(50);

  // 2) ENTER 按住 700ms → BACK PRESS → 收起面板
  await key("keydown", "Enter"); await sleep(700); await key("keyup", "Enter");
  await sleep(120);
  const afterBack = await isSideOff();

  // 3) ENTER 按住 1400ms → HOME（回主页）。故意**保持上一步收起的状态**：
  //    HOME 的定义里有一条"展开面板"，从收起态起测，展开本身就是一个信号。
  await evalJs(`(() => { const els=[...document.querySelectorAll('#fileList .f')];
                  if (els[3]) els[3].click(); return true; })()`);
  await sleep(80);
  const idxBeforeLong = await frameIdx();
  const sideBeforeLong = await isSideOff();   // 上一步留下的 true（收起）

  await key("keydown", "Enter");
  await sleep(500);                            // 500ms：还没到 1200，什么都不该发生
  const midHoldSide = await isSideOff();
  const midHoldIdx = await frameIdx();
  await sleep(900);                            // 累计 1400ms：按住态就该回主页
  const duringLongSide = await isSideOff();
  const duringLongIdx = await frameIdx();
  await key("keyup", "Enter");
  await sleep(200);
  const afterLongIdx = await frameIdx();       // 松手不该再补一次

  // 4) 方向键 = 编码器 → 下一步
  const i0 = await frameIdx();
  await key("keydown", "ArrowRight"); await sleep(40); await key("keyup", "ArrowRight");
  await sleep(120);
  const i1 = await frameIdx();

  const tipShown = await evalJs("getComputedStyle(document.getElementById('wTip')).display");
  check("width tooltip hidden when not dragging", tipShown === "none", "display = " + tipShown);

  console.log("== keys (M0) ==");
  check("ENTER short = OK", playBefore !== playAfter,
        `playing ${playBefore} -> ${playAfter}`);
  check("ENTER 700ms = BACK (side off)", afterBack, "side-off = " + afterBack);
  /* 三级判定必须是互斥的：500ms 时状态完全不动（既没退级也没回主页），
   * 1400ms 时按住态就已经 HOME 了，松手不再补。 */
  check("ENTER 500ms: nothing fired", midHoldSide === sideBeforeLong,
        `side ${sideBeforeLong} -> ${midHoldSide}`);
  check("ENTER 500ms: frame not reset", midHoldIdx === idxBeforeLong,
        `idx ${idxBeforeLong} -> ${midHoldIdx}`);
  check("ENTER 1400ms fires HOME while held",
        !duringLongSide && duringLongIdx === 0 && sideBeforeLong,
        `side ${sideBeforeLong} -> ${duringLongSide}, idx ${idxBeforeLong} -> ${duringLongIdx}`);
  /* 松手不能再补一次 BACK：松开后状态必须保持不变 */
  check("release after HOME is a no-op", afterLongIdx === 0, "idx = " + afterLongIdx);
  check("ArrowRight steps one frame", i1 === (i0 + 1), `${i0} -> ${i1}`);

  ws.close();
  child.kill();

  console.log(bad ? `\nFAILED (${bad})` : "\nUI OK");
  process.exitCode = bad ? 1 : 0;
}

main().catch(e => { console.error(e.message || e); process.exitCode = 2; });
