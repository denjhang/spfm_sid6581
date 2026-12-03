# SH1107 I2C 屏幕 H5 模拟器

> 目录：`nuttx-build/simh5/`
> 输入：固件里 `sh1107_page.c` 录下的原始 I2C 事务流（`WTRACE*.BIN`）
> 输出：浏览器里一块 128×128 单色面板 + 寄存器状态 + 命令流 + 对拍结果

---

## 0. 一句话

**把固件真正写到总线上的字节重放一遍，在浏览器里还原出面板画面。**
解析全部在上位机做，固件只负责老实记录，所以它证明的是
「固件发对了」，而不是「固件认为自己画了什么」。

```bash
python nuttx-build/simh5/serve.py            # 起服务，默认 8765
# 浏览器打开 http://127.0.0.1:8765/
```

不想起服务也行：直接双击 `simh5/index.html`，把 `WTRACE*.BIN` 拖进去。

---

## 1. 为什么是"协议级重放"而不是"位图回放"

先看过三个现成的东西：

| 项目 | 做法 | 为什么不用 |
|---|---|---|
| ribasco/glcd-emulator | 把 u8g2 的绘制指令发到桌面 | 绑定 u8g2 API，不认裸 I2C 字节 |
| Lorandil/SSD1306Emulator | 一块 Pico 当 I2C 从机，解码后出 DVI | **原理最接近**，但要额外一块板子 |
| rm-hull/luma.emulator | 进程内伪显示设备 | 不解析总线协议，对我们没用 |

本方案照第二个的原理，把「Pico 当从机」换成「读固件录下的原始事务流」。
好处是不用第二块板子、可离线、可重复，而且验证强度一样：都只看总线上
到底出现了什么字节。

固件那侧的埋点很薄（`sh1107_page.c` 的 `trace_add()`）：
`ioctl(I2CIOC_TRANSFER)` **成功之后**才记，格式是

```
[len][ctrl][bytes ...]       每段 = 一次 I2C 写事务
     ctrl = 0x00  后面全是命令
     ctrl = 0x40  后面全是 GRAM 数据
```

失败的那段不记 —— 它没真正上总线，记下来是假的。

---

## 2. 界面

左：面板。右：五个页签。

| 页签 | 内容 |
|---|---|
| 帧列表 | `walkout/` 里所有 `WTRACE*.BIN`，点选切换；键盘 ←/→ 翻，空格播放 |
| 面板状态 | 17 项寄存器 + 计数（段数/数据字节/命令字节/点亮像素） |
| 命令流 | 每次事务一行；「只显示命令段」时一帧正好 16 行（16 个定位命令） |
| 对拍 | 面板像素 vs 固件自算的逻辑帧 `WSHOTnn.txt`，可选反旋转角度 |
| 说明 | 内置的协议速查 |

顶栏还能导出当前面板为 PNG、切缩放（2/3/4/6）、叠像素网格。

---

## 3. 解析器实现的两个坑

### 3.1 命令参数**跨事务**

固件 `sh1107_open()` 是这么发初始化命令的：

```c
for (i = 0; i < sizeof(g_init); i++)
  txn2(0x00, g_init[i]);        /* 一个字节一笔事务 */
```

所以 `0xd5` 和它的参数 `0x50` 落在**两笔不同的 I2C 事务**里。真面板内部
会把没收满参数的命令挂着等下一个字节，解析器必须跟着挂状态。

第一版没做这个，`0x50` 被当成「设显示起始行 16」，**整幅画面上移 16 行**。
修法是给 `Panel` 加 `argLeft` / `pendingCmd`：遇到需要参数的命令就置位，
下一个字节直接当参数吃掉，不参与命令分派。

```js
if (this.argLeft > 0) {
  this.argLeft--;
  this.applyArg(this.pendingCmd, c);
  continue;
}
```

### 3.2 旋转方向不能写反

固件 `sh1107_page_bytes()` 的映射是「**面板** (col, row) 上放**逻辑**
(lx, ly)」：

| 角度 | lx | ly |
|---|---|---|
| 90 | row | 127 - col |
| 180 | 127 - col | 127 - row |
| 270 | 127 - row | col |

对拍时按面板坐标遍历、用 `panelToLogical(col, row, rot)` 问「这里存的是
哪个逻辑像素」，再去 `WSHOTnn.txt` 取那个点。

**不要求逆。** 第一版写成了「逻辑 → 面板」，方向反了，结果是转置再转置：
现象是整屏糊掉，不是「转错 90 度」，非常难判断。当时跑了四个角度，
90/270 差 2300 多像素、180 差 25 像素 —— 看起来像"180 度基本对、90 度错"，
其实是方向写反 + 参考帧选错两件事叠一起，差点得出「固件转置有 bug」的
错误结论。

这个函数放在 `index.html` 的**模型段**里（`/* 渲染 */` 标记之前），
`test.js` 会把同一份代码抠出来跑真实数据，不存在「测试过的是另一份」。

---

## 4. 验证

### 4.1 `test.js` —— 模型 + 服务端通道

```bash
node nuttx-build/simh5/test.js
```

做两件事：

1. 把 `index.html` 的 `Panel` 和 `panelToLogical` 抠出来，喂真实
   `WTRACE`，对四种角度与 `WSHOT20.txt` 逐点比；
2. 用 node 内置 `fetch` 打一遍 `walkout.json` + `walkout/<rel>`，
   覆盖浏览器里 `autoLoad()` 走的那条链路。

