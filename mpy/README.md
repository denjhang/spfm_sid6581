# RP2350 · Windows 原生 MicroPython 开发

默认构建 MicroPython 1.26.1、RP2350 ARM Secure 的两种容量。两版使用相同的 Pico 2 引脚定义、时钟和启动配置。LUMEN 以独立模块部署在文件系统中。板端负责 UI、旋钮、USB CDC 投屏和可选的单 SID 卡槽输出。原 HID 和 Core 1 播放器尚未迁移。

| Flash | 固件输出 | LittleFS2 偏移区间 | 原始分区容量 |
|---|---|---|---|
| 4 MiB | `build/mpy-firmware/spfm-pico2-4M.uf2` | [1, 4) MiB | 3 MiB |
| 16 MiB | `build/mpy-firmware/spfm-pico2-16M.uf2` | [1, 16) MiB | 15 MiB |

**首次迁移前备份整片 Flash。** 启动脚本在挂载失败时会格式化 LittleFS2 区域，可能覆盖原 NuttX 数据。两版均为固件保留前 1 MiB。UF2 只含固件，文件大小不代表 Flash 容量。

## 在项目根目录的 PowerShell 中执行

版本固定，升级需明确安排。仅首次 setup 缺少安装包时需要下载。日常 build 不调用 setup、pip、git pull 或子模块更新，配置时禁用 CMake FetchContent 下载。首次构建记录主要工具的路径、文件大小和修改时间到 build/mpy-tools/local-tools.json。检测到变化时停止构建，优先恢复原工具。仅在主动迁移工具链时另存旧记录并重新建立基线。该检测不覆盖系统库和 SDK 头文件，改动公共头文件仍可能引发大量重编。

本机工具链位于 D:\msys64，可通过环境变量 MSYS_ROOT 更改。使用 mingw64 的 CMake、Ninja，ucrt64 的 ARM GCC、picotool 及其 CMake 包，另需 Python 3.11+、pip、curl.exe、tar.exe。预览还需 mpremote。工具均运行在 Windows 上。

```powershell
python mpy/setup.py
python mpy/dev.py build
python mpy/dev.py build -j 2
python mpy/dev.py stats
```

首次安装会下载并校验 MicroPython 源码包、ccache 4.14.4，安装配套的 mpy-cross 1.26.1.post2 到 build/mpy-tools。只在这个独立源码副本中适配 CMake 规则。一次 build 依次构建 4M、16M，避免同时启动两套 Ninja 使并行度翻倍。两个目标独立使用 build/mpy-pico2 和 build/mpy-pico2-16m，共用 build/mpy-tools/cache。构建脚本核对链接映射和固件大小后输出两份带容量的 UF2。更改 CMake 配置时执行 `python mpy/dev.py build --configure`。

## 软件复位与烧录

构建不会自动烧录。只连接一块目标板，优先经软件进入 BOOTSEL。原 NuttX 固件可用 `nuttx-build/tools/hidbootsel.exe`，进入 BOOTSEL 后用 picotool save -a -v 备份到独立的 .bin 文件，并核对长度。已运行 MicroPython 时用实际串口替换 COM7。

```powershell
# MicroPython 正常运行时，软件进入 BOOTSEL 后自动选容量、校验、重启
python mpy/dev.py flash --port COM7
# 若已经在 BOOTSEL，直接执行这一条
python mpy/dev.py flash
```

两条命令择一执行。固件取自最近构建的输出目录。设备失去响应时先核实设备标识和物理端口，必要时使用 Windows 端口循环工具 hubcycle.exe，避免重置其他设备。实际能否切断 VBUS 取决于集线器硬件。

默认 Ninja 同时执行 3 个任务，构建进程使用低于正常的优先级。需要更多前台资源时用 -j 2，想测试吞吐量时可用 -j 4。并行度限制任务数，不能保证固定的 CPU 百分比。C/C++ 编译共用 5 GiB 上限的 ccache，汇编、链接和生成 UF2 仍需单独执行。

日常改 Python 直接用 run 或 watch，不调用 build。改 C 后直接 build，不清目录。两个目标共用 build/mpy-tools/build-epoch.txt 记录的首次构建日期，避免第二天仅因 mpversion.h 日期更新而重新预处理所有源文件。需要指定发布日期时可显式传入 SOURCE_DATE_EPOCH。检查刚烧录的分区和文件读写可执行 `python mpy/dev.py run mpy/check_board.py --port COM7`。

## 同步模拟器 UI

