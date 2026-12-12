# NanoDrive 架构分析：操作系统、播放前端与后端

> 分析对象：`refs/NanoDrive{6,7,8}/`（Fujix1，2026-12-03 拉取）
> 只看代码，不看硬件设计。行号以拉下来的快照为准。
> 相关：`refs/REFS.md` 第三节（拉取清单与阅读顺序）

## 0. 一句话结论

**用了 FreeRTOS**（ESP32-S3 的 Arduino-ESP32 自带），但用法极窄：只有
`xTaskCreatePinnedToCore` / `xQueue`（深度 1~2）/ 二进制信号量 / `portMUX_TYPE` 关中断锁四种原语。
没有事件组、没有流缓冲、没有内存池、没有动态任务。早期 GD32VF103 那几个
（`NanoDrive-PRO` / `-Dual-OPN` / `_YM3812` / `_YM2151`）是纯裸机 `loop()`，
ND6/7/8 才上 RTOS。

真正的架构骨架是三段：

```
VGM/S98/XGM 解释器  →  纯数据调度器（不认识芯片）  →  板级 GPIO 执行器
  (vgm.cpp)            (lib/ndsif/ 或 TimedStream.h)      (lib/fm/fm.cpp)
```

中间那一段是零 OS 依赖的、可以整段搬走的。前后两段都是板级代码。

---

## 1. 操作系统：任务划分

### 1.1 Core 分工

**Core 1（APP_CPU）= 时间与芯片总线的唯一所有者；Core 0（PRO_CPU）= USB + 输入 + 显示 + SD 预取。**

这和本项目的两核契约是同一个思路，只不过他靠 FreeRTOS 的核绑定实现，
我们靠两个独立程序（内核 + app）实现。

### 1.2 ND6 播放器模式：6 任务 + 3 定时器

| 核心 | 任务 | 优先级 | 栈 | 职责 |
|---|---|---|---|---|
| Core1 | `playback` | 1 | 8192 | `vgm.vgmProcess()` 解释 VGM 并写芯片（`src/main.cpp:257`） |
| Core0 | `dispUpdate` | 1 | 6144 | 20 ms 软定时器 notify 唤醒，画 LCD（`src/disp.cpp:900`） |
| Core0 | `cacheTask` | 1 | 4096 | SD 双缓冲预取 128 KB × 2（`src/file.cpp:141`） |
| Core0 | `inputEvent` | 1 | 8192 | 事件分发到当前窗口（`src/input.cpp:197`） |
| Core0 | `inputHandler` | 1 | 4096 | 轮询键盘状态 + 按键重复（`src/input.cpp:226`） |
| Core0 | `tcaTask` / `adcTask` | 1 | 4096 | TCA8418 I2C 键盘 / ADC 摇杆 |
| Core0 | `trackMaskSerial` | idle | 4096 | 串口控制通道 |

定时器：`DISP_TIMER` 20 ms（`src/disp.cpp:1247`）、`keyRepeat` 400 ms、`FADEOUT`。

注意 `loop()` 是空壳（`src/main.cpp:242`）：

```cpp
void loop() {
  if (ND::currentMode == MODE_PLAYER || ND::currentMode == MODE_NDSIF) {
    while (1) { vTaskDelay(1000); }
  } else { ... }
}
```

Arduino 的 `loop()` 被彻底放弃了，所有工作都在显式创建的任务里。
`setup()` 只做硬件初始化和任务创建，然后退出。

### 1.3 NDSIF 模式：只有 2 个任务

这是最接近本项目 spfm link 的部分，也是设计最干净的一段。

| 核心 | 任务 | 优先级 | 栈 | 职责 |
|---|---|---|---|---|
| Core1 | `ndsifDAC` | **3** | 6144 | 全系统最高优先级，唯一碰 GPIO 的任务（`src/ndsif_serial.cpp:217`） |
| Core0 | `ndsifRX` | 2 | 6144 | 只做 USB 读字节 → `protocol.feed()`（`src/ndsif_serial.cpp:340`） |

RX/TX 和 USB ISR 同在 Core 0；DAC 任务在 Core 1，全程不取得任何 USB 锁
（`ndsif_serial.cpp:365` 注释："DAC never acquires a USB mutex"）。

