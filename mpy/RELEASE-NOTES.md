# RPFM · MicroPython v1.0

本版将 RP2350 板端、SH1107 界面和 Windows 上位机配套发布。只在电脑播放时，解压 `spfm_sid6581-mpy-v1.0-bin.zip`，运行 `OledSimulator.exe` 即可。

## 更新内容

- 板端和模拟器共用 LUMEN 界面。SH1107 通过 I²C 和 DMA 发送变化区域，旋转角度和输出模式断电保存。
- 上位机采用左右侧栏和中央画面，支持 USB 投屏、远控、文件名和子曲同步。板端连上上位机即校时，显示 USB 状态和 VSYS 估算值。
- 修复纯 PC 模式下从列表选曲或按住旋钮切文件时，开头播放约四分之一秒又从头播放的问题。
- 默认 PC EMU 由电脑发声。Hardware 模式由电脑生成寄存器流，板端通过 PIO 和 DMA 输出到卡槽 0，目前仅支持单 SID。两种模式均需电脑提供曲库。

## 安装板端

首次迁移请备份 Flash。挂载失败时 MicroPython 可能格式化文件系统，原有数据会丢失。请按实际 Flash 容量选择 `firmware` 中的 4M 或 16M UF2，进入 BOOTSEL 后复制对应文件。已运行本版配套固件时，更新界面只需同步应用文件。

UF2 只包含 MicroPython 1.26.1。安装应用时先关闭占用串口的程序，在二进制包解压目录运行以下 PowerShell 命令。需要已安装 mpremote，请把 COM10 改成实际端口。

```powershell
mpremote connect COM10 fs cp board/lumen.mpy :lumen.mpy + fs cp board/sid_bus.py :sid_bus.py + fs cp board/main.py :main.py + reset
.\OledSimulator.exe --mpy=COM10
```

切到 Hardware 前请核对卡槽接线和电平。16M 实板已验证投屏、校时和切曲，4M 已构建，未做本轮实板验证。硬件模式尚未验证实际 SID 模拟音频输出。

## 源码与构建

`spfm_sid6581-mpy-v1.0-src.zip` 包含板端、上位机和共享界面源码。Windows 构建说明见 `mpy/README.md`。上位机使用 MSYS2 MinGW64 的 CMake 和 Ninja，在源码包根目录执行以下命令。可选的 HVSC 元数据库未随源码包分发，缺少时自编译版的曲名信息会受限。

```powershell
cmake -S nuttx-build/simimgui -B build/sim -G Ninja
cmake --build build/sim --target OledSimulator -j 2
```

LUMEN 采用 AGPL-3.0，许可证随包提供。源码和后续更新见 [mpy-v1.0](https://github.com/denjhang/spfm_sid6581/tree/mpy-v1.0)。