执行一次 setup 安装固定版本 pyelftools 0.32。日常更新不用重新构建 UF2。先在模拟器切回本机模拟释放串口，再执行以下命令。指定端口时会同步板上的 lumen.mpy、sid_bus.py 和 main.py，并重启板子。省略端口时只编译模块。

```powershell
python mpy/dev.py ui --port COM10
nuttx-build/simimgui/bin/OledSimulator.exe --mpy=COM10
```

也可在左栏「连接模式」选择 MPY，填写 COM 编号，点「投屏」。右栏文件浏览器点击 SID 即由 PC 播放。板端启动动画、轮播菜单、钢琴、子曲和文件列表直接使用模拟器的 oled_ui.c、LUMEN、字体及面板坐标变换。修改这些源码后，PC 端也要用 Ninja 更新 OledSimulator。保留上游 LUMEN 的 AGPL 授权及源码。

原生模块用 ARM GCC 链接，由当前版本的 mpy_ld 打包为 armv7emsp 模块。原生代码与固定的 MicroPython ABI 配套。Ninja 单独跟踪 UI 源文件，不清理固件缓存。COM10 是本机 16 MiB 板实测端口，其他设备请替换。I2C0 使用 GP20/GP17，编码器 CLK/DT/SW 使用 GP18/GP19/GP22。按 Ctrl+C 可返回 REPL。

LUM1 协议在 USB CDC 上一问一答。PC 发方向、SW 电平、钢琴样式、页面请求和共享头 mirror_shm.h 定义的元数据与寄存器快照，列表只在变化时发送。板端回传导航意图、页面状态和 2048 字节屏幕帧。改共享结构布局后须同步更新两端。该快照只用于显示，不能用于驱动需要微秒时序的真实 SID。

### 播放模式和旋转

电脑左栏连接 MPY，中央显示逻辑画面，右栏文件浏览器、历史文件夹、日志和面板状态各自折叠。在板端或投屏遥控进入 Settings → Output，短按切换。输出选择存入板上的 output.cfg，首次使用为 PC EMU。Settings → Display → Rotation 单独保存在 rotation.cfg，默认 90°。重新同步 UI 保留这两个文件。

| Output | 播放路径 |
|---|---|
| PC EMU | 板端控制 PC 播放器，声音走 PC 声卡，不占用卡槽 GPIO。 |
| Hardware | PC 的 libsidplayfp 捕获每一次写入并按 PHI2 周期编码。板端用 PIO0 的 SM0/SM1 和两路 DMA 驱动卡槽 0，PC 声卡停止。暂限单 SID。 |

两种模式都需要电脑提供曲库。切换模式会从当前子曲开头重新播放。播放器页转动旋钮移动光标，短按确认。按住约 0.75 秒松开在文件和子曲之间切换。按住转动直接切文件，松手不会重复确认。沿用共享结构的列表上限，最多显示 64 个文件和 16 个子曲。

### 状态栏

上位机连上 MPY 的第一帧即下发 Windows 时间和本地时区偏移，之后每秒更新，无需播放歌曲。断开后从上次校时继续走时，重新上电、尚未同步时显示 `--:--`。只接 USB 电源不会取得电脑时间。

按[板载资源表](../docs/板载资源_RP2350A.md)和[主板原理图第 1 页](../refs/rp2350/主板原理图.pdf)，GP24 检测 VBUS。有电时显示 USB 图标，连接上位机后填实左端。GP29 为 ADC3，Q1 导通时 R9、R10 和 R11 均为 100 kΩ，下臂近似为 R10 与 R11 并联。按 3.3 V 参考和 3 倍系数估算 VSYS，每 250 ms 采样并平滑。未用万用表校准，读数仅作参考。电脑本机模拟没有实体采样，显示 `VSYS --.--V`。

硬件模式沿用原板 GP0–7 数据、GP8–10 控制、GP11 方向、GP12/13 片选、GP14 PHI2、GP21 复位。确认接线匹配再使用。L2 请求在四字节控制头后增加命令、两字节小端长度及一批四字节 PIO 字，每字为等待周期低字节、高字节、寄存器号加一、数据。寄存器字段为零表示纯等待。每次总线写入至少占 18 个 PHI2 周期，过密的写入顺延。右栏面板状态显示 DMA 欠载或总线错误。断开连接会停卡槽，重新连接由板子重新报告模式。

### 实板回归