还有个一次性的启动辅助任务 `ndsifUSB`（`:373`），只是因为
`esp_intr_alloc` 把 HWCDC 的 ISR 装到**调用者所在的核**上，所以要先把 USB
初始化挪到 Core 0 再干活，然后自删。

### 1.4 跨核通信：1 深队列 + 二进制信号量做同步 RPC

`src/ndsif_serial.cpp:47` 是整个 NDSIF 模式的核心：

```cpp
bool submit(Job& job) {
  Job* pointer = &job;                    // 栈上 Job，RX 任务保证它还活着
  xQueueSend(jobs, &pointer, portMAX_DELAY);   // jobs 深度 = 1
  if (playbackTaskHandle) xTaskNotifyGive(playbackTaskHandle);
  xSemaphoreTake(completed, portMAX_DELAY);    // 阻塞等 DAC 任务干完
  return job.result;                            // 带返回值
}
```

RX 任务里的 `resetChips()` / `writeRegisters()` / `setClock()` **全部是 `submit()`**，
只交请求、永不碰 GPIO。这就是本项目 `bus_sink` / `pio_job` 的机制等价物，
区别是：他做了**带返回值的同步调用 + 背压**（队列满就阻塞 RX 任务），
我们目前是"投递后不关心"。

**这样做的代价**：`writeRegisters()` 在 RX 侧会阻塞到 DAC 侧写完，
所以 RX 吞吐直接被 DAC 侧速率限住 —— 这正是他想要的，
（`extension()` 里 `0x22` 那个 `while (true)` 循环（`:105`）更极端：队列满就
`vTaskDelay(1)` 然后重试，**保持当前帧不放**，让 USB 反压到主机）。

---

## 2. 播放后端：三层，第一层完全可移植

### 2.1 第 1 层：时间调度器（`lib/ndsif/`，纯 C++，零 OS 依赖）

| 类 | 文件 | 容量 | 满时行为 |
|---|---|---|---|
| `DacStream`（profile 1，时间戳 DAC） | `dac_stream.h/.cpp`，242 行 | 8192 × 4 B record | 报 `Overflow` fault |
| `LiveDac`（profile 2，只流 DAC） | `live_dac.h`，113 行 | 512 条 | **整帧丢弃**，不背压 |
| `LiveOrdered`（profile 3，FM+DAC+PSG 严格同序） | `live_ordered.h`，136 行 | 512 条共用 FIFO | **保持帧，等空位**（背压） |

公共设计：

- **时间基**：44100 tick/s，`tickUS()` 做定点换算，不用浮点。
- **record 布局**：`DacStream::Record` 是 4 字节 `{uint8_t kind, value; uint16_t wait}`，
  有 `static_assert(sizeof(Record) == 4)` 守着。
- **fault 状态机**：`None / Underflow / Overflow / Position / Invalid / Transport / Late`，
  迟到上限 `MAX_LATE_US = 2000`。
- **不认识任何芯片**。它只吐 `Action{Kind, page, address, value, instance}`，
  板级 `emit()` 做 switch。

```cpp
// lib/ndsif/dac_stream.h:32
struct Action { Kind kind; uint8_t page, address, value, instance; };
bool next(uint64_t now, Action& action);
```

这是整份代码里**最值得抄的一条**：调度器只产生数据，执行器只消费数据，
二者之间没有虚函数、没有回调到芯片语义、没有 `#ifdef`。

### 2.2 第 2 层：唤醒策略（对实时性最值钱的 20 行）

`src/ndsif_serial.cpp:240-320` 的 `playbackTask` 主循环（关键三行在 `:258` / `:267` / `:319`）：

```cpp
if (running && remaining > 2000) vTaskDelay(1);        // 离下一 deadline > 2 ms → 睡 1 tick
// 否则 continue 空转，一次都不让
...
// Idle FM-only playback waits ON the queue, so a new BURST wakes this
// owner immediately. Polling and then delaying one tick adds that tick
// to every inter-core handoff and makes dense register streams fall behind.
if (!pending && !running && !liveMode && !orderedMode)
    xQueueReceive(jobs, &pending, 1);
```

