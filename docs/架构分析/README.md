# 架构分析索引

本项目迁移设计见 [MicroPython 快速迭代与功能迁移设计](MicroPython快速迭代与功能迁移设计.md)，涵盖 Windows 部署、屏幕预览、投屏远控兼容和音频验收。

外部项目与生态的调研、选型、对比。**不含本项目自己的接线与实现**（那在 `接线/` 和各主题文档里）。

| 文件 | 对象 | 一句话结论 |
|---|---|---|
| [Aster_技术栈分析.md](Aster_技术栈分析.md) | Aster（ESP32 上的 WAMR 应用系统） | ESP-IDF/Zephyr + WAMR，只跑 AOT、无 XIP，APP 装 SD 卡免重烧 |
| [NanoDrive_架构分析.md](NanoDrive_架构分析.md) | NanoDrive / Fujix1 全家桶 | FreeRTOS 只用四种原语；Core1 恒 1 个任务；调度器只吐 Action |
| [NuttX_原地执行与NSH对手.md](NuttX_原地执行与NSH对手.md) | NuttX 的 XIP 与 NSH | XIP 只留只读段；NSH 106 命令 + 管道，Zephyr/RT-Thread 都没有 |
| [NuttX热加载的竞争对手.md](NuttX热加载的竞争对手.md) | 热加载这条路上的对手 | 唯一真对手是 ubiqos；其余全拷进 RAM，RP2350A 无 PSRAM 只剩 XIP |
| [框架横评_单片机开发生态.md](框架横评_单片机开发生态.md) | NuttX / Zephyr / RT-Thread / uC-OS 等 | 横向对比规模、文档、生态热度 |
| [框架选型_四家对比.md](框架选型_四家对比.md) | 四家 RTOS 的选型 | 与本项目需求逐条对照 |
| [分析_STC32G上RTOS的可行性.md](分析_STC32G上RTOS的可行性.md) | STC32G + RTOS | 资源与中断约束下的可行性 |
| [选型_ESP32与PicoRuby对比.md](选型_ESP32与PicoRuby对比.md) | ESP32 与 PicoRuby | 运行时 vs OS 的路线差别 |
| [总线隔离_开源方案调研.md](总线隔离_开源方案调研.md) | 开源的总线隔离/适配方案 | 与本项目 SPI 隔离方案的关系 |
| [总线隔离_SPI化方案.md](总线隔离_SPI化方案.md) | **本项目**的 SPI 隔离方案设计 | 与 `接线/B_595_165隔离/` 配套的论证 |
| [路线规划_从适配器到硬件音序器.md](路线规划_从适配器到硬件音序器.md) | **本项目**的路线与功能划分 | 适配器证明等价 → P4 主板做硬件音序器 |

> 接线类文档见 [../接线/README.md](../接线/README.md)。