使用两个文件的测试目录，按扫描顺序分别为 R-Type.sid 和 Robots.sid。保留原始文件名和扩展名。板端停在初始主页、旋转 90°，关闭占用串口的程序。在已经配置过的模拟器目录用 MinGW64 的 Ninja 构建可选测试。最后一个参数是连续检查的秒数，可省略。改为 `--list` 则打印目录并把板端回传的文件列表画面保存为 mpy_files.bin。

```powershell
ninja -C nuttx-build/simimgui -j 2 MpyNavigation
New-Item -ItemType Directory -Force build/nav-original
Copy-Item sid/org/R-Type.sid,sid/org/Robots.sid -Destination build/nav-original
nuttx-build/simimgui/bin/MpyNavigation.exe 10 (Resolve-Path build/nav-original/R-Type.sid).Path 12
```

运行 `MpyNavigation.exe 10 --idle` 可检查空闲校时并保存板端画面。以下测试完全不需要板子，使用 Windows 实际音频后端，分别检查两次直接点播、一次文件列表确认、一次按住转轮和一次切子曲。五次操作应恰好打开五次播放器和五次音频设备。

```powershell
ninja -C nuttx-build/simimgui -j 2 PcPlayback
nuttx-build/simimgui/bin/PcPlayback.exe (Resolve-Path build/nav-original/R-Type.sid).Path (Resolve-Path build/nav-original/Robots.sid).Path
```

仅在**未插 SID** 且原板接线匹配的测试台上可执行 `mpremote connect COM10 run mpy/check_sid_bus.py`。它会主动驱动总线，借另一组 PIO 从 MCU 引脚回采 PAL 和 NTSC 的地址和数据，不能验证电平转换器后端或模拟音频。结束后执行 `mpremote connect COM10 reset` 恢复应用。

### 屏幕与投屏刷新

SH1107 保持 400 kHz。原生模块按物理旋转后的页面寻找连续变化区域，合并相距不超过七个字节的区段。单独一路 DMA 向 I2C0 的 DATA_CMD 写入命令和数据。上一批尚未发完时保留最新帧，结束后重新比较变化。硬件模式下琴键追踪 PIO 消费进度，避免提前显示下一批已缓存的音符。电脑只在元数据变化时重发完整曲名、目录及芯片信息，普通帧只传有效芯片的寄存器影子。

右栏面板状态分别报告投屏接收帧率和屏幕每秒完成的更新次数。静止画面可以为零次更新。128×128 单色整屏有 2048 字节，400 kHz 含应答位传送整屏至少需要 46 ms。约 60 fps 是投屏和局部动画的目标，整屏翻页受 I²C 带宽限制。电路与声音排查见 [SH1107 模组](SH1107.md)。

## 临时脚本

在已运行 MicroPython 且接线相符的测试板上，把 COM7 换为实际串口。运行前关闭占用该串口的工具。

```powershell
python mpy/dev.py run mpy/check_board.py --port COM7
python mpy/dev.py watch my_test.py --port COM7
```

watch 启动后先运行一次，保存内容变化后等待约 180 ms 合并事件，再通过 mpremote run 临时执行。允许软重启。脚本绘制首帧后应返回，按 Ctrl+C 退出监听。此阶段只监听一个文件，不持久写入应用，不自动同步导入的模块。屏幕使用 I2C0、SDA GP20、SCL GP17、400 kHz、地址 0x3C。

## 性能记录与维护

2026-12-17，i3-10100T，-j 3。首次成功构建为 330.36 秒，测于拆分 QSTR 规则之前。下表为 4 MiB 单目标的一次测试，耗时受后台负载和缓存影响。

| 操作 | 耗时 | 检查结果 |
|---|---:|---|
| 无改动构建 | 1.90 s | 无 C 重编 |
| 修改 machine_adc.c 的输出文本 | 11.10 s | 仅 2 个预处理单元、1 个 C 对象重建，UF2 变化 |
| 恢复文本 | 9.84 s | UF2 SHA-256 与修改前相同 |

Windows 命令行长度有限。spfm-qstr.cmake 将预处理按源文件拆开，GCC 的依赖文件同时跟踪头文件。qstr.py 保留 1.26.1 的 makeqstrdefs.py 所需源位置及宏行，内容一致时不改写合并文件。升级上游时要核对新的宏类别及规则，并重新比对 QSTR、模块注册、根指针、压缩文本四类输出。日常 Python 页面不经过这条链路。

完整迁移范围见[设计文档](../docs/架构分析/MicroPython快速迭代与功能迁移设计.md)。