两条经验：

1. **空闲时在队列上等，不要"轮询 + delay"**。注释明确写了：轮询再 delay
   一个 tick，等于给**每次跨核交接都加一个 tick**，密集寄存器流会跟不上。
2. **阈值 2000 µs**（本项目是 500 µs）。数值不同是因为目标芯片不同：
   YM2612 DAC 是 44100 Hz 采样，间隔 22.7 µs，但**只要求 2 ms 内不自旋**；
   SID 的 digi 间隔 137~181 µs，所以本项目阈值得更小。

还有一个更细的：

```cpp
const uint64_t liveWriteStarted = esp_timer_get_time();
FM.setYM2612DAC(liveValue, 0);
liveDac->didWrite(liveWriteStarted, liveGeneration);   // 用"开始写"的时刻算间隔
```

注释：*"Otherwise that work lengthens every sample interval and lowers PCM pitch.
No catch-up bursts are added."*

**下一次 wait 锚到写入开始，不是写完** —— 否则芯片 I/O 和显示记账的耗时
会累加进每个采样间隔，音高变低。而且**不做追赶突发**。
这正好是本项目"长窗口掩盖调度 bug"那一类的正确解法。

### 2.3 第 3 层：板级执行器 `FM`（`lib/fm/fm.cpp`，1121 行）

直接操 GPIO，全部芯片特化都在这一层：

| 位置 | 内容 |
|---|---|
| `fm.cpp:239` `writeRaw()` | `dedic_gpio_bundle_write(dataBus, 0xff, value)` 一次写 8 根数据线；CS / A0 / WR 手工建序列 |
| `fm.cpp:650` `setYM2612()` | 含**地址锁存缓存**：DAC 写入时若锁存已是 `0x2A` 就跳过地址阶段只发数据（见 `setYM2612DAC` `fm.cpp:903`） |
| `fm.cpp:744` `_applyYM2612ChannelMask()` | 通道掩码在写之前改写数据字节 |
| `fm.cpp:145` `applySN76489Attenuation()` | SN76849 的 dB 量化曲线（2 档 / 4 档可选） |
| `_writeSN76489Sega()` | Sega VDP PSG → SN76489 的 16/15 周期补偿、period 0 处理 |

`emit()` 就是这一层的入口（`ndsif_serial.cpp:202`）：

```cpp
switch (action.kind) {
  case S::Dac:      FM.setYM2612DAC(action.value, 0); break;
  case S::Select:   FM.setYM2612(0, 0x2b, action.value, 0); break;
  case S::Register: FM.setYM2612(action.page, action.address, action.value, 0); break;
  case S::Psg:      FM.write(action.value, instance == 0 ? 1 : 2, ND::freq[slot]); break;
}
```

**加一种芯片要改两个地方**：`emit()` 的 switch 和 `capabilities[]` 表。
没有 HAL、没有函数指针表、没有动态注册。这就是本项目热加载 PIO blob
想解决的事。

### 2.4 三种"播放时间模型"并存

ND6 有三条互斥的路径，靠 `stream->pristine()` / `writable()` / `liveDac->enabled()` 判定：

| 路径 | 时间源 | 何时启用 | 代码 |
|---|---|---|---|
| 旧串口直写 | 无（收到就写） | 默认（`serialman.cpp:143` `serialCheckerTask`） | `nd6timed::Stream` 在 `TimedStream.h`，16384 命令容量 |
| NDSIF profile 1 | 44100 tick 时间戳 | 主机先发 DAC_DATA 注册 | `dac_stream.cpp` |
| NDSIF profile 2/3 | 相对 wait | 主机发 live 帧 | `live_dac.h` / `live_ordered.h` |

`TimedStream.h`（206 行）是更早的一版，和 `lib/ndsif/dac_stream.h` 是同一个思路的两次实现，
区别是 `TimedStream` 直接按 VGM opcode 字节（`0x52` / `0x50` / `0x30`）调度，
而 `DacStream` 解成 `Action{kind,...}`。**后者是前者抽象之后的版本**，
看得出一条演进线：先按 opcode 调度 → 再抽象成 kind。

---

