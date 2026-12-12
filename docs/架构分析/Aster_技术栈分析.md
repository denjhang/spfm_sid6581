# Aster（ESP32 开源嵌入式应用系统）技术栈分析

日期：2026-12-02
对象：[hello-myj/aster-firmware](https://github.com/hello-myj/aster-firmware) /
[aster-sdk](https://github.com/hello-myj/aster-sdk) /
[aster-apps](https://github.com/hello-myj/aster-apps) /
[aster-sim](https://github.com/hello-myj/aster-sim)
本地副本：`refs/aster/`（四个仓库，`--depth 1`，2026-12-02 版）

> 这份文件是对上一篇 [框架横评 §10（WASM/WAMR）](框架横评_单片机开发生态.md) 的实证补充。
> 那篇的结论是"WASM 适合做业务层热加载，不解决实时域"；Aster 是一个真的把这句话
> 做成产品的项目，可以直接拿来验证。

---

## 0. 结论先说

1. **Aster 不是操作系统，是"WAMR 应用运行时 + 桌面 + 应用商店"的产品化形态。**
   OS 职责全部交给 Zephyr 或 ESP-IDF，它自己提供的是 ABI、包格式、运行时和 UI。
2. **技术上最硬的一条：设备上只跑 AOT，解释器在编译期就被关掉了**
   （`WAMR_BUILD_INTERP 0`）。这比"优先 AOT、失败回退解释"更激进，也解释了很多
   后面的设计——比如为什么必须做 AOT 可中断改造。
3. **"3D 图形加速接口"这个名字容易误会：它不是 PPA/DMA2D 硬件加速**，
   是 SRAM 里的 C++ 软件光栅（`aster_raster565.cpp`）+ 可选第二核并行跑条带。
   ESP32-P4 的 PPA 只给 LVGL 做大面积纯色填充用。
4. **它没有 XIP。** 代码里到处有 `wasm_runtime_is_xip_file()` 判断，但 SDK 的
   `build.py` 从不传 `--xip`，所以那条分支永远走不到——AOT 代码是拷进 PSRAM 执行的。
5. **对本项目的价值：三个可以直接搬的机制**，见 §8；实时域仍然是它完全没碰的地方。

---

## 1. 四个仓库怎么分工

四个仓库**互不依赖源码**，只通过版本化契约关联：

```
aster-firmware  ──tools/export_contract.py──►  contract ZIP  ──import_contract.py──►  aster-sdk
   ├─ 设备功能、系统资源、运行时                                              ├─ ABI 头文件副本
   ├─ systems/zephyr/ + systems/espidf/                                      ├─ 应用库 aster_gfx/widgets/scene
   └─ 按板构建                                                               ├─ wasi-sdk + wamrc + Binaryen
                                                                             └─ build/verify/deploy 工具

aster-apps  ──依赖 sdk──►  18 个真实应用（仙剑、Freedoom、OutRun、OpenTyrian…）
aster-sim   ──依赖 firmware 源码──►  PC 上跑同一套 UI + 解释执行 WASM
```

`lock.json` 里对每个 ABI 头文件和硬件描述都存了 SHA-256，SDK 导入时校验。
**这条设计值得抄**：固件和 SDK 可以各自独立发版，靠 ABI 号 + 哈希锁保证不错配。

实测规模（不含 vendor）：

| 仓库 | 自有 C/C++ 行数 | 说明 |
|---|---|---|
| aster-firmware | 76,513 | 外加 `modules/wamr` 20 万行、LVGL 9.5.0 |
| aster-sdk | 23,500 | 应用侧库 + 工具 |
| aster-apps | 126,421 | 18 个应用（含第三方引擎移植） |
| aster-sim | — | JS 主逻辑 + 6 个 C 文件的原生核心 |

---

## 2. 底座：双 OS 后端

同一份 `common/` 核心跑在两个 RTOS 上，这是 Aster 比较少见的工程选择：

| 后端 | 板子 | 说明 |
|---|---|---|
| **Zephyr v4.4.2** | 立创 ESP32-S3 实战派、微雪 S3-Touch-LCD-3.5B | 固定 tag + `patches/` 里 7 个补丁，树内零本地提交 |
| **ESP-IDF 6.0 / 6.1** | 鱼鹰光电 P4C5（ESP32-P4 + ST7102 MIPI 屏）、FAKE POD NANO PRO（ESP32-S31） | 每板独立 IDF 工程 |

`common/` 的约束写在 `docs/architecture.md`：**只依赖标准 C、ABI 契约和显式传入的端口回调，
不 include Zephyr / FreeRTOS / ESP-IDF 头文件**。包解析、HTTP/MQTT/WebSocket 编解码都在这里，
两个构建系统读同一份 `common/sources.cmake`。

Zephyr 侧打了 7 个补丁，其中两个对性能关键：

- `aster_zephyr_v4.4.2.patch`：把 SPI 驱动的 per-chunk 忙等 `while (!spi_hal_usr_is_done())`
  改成等中断睡眠，并把 DMA chunk 从 4092 提到 16384 B。**实测满屏刷 33.5 → 47.5 fps。**
  原因说得清楚：单核显示管线没法让渲染和传输重叠，刷屏时 CPU 全被忙等吃掉。
- `..._sram_tail_heap.patch`：S3 内核堆 96 KiB 放 SRAM 尾部，其余给 libc malloc。

---

## 3. 应用模型：freestanding C → WASM → AOT

### 3.1 编译链

```bash
clang --target=wasm32-unknown-unknown -nostdlib -ffreestanding -Os
  -Wl,--gc-sections -Wl,--strip-all -Wl,--no-entry -Wl,--allow-undefined
  -Wl,--initial-memory=<N> -Wl,--max-memory=<N>
  -Wl,--export=__heap_base -Wl,--export=__data_end
wamrc --target=riscv32 --size-level=3 --target-abi=ilp32f --cpu=generic-rv32 \
      --cpu-features=+m,+a,+f,+c --enable-multi-thread \
      --bounds-checks=1 --stack-bounds-checks=1 -o app.aot app.wasm
```

注意两点：

1. **不是 WASI**。`-nostdlib -ffreestanding`，没有 WASI sysroot（`toolchain/README.md` 明说
   只保留了 freestanding 需要的 clang/链接器）。应用的 `malloc` 来自 WAMR 的
   `host_managed_heap_size`，文件和网络走自定义导入。
2. **导入表 152 个，全是自定义 `env` 符号**：

| 前缀 | 数量 | 例子 |
|---|---|---|
| `aster_audio_*` | 27 | 播放、录音、音效、流式 |
| `aster_fs_*` | 11 | 沙箱文件 |
| `aster_gfx_*` | 8 | 命令缓冲绘制 |
| `aster_wifi_*` | 8 | |
| `aster_net_*` | 6 | 只有 info/open/io/status/cancel/close 六个 |
| `aster_appmgr_*` | 5 | 应用管理（装/卸/列/启） |
| `aster_surface_*` | 5 | |
| 其余 | 82 | input/kv/system/cam/img/imu/display/player/cli/log… |

导入用 `ASTER_I("name")` 宏（`__attribute__((import_module("env"), import_name(name)))`），
固件侧在 `systems/zephyr/runtime/aster_native.c`（3,133 行）里逐条实现。
文件头写明了安全模型：

> every pointer arrives as a u32 app offset. We resolve via
> `wasm_runtime_addr_app_to_native()` and validate the full (off,len) against the
> instance memory BEFORE touching it. Handles are type-tagged and index-checked.
> **Nothing trusts the app.**

### 3.2 生命周期

```c
int  aster_app_init(void);              // 必选，返回 0 才接受启动
void aster_app_start(void);             // 以下全可选
void aster_app_pause(void);
void aster_app_resume(void);
void aster_app_stop(void);
void aster_app_destroy(void);
void aster_app_event(const aster_event_t *);
```

事件是**推模式**：固件在自己的线程里轮询按键/触摸，打包成 `aster_event_t`
（固定 `size` + `version` 头，便于 ABI 演进）推进 guest 线性内存后调用
`aster_app_event`。帧率由 app 自己用 `aster_app_set_framerate(fps)` 申请（默认 30，上限 60）。

### 3.3 一个真踩过的 AOT 坑（值得记）

`docs/reference/gfx-engine.md §7` 记录：**wamrc 会把 `memcpy`/`memset` 降级成 AOT builtin，
按 native 指针约定传参，而 aot_loader 是按名字解析重定位的。** 如果宿主又在 env 表里
注册了同名符号，名字解析先命中用户表 → native 指针被当成 app 偏移二次校验 →
**拷贝静默丢失，解释器完全正常、只有 AOT 首帧 trap，且 trap 消息为空**。

修法：SDK 的 `lib/aster/crt.c` 直接**定义** `memcpy/memmove/memset/memcmp`
（whole-archive 链进每个 app，`--gc-sections` 裁掉未用者），不再从 env 导入。
`strlen` 这类没有 builtin 冲突的继续导入。

这条对我们有直接参考价值：**AOT 的失败模式是静默的**，而且解释器和 AOT 行为不一致。

---

## 4. 运行时：单 app、单线程、只跑 AOT

`systems/zephyr/runtime/aster_runtime.c`（1,628 行）是整个系统的核心。三条硬约束：

### 4.1 只跑 AOT

```cmake
set(WAMR_BUILD_INTERP 0)
set(WAMR_BUILD_FAST_INTERP 0)
set(WAMR_BUILD_AOT 1)
set(WAMR_BUILD_LIBC_BUILTIN 1)
set(WAMR_BUILD_LIBC_WASI 0)
```

加载逻辑对应地**没有回退**：

```c
if (!rec->has_aot || !IS_ENABLED(CONFIG_ASTER_AOT)) {
        LOG_ERR("AOT required on device: rebuild and reinstall %s with AOT", rec->id);
        return -ENOTSUP;
}
```

`toolchain/README.md` 明写："真实设备必须包含匹配 CPU 的 AOT；安装和加载失败均不会回退解释执行。"

### 4.2 单 app、单 worker 线程

`CONFIG_ASTER_APP_MAX` 默认 **1**，源码注释解释了原因：

> one persistent worker thread executes ALL wasm work (V1: single app).
> **WAMR exec_env is thread-bound**; keeping load/init/start/event-loop/stop/
> teardown on one thread avoids per-launch races and guarantees the
> self-exit / trap paths always reclaim `current`.

worker 线程优先级 `K_PRIO_PREEMPT(7)`，靠三个 semaphore（`worker_go`/`worker_ready`/`worker_done`）
和 shell 线程同步。**这也是所有"app 卡住"问题的来源**——后面看门狗那节会看到。

### 4.3 XIP 是死代码

`load_image()` 里有两处 `wasm_runtime_is_xip_file()` 判断，用来决定
`load_args.wasm_binary_freeable`（AOT 镜像加载完能否释放）。但 SDK 的
`build.py::build_aot()` 只传 `--target/--size-level/--target-abi/--cpu/--cpu-features/
--enable-multi-thread/--bounds-checks/--stack-bounds-checks`，**没有 `--xip`**。

所以：

- AOT 镜像先整块读进 PSRAM（`aster_psram_alloc`），再 `wasm_runtime_load_ex`
- 加载后如果能释放就释放（"AOT input image reclaimed: %u bytes"）
- **代码是在 PSRAM 里执行的，不是 flash 原地执行**

对照 NuttX 那条线（`fs/xipfs/` 给 `mmap()` 返回 flash 真指针），这是完全不同的路线。
Aster 选的是"拷进 PSRAM 跑"，代价是 PSRAM 带宽（实测 32 位写 33 MB/s）和一份内存占用。

### 4.4 内存预算：动态算，不硬编码

```c
static uint32_t wamr_guest_pages(void)
{
        size_t hole = wamr_largest_free();                    // 二分探测最大空洞
        size_t budget = hole > ASTER_WAMR_RESERVE ? hole - ASTER_WAMR_RESERVE : 0;
        size_t cap = CONFIG_ASTER_WAMR_HEAP_SIZE;             // 上限
        if (budget > cap) budget = cap;
        return (uint32_t)(budget / 65536u);
}
```

`ASTER_WAMR_RESERVE = 2 × 一帧像素 + 4 KiB`，留给后面 app 申请画布时的两块面板前台缓冲。
`wamr_largest_free()` 用二分法反复 `shared_multi_heap_aligned_alloc` / `free` 来量最大空洞——
这个手法挺实用，比读 allocator 内部结构稳。

`CONFIG_ASTER_WAMR_HEAP_SIZE` 各板不同：S3 是 7,864,320（7.5 MiB），P4 工程是 1 MiB。
P4 的 `hardware/osptek-p4.json` 写 `max_linear: 8388608`（8 MiB）。

### 4.5 AOT 可中断改造（本文件里最巧的一段）

普通 Xtensa AOT 在纯计算循环里**无法被异步打断**。Aster 的处理分两层：

**第一层：让 AOT 里出现 loop poll。** `sdk/tools/aot_memory.py` 做了一件很脏但有效的事：

```python
def interruptible_wasm(data, max_pages=128):
    """WAMR 2.4.3 emits loop termination polls only for shared memories. """
    # 把 section 5（memory）改写成 flags=3（memory64? 不是——是 shared）+ maximum
```

也就是**给 AOT 编译用的副本一个"共享内存"标记**。WAMR 2.4.3 只对 shared memory
生成循环终止轮询，所以这样一改就拿到了可中断性。注释也标了"No guest threads or imports
are introduced, and the portable source file is unchanged"——只改编译输入。

配套 `wamrc` 参数 `--enable-multi-thread --bounds-checks=1 --stack-bounds-checks=1`，
加一个 `aot_profile: "rv32-ilp32f-interruptible"` 标记进 target JSON。

**第二层：超时直接整片复位。** `aster_watchdog.c`：

| 阶段 | 期限 |
|---|---|
| init / start | 15,000 ms |
| event / pause / resume | 5,000 ms |
| stop / destroy | 3,000 ms |

超时 → 把 `{magic, phase, elapsed, id, crc}` 写进 RTC 保留区 → `esp_rom_software_reset_system()`
/ `sys_reboot(SYS_REBOOT_COLD)`。下次启动读到这条记录，把该 app 标成 `CRASHED` 且不自动重开。

**这就是"只跑 AOT + 不能抢占"的真实代价：只能整片复位。** 文档里写得很直白：
"设备上的普通 Xtensa AOT 不能在纯计算循环里被异步打断。回调超过期限时，ESP32-S3 整片复位。"

---

## 5. 图形：三层各管一摊

| 层 | 实现 | 谁用 |
|---|---|---|
| **系统 UI** | LVGL 9.5.0（vendored，带本地补丁） | 桌面、快捷设置、安装进度、首次开机 |
| **APP 绘制** | `aster_gfx_exec` 命令引擎（24 字节定长指令 + 环形缓冲） | 游戏/图形 app |
| **3D 光栅** | `aster_raster565.cpp`（C++ 软光栅，`-O3`） | ABI 4.7 的可选加速 |

**LVGL 只服务系统 UI，不暴露给 app。** SDK 的 `lib/aster/` 里搜不到任何 `lv_` 符号，
app 拿到的是 `aster_surface_*` 句柄和 RGB565 缓冲。

### 5.1 gfx 命令引擎

设计写在 `include/aster/gfx.h` 头注释里，理由很实在：

> 为什么用命令而不是纯 app 侧像素循环：文字需要固件里的 cpfont 字形缓存，
> 精灵需要图像解码器，抗锯齿/混合在固件 C 里用 32 位字填充快 1.5–3 倍。

一帧一次原生调用 `aster_gfx_exec(surface, cmds, n, arena, arena_len, present_w, present_h)`，
固件整批校验（不合法就整体失败、一笔不画）后光栅化，然后推送脏矩形并集。

### 5.2 "图形加速"其实是什么

`CONFIG_ASTER_BOARD_RASTER_ACCEL` 打开后挂的适配器是
`systems/espidf/adapters/raster565_sram/adapter.cmake`，编译的就是
`common/graphics/aster_raster565.cpp`（230 行）——**跑在 SRAM 里的软件光栅**。

```c
/* A foreground VM owns this scratch until it exits. Each 320 x 32 tile
 * uses 40 KiB. The second set is only allocated for paired submissions. */
static raster_scratch_t foreground;
```

"并行"的实现（`port.c`）：

```c
cfg.pin_to_core = 1 - xPortGetCoreID();   // 绑到另一个核
cfg.stack_size = 6144;
cfg.prio = 4;
cfg.thread_name = "aster_raster";
```

主核画第 0 条带，helper 核画第 1 条带，`xSemaphoreTake(worker.done)` 会合，
两个都成功才 `publish_pair` 写回。

**所以 `graphics-accel` 能力的真实含义是"双核并行条带软光栅"，不是硬件加速单元。**
ESP32-P4 的 PPA 确实用上了，但只在 `aster_render/ppa_fill.c` 里给 LVGL 的大面积纯色填充
（`(uint64_t)w * h < 4096` 直接拒绝，只接 ≥4096 像素的块）：

```c
/* P4 acceleration for large opaque rectangular fills. Other tasks continue
 * through LVGL SW, including FLUX's arbitrary-angle fused image transform. */
```

这一点在 SDK 文档里没说谎（只说 profile 名 `ASTER_GFX_ACCEL_RASTER565`，没说是硬件），
但"3D 图形加速接口"这个说法容易让人以为有 GPU。

### 5.3 实测数字（ESP32-S3，240×320）

`docs/reference/gfx-engine.md §6` 有一整套逐 op 直方图，很值得参考：

```
gfx tim: raster=21201 us flush=830 us sum=22031 us  cmds=15 flushed=76800 px
```

| 阶段 | 优化前 | 现在 |
|---|---|---|
| raster 光栅化 | 27.0 ms | 21.2 ms |
| flush 上屏 | 26.5 ms | **0.83 ms** |
| 合计 | 54.2 ms（18 fps） | 22.0 ms（**41 fps**） |

关键的两步都是"省一次内存拷贝"：

1. **panel canvas**：surface 申请 `ASTER_SURFACE_F_PANEL_CANVAS`，固件不给 app 像素内存，
   引擎直接写进面板帧缓冲、写的时候就是 panel 字节序。代价是 app 必须每帧重画整屏
   （双缓冲轮换，只重画脏矩形会留两帧前的残影）。
2. **横向渐变改行优先**：原实现外层列内层行，每写一个像素就跨一个 pitch，对写回式
   cache 是最坏形态；改成先算整行再逐行 `memcpy`，4,168 → 2,615 µs。

还有一条**性能已经到内存带宽地板**的证据：

> CLEAR 已经是 PSRAM 写的硬件地板：153 600 B / 5.0 ms = **30.7 MB/s**，
> 与开机 benchmark 量到的 PSRAM 32 位写带宽 33 MB/s 吻合到 93%。

---

## 6. 包格式与安装：自研容器 + 双槽 A/B

### 6.1 `.ast`（ASTP）

```
+---------------------------+
| Header (64 或 72 字节, LE) |  magic "ASTP", ver=1
+---------------------------+
| manifest (JSON)           |
| app.wasm  (通用)          |  required
| app.aot   (平台相关)      |  optional
| icon      (ASTI)          |
| assets    (ASTR)          |  hdr_size=72 才有
+---------------------------+
```

头部字段表在 `contract/package-format.json` 里是机器可读的（偏移 + 宽度），
SDK 和固件都从这份 JSON 生成校验代码，避免两边手写错位。

签名是 **ECDSA-P256 / SHA-256**，签名块放文件尾（`r||s` 原始格式），
签的是"除签名块以外全部字节"。策略三档：`0` 关、`1` 允许未签名、`2` 必须签名。

### 6.2 双槽安装

```
/SD:/aster/apps/<id>/
  .active0 / .active1     提交记录（24 字节：ASTV + 版本 + 序号 + 槽号 + manifest CRC + 记录 CRC）
  .v0/ .v1/               程序槽：package.ast、app.wasm、app.aot、manifest.json、icon.bin、assets/
  data/                   用户存档（升级不动）
  cache/
```

八步事务（`docs/package-installation.md`）：校验 → 检查忙 → 读两份提交记录 →
清非当前槽并写 `.installing` → 写文件并读回核对 → 保留 data/cache、去掉 `.installing` →
写提交记录并读回 → 刷新注册表。

**A/B 只覆盖程序槽，不覆盖固件。** 固件侧没有 A/B 回滚——这点和 PicoRuby 的
`picoruby-dfu` gem 不同（那个给的是固件 A/B + 掉电安全 + 自动回滚）。

### 6.3 串口传输协议

`ASTERFS 3`，stop-and-wait，命令行 `ASTERPING` / `ASTERPUT`，每 512 B 一个 ACK。
CSI 那段注释解释了为什么要这样：等下一个 USB packet 时短轮询并让出 CPU，
避免每个 64 字节包产生 1 ms 等待（`docs/architecture.md` §原生字号）。

---

## 7. 模拟器：两条路，都挺正

`aster-sim` 有两套完全不同的实现：

| 路径 | 技术 | 干什么 |
|---|---|---|
| **Node.js 主机** | 原生 `WebAssembly.Module` + 手写 env 导入（`src/host.js`） | 只执行 `.ast` 里的 WASM，headless 跑 N 帧截图，可自动化回归 |
| **桌面模拟器** | PySide6 + 把固件源码直接编进原生核心 | 跑真 Launcher / 下拉设置 / 首次开机 |

桌面那条的关键在 `desktop/native/CMakeLists.txt`：

```cmake
include("${ASTER_FIRMWARE}/common/sources.cmake")
file(GLOB_RECURSE LV_SOURCES "${ASTER_FIRMWARE}/third_party/lvgl/src/*.c")
add_executable(aster-desktop-core ... "${UI}/launcher/flux.c" "${UI}/qpanel.c" ...)
```

**它真的把固件的 UI 源码和 LVGL 编进了 PC 程序**，所以桌面模拟器的布局和真机同源。
而 app 仍然在独立进程里跑 WASM（Node），通过 bridge 通信。

这个"UI 同源、app 解释执行"的组合比"整机模拟"省事得多，也是它能做录屏 MP4 的原因。

---

## 8. 对我们（RP2350 + SID）的意义

### 8.1 它验证了什么

上一篇 [框架横评 §10](框架横评_单片机开发生态.md) 的判断在这里全部成立：

| 那篇的结论 | Aster 的实证 |
|---|---|
| WASM 适合业务热加载 | ✅ 18 个应用，装 SD 卡、桌面启动、增删不重烧固件 |
| AOT 后接近原生 | ✅ ESP32-S3 240×320 上跑 UI 41 fps，P4 上跑 3D 场景 |
| 沙箱 + 内存隔离 | ✅ 152 个导入全在 `aster_native.c` 里做指针校验，"Nothing trusts the app" |
| **不解决实时** | ✅ 全文找不到任何 1 µs 级时序能力；AOT 连循环都靠 shared-memory hack 才可中断 |

它同时也是一份"**WASM 运行时在 MCU 上要付出什么代价**"的清单：
只能跑 AOT、必须单 app、卡死只能整片复位、AOT 失败模式静默。

### 8.2 可以直接搬的三件

**① AOT 可中断的 shared-memory hack（`sdk/tools/aot_memory.py`）**

如果哪天要在业务层跑 WASM，这是绕开"WAMR 2.4.3 只对 shared memory 发 loop poll"的现成办法。
几十行 Python，改 section 5 的 flags，不动源码。

**② 双核并行条带光栅（`raster565_sram/port.c`）**

它和我们 Core 1 的思路是同一个：**确定性重活绑到固定核，主核不碰**。
Aster 把它用在渲染（`pin_to_core = 1 - xCoreID`），我们用在 SID 总线时序。
差别在于他们只需要"两个核各画一半"，我们需要"1 µs 精度"，所以他们可以用 semaphore
会合，我们必须自旋。

**③ 契约版本化（`contract/` + `lock.json` + `export_contract.py`）**

固件和 SDK 完全不共享源码，靠 ABI 号 + 每个头文件的 SHA-256 锁关联。
这对我们那套"主系统只负责加载 APP、不预设契约"的想法是个现成的工程范式——
**不预设 API 内容，但预设 API 的版本化机制**。

### 8.3 不能搬的

- **只跑 AOT、无解释器**：我们如果要热加载，未必需要 AOT（编译要 60–90 s，
  比 NuttX ELF 那条线还慢），而且 AOT 让"跨架构"变成"每架构各编一份"。
- **watchdog 整片复位兜底**：SID 演奏中复位就是断音。我们宁可"app 崩了音乐继续"。
- **PSRAM 执行**：RP2350A 板上根本没有 PSRAM（只有 520 KB SRAM），
  这条路线对我们不存在——这也是为什么 NuttX 的 XIPFS 那条更贴合我们的板子。

### 8.4 一句话

**Aster 是"WASM 业务层热加载"这条路上目前最完整的一个公开实现**，
它的架构（原生实时域 + 托管业务域）和我们要做的方向一致；
但它整篇没有一个字在解决实时，因为它服务的场景（掌机、播放器、模拟器）
不需要 1 µs 时序。**我们的 Core 1 仍然得自己写。**

---

## 9. 参考位置

| 路径 | 内容 |
|---|---|
| `refs/aster/aster-firmware/docs/architecture.md` | 分层边界、双后端、运行期显示切换 |
| `refs/aster/aster-firmware/systems/zephyr/runtime/aster_runtime.c` | 运行时核心（1,628 行） |
| `refs/aster/aster-firmware/systems/zephyr/runtime/aster_native.c` | 152 个导入的实现（3,133 行） |
| `refs/aster/aster-firmware/systems/zephyr/runtime/aster_watchdog.c` | 超时复位 + RTC 保留记录 |
| `refs/aster/aster-firmware/systems/espidf/adapters/raster565_sram/port.c` | 双核并行条带光栅 |
| `refs/aster/aster-firmware/docs/reference/gfx-engine.md` | §6 逐 op 直方图、§7 AOT 地雷 |
| `refs/aster/aster-firmware/docs/package-installation.md` | 双槽安装八步 |
| `refs/aster/aster-sdk/tools/aot_memory.py` | AOT 可中断改造 |
| `refs/aster/aster-sdk/tools/build.py` | 编译 + wamrc 参数 |
| `refs/aster/aster-sdk/contract/api.json` | 152 个导入的机器可读清单 |