实测输出：

```
reference frame: WSHOT20 (rot 0)
rot  90  shot 14  272 segs   2640 B  diff   17  outside-value-cell   0  -> ok
rot 180  shot 16  272 segs   2640 B  diff   25  outside-value-cell   0  -> ok
rot 270  shot 18  272 segs   2640 B  diff   25  outside-value-cell   0  -> ok
rot   0  shot 20  272 segs   2640 B  diff    0  outside-value-cell   0  -> ok

all four angles match
[auto] trace/WTRACE00.BIN -> 200 2640 B ok
[auto] WSHOT00.txt -> 200 16512 B ok
[auto] 24 bin, 29 txt listed
```

`diff` 里那 17/25 个像素全落在选项数值那一格（`ly>=78 && lx>=92`）——
四张截图抓的时刻不同，那一格在变。**格位外 0 个**才是判据。

### 4.2 `check_ui.js` —— 真浏览器跑 DOM

```bash
node nuttx-build/simh5/check_ui.js
```

`test.js` 不碰 DOM，而界面最容易坏的恰恰在 DOM 层。`--dump-dom` 在
Edge 上稳定返回 0 字节，所以走 DevTools 协议直接求值 + 截图：

```
== browser ==
  ok   autoload: 24 frames, first ["WTRACE00.BIN","WTRACE01.BIN",...]
  ok   canvas: 384x384
  ok   rendered: 5643 lit pixels on canvas
  ok   stats: 17 rows, "显示ON (0xAF)"
  ok   frame pick: WTRACE20.BIN  ·  272 段  ·  2.6 KB
  ok   diff rot0 vs rot0 shot: 反旋转 0°，总差异 0 像素 → 一致
  ok   diff 90 on a rot0 frame: 反旋转 90°，格位外 2182 个 → 不一致
  ok   diff rot90 vs rot0 shot: WTRACE14.BIN ... 格位外 0 个 → 一致
  ok   cmd log: 16 cmd-only lines, 272 with data

UI OK
```

**这里踩过一个很阴的坑**：`--remote-debugging-port` 原来写死 9333，
上一次没退干净的 Edge 还在监听，新进程绑不上端口，CDP 就连到了**旧页面**。
旧页面里复选框已经被上一轮点过，读回来的状态驴唇不对马嘴（「只显示命令段」
一项当场从 16 行变成 272 行）。现在每次 `freePort()` 现找端口，并且只认
URL 里带 nonce 的那个 target。

对拍还要**先点名选帧**：参考默认是 `WSHOT20`（rot0 拍的），只有
`WTRACE20` 配 0 度、`WTRACE14` 配 90 度才是真能对上的组合。拿 `WTRACE00`
去比 `WSHOT20` 得到「不一致」毫无意义 —— 那是两张不同的界面。

### 4.3 一个失败尝试

`msedge.exe --headless=new --screenshot=...` 在 `--virtual-time-budget`
下抓到的常常是 `autoLoad()` 还没跑完的空页面（连试三次都是空屏）。
截图必须走 CDP 的 `Page.captureScreenshot`，在求值之后抓，才能拿到
已经载好数据的状态。现在 `check_ui.js` 顺手把成品截图写到
`nuttx-build/tmp/simh5-shot.png`。

---

## 5. 和 `tracecheck.py` / `run_walk.py` 的关系

三条路，互相独立，都是"不靠 MCU 自述"：

| 工具 | 语言 | 干什么 |
|---|---|---|
| `sim.py` | Python + Pillow/Tk | 早期的离线/动画回放，出 PNG |
| `tracecheck.py` | Python | 原始事务 → 位图 → 反旋转，`run_walk.py` 用它做自检 |
| `simh5/index.html` | 浏览器 | 交互查看 + 寄存器状态 + 命令流 + 对拍 |
| `simh5/test.js` | Node | 用**同一份** JS 模型跑真实数据 |

同一个 `WTRACE` 喂进去必须得到同一张图：`test.js` 的结论（四档角度
格位外 0 个）和 `run_walk.py` 的 rotation self-check 完全一致，说明
两边实现没有分歧。

---

## 6. 文件

| 文件 | 作用 |
|---|---|
| `index.html` | 全部界面 + 模型（单文件，无依赖、无构建） |
| `serve.py` | 只读 HTTP 服务；额外提供 `/walkout.json` 清单 |
| `test.js` | 模型 + 服务端通道验证 |
| `check_ui.js` | 真浏览器 DOM 验证 + 截图 |

`serve.py` 只做三件事：给 `index.html`、给 `/walkout.json`、把
`/walkout/<name>` 映射到 `walkout/<name>` 或 `walkout/trace/<name>`
（前端只用一个平铺名字，不用管子目录）。没有写操作，没有外网。

`index.html` 里没有外部资源：字体用等宽系统栈，图标是 canvas 画的，
连网络请求都只有 `walkout.json` 一条。

---

## 7. 已知边界

- **只模拟 SH1107 页地址模式**。SSD1306 的 `0x21/0x22` 列/页范围命令会被
  吃掉但不用（我们的面板不吃这套），水平/垂直寻址模式有实现但没被真实
  数据走过。
- **不模拟电荷泵、时序、OLED 老化**。`0x8D` 只存值不参与渲染。
- **面板是只写设备**，没有读路径，所以没法"从面板读回 GRAM 再比"。
  能做到的最强验证就是现在这个：看总线上发了什么。
- **不模拟色阶**：单色面板，只有亮/灭。