## 3. 播放前端：没有框架，手写窗口层

### 3.1 窗口模型

四个窗口类，统一五件套接口 `init() / show() / close() / eventHandler(ev) / drawXxx()`：

- `PlayerWindow`（`include/disp.h:103`）
- `VisualWindow`（`:280`）
- `BrowserWindow`（`:315`）
- `CFGWindow`（`:252`）

**分发是 `ViewMode` 枚举 + if/else**（`src/input.cpp:214`），没有虚基类多态。
唯一用接口的地方是列表渲染器 `IPanelRenderer`（`include/disp.h:178`）：

```cpp
class IPanelRenderer {
  virtual void onDrawItem(LGFX_Sprite& target, int itemIndex, int x, int y,
                          int width, bool selected) = 0;
};
class ConfigPanelRenderer : public IPanelRenderer { ... };
class BrowserPanelRenderer : public IPanelRenderer { ... };
class Panel {              // 列表 + 滚动条 + 增量重绘
  IPanelRenderer* _renderer;
  bool _needsFullRedraw = true;
  int _prevCurrentIndex = -1, _prevScrollTop = 0, _prevItemCount = -1;
};
```

代码量参考：`disp.cpp` 在 ND6 里约 2500 行（含全部窗口绘制），
ND8 里 3016 行，整个 ND6 的 `src/` + `include/` + `lib/fm/` + `lib/ndsif/` 一共 **13,432 行**。

### 3.2 输入链：深度 1 队列 + 折叠

```
TCA8418 I2C 键盘 IC → GPIO 下降沿中断 → tcaTask 读事件
  → sendEvent(): xQueueOverwrite(inputEventQueue, &ev)   // 深度 1，只留最新
  → eventTask: xQueueReceive(..., portMAX_DELAY)
  → 按 disp.currentView 分发到 window->eventHandler(ev)
```

`sendEvent()` 用 `xQueueOverwrite`（`src/input.cpp:234`），**中间的按键事件直接丢**。
理由是按键的语义是"当前状态"，过时的按键没有意义。这和 `dispUpdateTask`
的折叠是同一个哲学：

```cpp
// src/disp.cpp:900
ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
while (ulTaskNotifyTake(pdTRUE, 0) > 0) {
  // queue collapse: 最新状態だけ描画
}
```

**LCD 慢了不堆帧，只画最后一帧。**

### 3.3 绘制：双缓冲 sprite + 尝试锁（绝不阻塞）

```cpp
// src/disp.cpp:822
static bool tryLockDrawing() { return xSemaphoreTake(spFrameBuffer, 0) == pdTRUE; }
```

所有窗口先画进 `frameBuffer` sprite，最后一次 `pushSprite` 到 LCD。
绘制任务抢不到锁就**跳过这一帧**，绝不阻塞（因为它和 USB RX 在同一个核上）。
局部刷新靠裁剪矩形：

```cpp
// src/disp.cpp:986
lcd.setClipRect(0, 279, LCD_W, 40);     // 只推 footer 的 40 行
frameBuffer.pushSprite(&lcd, 0, 0);
```

这条注释也很有意思：*"LovyanGFX clips pushImage before transfer, preserving
source stride. Only these 40 rows reach the LCD; no additional pixel buffer
is needed."* —— 用裁剪矩形省掉一块像素缓冲。

### 3.4 布局对象化

- `Label`（`include/disp.h:120`）：自带 sprite、滚动速度、字宽测量、`update()`
- `Panel`（`:211`）：列表 + 滚动条 + 增量重绘（`redrawScrollEdgeItems`）

没有 flexbox、没有约束求解，就是绝对坐标 + 固定行高常量
（`CFG_ITEM_HEIGHT 32`、`BROWSER_ITEM_HEIGHT 28`）。

---

## 4. 文件层：两档，播放线程永不做 SD I/O

| 模式 | 条件 | 实现 |
|---|---|---|
| `ACCESS_PSRAM` | 文件 ≤ `MAX_FILE_SIZE` = 7,000,000 B（`src/common.h:60`） | 整份读进 PSRAM，`get_ui8()` = `data[pos++]`（`src/file.cpp:1212`） |
| `ACCESS_CACHE` | 更大 | 128 KB × 2 双缓冲（`CACHE_SIZE 128*1024`，`NUM_CACHE 2`） |

第二档是关键（`src/file.cpp:1212`）：

```cpp
u8_t NDFile::get_ui8() {
  if (accessMode == ACCESS_PSRAM) {
    result = data[pos++];
  } else {
    result = cache[activeCache][cachePos++];
    pos++;
    if (cachePos == CACHE_SIZE) {
      CacheTaskParam param = {pos, activeCache};
      xQueueSend(cacheQueue, &param, 0);      // 请求 Core0 填这一块
      cachePos = 0;
      activeCache = 1 - activeCache;          // 立刻切到另一块
    }
  }
  return result;
}
```

**`get_ui8()` 只从 RAM 读，SD 读永远在另一个任务的另一个核上。**
播放循环读到一个块末尾时，另一块已经被填好，切换是零开销的。

### 4.1 播放请求：UI 不能直接调 open

`include/file.h:121` 的注释写得很清楚：

> 要求はバッファリングせず最新1件だけ保持し、`processPlaybackQueue()` が再生ループ側で処理する。

UI/输入侧只能 `requestPlay()` / `requestFilePlay()`，往**深度 1 的队列**
`xQueueOverwrite` 一个 `PlaybackCommand`；真正的 `_openFile()` / `readFile()` /
`vgm.ready()` 只在播放任务里的 `processPlaybackQueue()` 做（`src/file.cpp:767`）。

`src/file.cpp:800` 还有一条注释，说明这是刻意的、留了后路的：

> `_openFile()` / `readFile()` / `vgm.ready()` / `XGMReady()` はここから呼ばれる既存経路に集約する。
> 将来 PlaybackTask 化する場合も、この関数を再生側所有者に移すだけで済むようにする。

这就是本项目"常驻内核 + 可热换 executor"想要的形状：**所有改状态的动作
集中在一个函数，且只在所有者任务里被调用。**

---

## 5. VGM 解释器：60 个 opcode 分档处理

`src/vgm.cpp` 在 ND6 里 2352 行，ND8 里 1653 行。核心是 `vgmProcess()`（`vgm.cpp:722`）
里那个**命令预算 + 时间戳对齐**的循环：

```cpp
void VGM::vgmProcess() {
  if (!_vgmTimingStarted) { _vgmStart = _micros10(); ... }   // 进入播放的时刻才是 t=0
  ...
  if (_vgmWaitUntil > processStartTick) {                     // 还没到下一个 wait
    if (_vgmHasPlayingStream) _vgmProcessStreams();
    taskYIELD();                                              // 让出给输入/显示
    return;
  }
  u16_t processedCommands = 0;
  while (_vgmSamples <= _vgmRealSamples) {
    const u64_t samplesBeforeCommand = _vgmSamples;
    vgmProcessMain();
    ...
    // 同一 VGM 时刻的途中で中断すると、後方にある PCM 書き込みだけが
    // タスク切替分遅れる。コマンド予算を超えても、次の正ウェイトへ
    // 到達するまでは命令順のまま処理する。
    if (++processedCommands >= kVgmCommandBudgetPerLoop && timestampAdvanced) {
      taskYIELD();
      return;
    }
  }
  _vgmRealSamples = _vgmSamples;
  _vgmWaitUntil = _vgmStart + (_vgmRealSamples * 1e6 * VGM_TIME_SCALE) / 44100;
}
```

三条经验：

1. **t=0 是"真正进入播放处理"那一刻**，不是打开文件那一刻
   （`vgm.cpp:723` 注释："ready() 後の初期化や描画にかかった時間を再生時間へ含めない"）。
   —— 与本项目 `t=0 必须是首条寄存器写入` 是同一条规则。
2. **命令预算 `kVgmCommandBudgetPerLoop = 64`**（`vgm.cpp:17`），
   但**只在时间戳前进后才允许让出**。否则同一时刻的一串写入会被任务切
   打断，后面的 PCM 写入单独迟到。
3. **`VGM_TIME_SCALE 10`**（`include/vgm.h:14`）—— 用 0.1 µs 单位做整数计时，
   避免 64 位 `micros()` 的精度损失。

`vgmProcessMain()`（`vgm.cpp:1037`）是 60 个 `case` 的 switch
（`0xA0` AY / `0x30`/`0x50` SN76489 / `0x51` OPLL / `0x52`/`0x53` YM2612 /
`0x54` OPM / `0x55`/`0xA5` OPN / `0x5A` OPL2 / `0x5E`/`0x5F` OPL3 /
`0x61`~`0x63` 长 wait / `0x66` 尾 / `0x70`~`0x7F` / `0x80`~`0x8F` /
`0x90`~`0x95` DAC stream / `0x67` data block / `0xE0` YMF278B）。

还有两个**针对实芯片的补丁**，值得单独记：

- `_vgmBufferInitialKeyWrite()` + `_vgmFlushInitialKeyWrites()`（`vgm.cpp:794` / `:801`）：
  VGM 里时刻 0 的一串按键在软件模拟里是零耗时的，但实芯片写要花时间，
  中间态会真的发声。所以在**第一个正 wait 之前**，只把每通道的**最终**按键状态写一次。
  —— 这就是本项目"预填 + START 闸门"的等价物。
- `_vgmBufferInitialDacWrite()` + `_vgmFlushInitialDacWrite()`（`:821` / `:826`）：同上，针对 DAC 值。

---

## 6. ND7 / ND8 的差异

| | ND6 | ND7 | ND8 |
|---|---|---|---|
| 芯片 | YM2612 + SN76489×2 | YM2203×2 / YM2413 / YMF262 / YM3812 / AY | YM2151 + MSM6258 |
| 串口模式 | 旧 `nd6timed::Stream` + NDSIF 三种 profile | 只有 NDSIF 即时常量 BURST | NDSIF BURST + ADPCM 流 |
| 任务数 | 6 + 3 定时器 | 少（无 cacheTask 提法，file.cpp 只 533 行） | 多（`serialAudio` + `okim6258` 编码任务） |
| disp.cpp | ~2500 行 | 1024 行 | 3016 行 |

ND8 最特别是 **ADPCM 编码跑在 ISR + 任务的组合上**：
`okim6258_mck_isr()`（`NanoDrive8/src/okim6258.cpp:714`）在 MCK 时钟引脚
的每个上升沿被触发，ISR 里从环形缓冲取一个 ADPCM 字节写芯片，
然后 `vTaskNotifyGiveFromISR` 唤醒 `pcmEncode` 任务（`:861`，Core1，prio 2）
去生成下一个字节。

```cpp
// okim6258.cpp:843 附近，ISR 内
FM.setOKIM6258dataISR(data, 1);
if (hPCMEncode != NULL) {
  BaseType_t hpTaskWoken = pdFALSE;
  vTaskNotifyGiveFromISR(hPCMEncode, &hpTaskWoken);
  if (hpTaskWoken) portYIELD_FROM_ISR();
}
```

这就是"硬实时一层在 ISR、软实时一层在任务"的分工。本项目如果要给 SID
加采样回放（Speech / Digi），这是可以直接照抄的骨架。

---

## 7. 与本项目的对照

### 7.1 一致的地方

| 问题 | NanoDrive | 本项目 |
|---|---|---|
| 核分工 | Core1 唯一碰芯片，Core0 做 USB/UI | Core1 定时核，Core0 业务核 |
| 跨核改状态 | 1 深队列 + 信号量同步 RPC | `bus_sink` / `pio_job` 请求队列 |
| 调度器与执行器分离 | `Action{}` 纯数据 | `sched.c` 选源 → `sid_source.c` 执行 |
| t=0 定义 | 进入播放处理那一刻 | 首条寄存器写入 |
| 初始按键 / DAC 折叠 | `_vgmFlushInitialKeyWrites()` | 预填 1500 条 + `CMD_SID_START` 闸门 |
| 空闲唤醒 | 队列上等，不轮询 | 500 µs 阈值内自旋，以外 WFI |

### 7.2 他做得更好、值得抄的三条

**（a）显式 fault 状态机**

`DacStream` 有 `State{Ready,Running,Ended,Faulted}` 和
`Fault{None,Underflow,Overflow,Position,Invalid,Transport,Late}`，
还有 `MAX_LATE_US = 2000` 判据。本项目只有路标计数，没有独立的 `Faulted` 状态
和迟到上限。**症状是：出问题时只能看到"音不对"，看不到"哪一类问题"。**

**（b）能力表分页查询（`GET_CAPABILITIES`, offset/next_offset）**

主机先问"你支持哪些芯片 / 实例 / 页面 / 时钟模式"，而不是靠固件版本号约定。
每 entry 9 字节 `{writeID, instance, page, features, clockMode, fixedClockHz:u32}`，
`next_offset == 0xFFFF` 表示终表。

**这一条对我们是刚需**：RP2350 热加载 PIO blob / app 之后，能力会变；
用版本号约定必然失效，用能力查询天然成立。

**（c）DAC 写出"开始时刻"锚定下一次 wait**

上面 §2.2 讲过。附带的 `No catch-up bursts` 也很重要 —— 落后就落后，
不要用追赶突发把后面的节奏也搞乱。

### 7.3 他缺的（也是本项目的机会）

- **没有 HAL**：`emit()` 的 switch 写死了四种 kind，加芯片要改两处
  （switch + `capabilities[]`）。
- **没有 app 加载**：模式切换靠 `ND::currentMode` 的 `if/else` +
  编译期 `#ifdef`，`MODE_PLAYER` 和 `MODE_NDSIF` 是两套独立任务组，
  互相不能热切换（要重启）。
- **没有 PIO 抽象**：`FM` 类直接 `dedig_gpio_bundle_write` + 手搓时序，
  和 ESP32-S3 的 dedicated GPIO 硬绑定。
- **前端没有框架**：四个窗口类 + 枚举分发。好处是省（3000 行跑 20 ms 一帧
  毫无压力），坏处是每加一个画面都得手写一个 `drawXxx()`。

本项目若要"同一份 C 编成 WASM + 上板"（见 `SDK_应用层分离与模拟器框架.md`），
**他这套前端骨架就是最好的参照物**：3000 行、零依赖、双缓冲 + 尝试锁 +
折叠通知，全部是可以用纯 C 复刻的。

---

## 8. 关键文件索引

| 主题 | 文件:行 |
|---|---|
| 任务划分（播放器模式） | `NanoDrive6/src/main.cpp:75` `setup()`、`:257` `playbackTask` |
| 任务划分（NDSIF 模式） | `NanoDrive6/src/ndsif_serial.cpp:431` `start()` |
| 跨核 RPC | `NanoDrive6/src/ndsif_serial.cpp:47` `submit()` |
| DAC 任务主循环 | `NanoDrive6/src/ndsif_serial.cpp:217` |
| RX 任务主循环 | `NanoDrive6/src/ndsif_serial.cpp:340` |
| 调度器（profile 1） | `NanoDrive6/lib/ndsif/dac_stream.h:32` |
| 调度器（profile 2/3） | `NanoDrive6/lib/ndsif/live_dac.h`、`live_ordered.h` |
| 执行器入口 | `NanoDrive6/src/ndsif_serial.cpp:202` `emit()` |
| 板级 GPIO 时序 | `NanoDrive6/lib/fm/fm.cpp:239` `writeRaw()`、`:650` `setYM2612()` |
| VGM 主循环 | `NanoDrive6/src/vgm.cpp:722` |
| opcode 分发 | `NanoDrive6/src/vgm.cpp:1037` |
| 文件双缓冲 | `NanoDrive6/src/file.cpp:1212` `get_ui8()`、`:141` `cacheTask` |
| 播放请求队列 | `NanoDrive6/src/file.cpp:767` `processPlaybackQueue()` |
| 显示刷新 | `NanoDrive6/src/disp.cpp:900` `dispUpdateTask`、`:822` `tryLockDrawing` |
| 事件分发 | `NanoDrive6/src/input.cpp:197` `eventTask` |
| ADPCM ISR | `NanoDrive8/src/okim6258.cpp:714` |
| 协议核心 | `NanoDrive6/lib/ndsif/ndsif.cpp`（266 行，三机同文） |
