#!/usr/bin/env python3
"""一次性把 NuttX 上所有能直接控制硬件的接口全部打开。

原则：
  1. 凡是 rp23xx 有的外设，驱动 + 字符设备 + nsh 工具，全开。
  2. 引脚冲突的（PWM 抢 GPIO0/6、SPI0 抢 0-23、UART 抢 0/1...），
     要么指向本板空闲脚，要么设 -1 关掉输出但保留驱动和 /dev 节点。
  3. v1.9 裸机用过的能力（GPIO / PIO / WS2812 / 定时器）必须有对应物。

引脚占用现状（NuttX 侧，非裸机）：
  16 WS2812 | 17 I2C0-SCL | 20 I2C0-SDA | 25 板载 LED（已拉黑）
  23 SMPS_MODE | 24 VBUS | 29 VSYS —— 系统脚，不动

给 SPI1 / I2C1 / UART 挑的是本板相对空闲的脚：
  SPI1 = RX 28 / CS 25 / SCK 26 / TX 27
  I2C1 = SDA 26 / SCL 27   ← 与 SPI1 冲突，故 I2C1 只用驱动不占脚
  （两者只能选一个占脚；I2C1 默认脚 6/7，这里改成不开）

用法：python3 cfg_all.py <nuttx/.config>，然后 make olddefconfig。
"""
import io
import re
import sys

CFG = sys.argv[1] if len(sys.argv) > 1 else ".config"

WANT = {
    # ================= 总线：I2C / SPI / I2S =================
    'CONFIG_I2C': 'y',
    'CONFIG_I2C_DRIVER': 'y',          # /dev/i2c0
    'CONFIG_I2C_RESET': 'y',
    'CONFIG_RP23XX_I2C': 'y',
    'CONFIG_RP23XX_I2C0': 'y',
    'CONFIG_RP23XX_I2C_DRIVER': 'y',
    'CONFIG_RP23XX_I2C0_SDA_GPIO': '20',
    'CONFIG_RP23XX_I2C0_SCL_GPIO': '17',

    'CONFIG_SPI': 'y',
    'CONFIG_SPI_DRIVER': 'y',          # /dev/spi0, spi1
    'CONFIG_RP23XX_SPI': 'y',
    'CONFIG_RP23XX_SPI0': 'y',
    'CONFIG_RP23XX_SPI1': 'y',
    'CONFIG_RP23XX_SPI_DMA': 'y',
    'CONFIG_RP23XX_SPI_DRIVER': 'y',
    # SPI0 的合法脚全被 SID/WS2812 占了，指向 0/1/2/3 只为让驱动有个值；
    # 接线时不要用 SPI0，用 SPI1（下面那组空闲脚）。
    'CONFIG_RP23XX_SPI0_RX_GPIO': '0',
    'CONFIG_RP23XX_SPI0_CS_GPIO': '1',
    'CONFIG_RP23XX_SPI0_SCK_GPIO': '2',
    'CONFIG_RP23XX_SPI0_TX_GPIO': '3',
    # SPI1：28/26/27 空闲，CS 用 25（板载 LED 脚，已拉黑，可挪用）
    'CONFIG_RP23XX_SPI1_RX_GPIO': '28',
    'CONFIG_RP23XX_SPI1_CS_GPIO': '25',
    'CONFIG_RP23XX_SPI1_SCK_GPIO': '26',
    'CONFIG_RP23XX_SPI1_TX_GPIO': '27',

    'CONFIG_I2S': 'y',
    'CONFIG_RP23XX_I2S': 'y',
    'CONFIG_RP23XX_I2S_DATALEN': '16',
    'CONFIG_RP23XX_I2S_DATA': '15',
    'CONFIG_RP23XX_I2S_CLOCK': '18',

    # ================= 串口 =================
    'CONFIG_RP23XX_UART0': 'y',
    'CONFIG_RP23XX_UART0_TX_GPIO': '0',
    'CONFIG_RP23XX_UART0_RX_GPIO': '1',
    'CONFIG_RP23XX_UART1': 'y',
    'CONFIG_RP23XX_UART1_TX_GPIO': '4',
    'CONFIG_RP23XX_UART1_RX_GPIO': '5',

    # ================= PWM：全 12 通道，输出脚设 -1 =================
    # 只注册 /dev/pwmN，不抢引脚；要真输出时在 app 里重新指定。
    'CONFIG_PWM': 'y',
    'CONFIG_RP23XX_PWM': 'y',
    'CONFIG_RP23XX_PWM_MULTICHAN': 'n',
    'CONFIG_RP23XX_PWM_NCHANNELS': '1',
    'CONFIG_RP23XX_PWM0': 'y',
    'CONFIG_RP23XX_PWM0A_GPIO': '-1',
    'CONFIG_RP23XX_PWM1': 'y',
    'CONFIG_RP23XX_PWM1A_GPIO': '-1',
    'CONFIG_RP23XX_PWM2': 'y',
    'CONFIG_RP23XX_PWM2A_GPIO': '-1',
    'CONFIG_RP23XX_PWM3': 'y',
    'CONFIG_RP23XX_PWM3A_GPIO': '-1',
    'CONFIG_RP23XX_PWM4': 'y',
    'CONFIG_RP23XX_PWM4A_GPIO': '-1',
    'CONFIG_RP23XX_PWM5': 'y',
    'CONFIG_RP23XX_PWM5A_GPIO': '-1',
    'CONFIG_RP23XX_PWM6': 'y',
    'CONFIG_RP23XX_PWM6A_GPIO': '-1',
    'CONFIG_RP23XX_PWM7': 'y',
    'CONFIG_RP23XX_PWM7A_GPIO': '-1',
    'CONFIG_RP23XX_PWM8': 'y',
    'CONFIG_RP23XX_PWM8A_GPIO': '-1',
    'CONFIG_RP23XX_PWM9': 'y',
    'CONFIG_RP23XX_PWM9A_GPIO': '-1',
    'CONFIG_RP23XX_PWM10': 'y',
    'CONFIG_RP23XX_PWM10A_GPIO': '-1',
    'CONFIG_RP23XX_PWM11': 'y',
    'CONFIG_RP23XX_PWM11A_GPIO': '-1',

    # ================= ADC / RNG / RTC / 定时器 =================
    'CONFIG_ADC': 'y',
    'CONFIG_RP23XX_ADC': 'y',
    'CONFIG_RP23XX_ADC_CHANNEL0': 'y',
    'CONFIG_RP23XX_ADC_CHANNEL1': 'y',
    'CONFIG_RP23XX_ADC_CHANNEL2': 'y',
    'CONFIG_RP23XX_ADC_CHANNEL3': 'y',
    'CONFIG_RP23XX_ADC_TEMPERATURE': 'y',

    'CONFIG_RNG': 'y',
    'CONFIG_RP23XX_RNG': 'y',
    'CONFIG_DEV_RANDOM': 'y',

    'CONFIG_RTC': 'y',
    'CONFIG_RP23XX_RTC': 'y',

    'CONFIG_RP23XX_TIMER0': 'y',
    'CONFIG_RP23XX_TIMER1': 'y',
    'CONFIG_TIMER': 'y',

    # ================= DMA =================
    'CONFIG_DMA': 'y',
    'CONFIG_RP23XX_DMAC': 'y',

    # ================= SD 卡（SPI 模式）=================
    'CONFIG_MMCSD': 'y',
    'CONFIG_MMCSD_SPI': 'y',
    'CONFIG_RP23XX_SPISD': 'y',
    'CONFIG_RP23XX_SPISD_SPI_CH': '1',

    # ================= WS2812 / GPIO =================
    'CONFIG_DEV_GPIO': 'y',
    'CONFIG_DEV_GPIO_NSIGNALS': '4',
    'CONFIG_DEV_GPIO_NPOLLWAITERS': '2',
    'CONFIG_GPIO_PROCFS': 'y',
    'CONFIG_EXAMPLES_GPIO': 'y',
    'CONFIG_LEDS_WS2812': 'n',   # 保留原来的 CONFIG_WS2812 那一套
    'CONFIG_WS2812': 'y',
    'CONFIG_WS2812_NON_SPI_DRIVER': 'y',
    'CONFIG_WS2812_LED_COUNT': '4',
    'CONFIG_WS2812_FREQUENCY': '800000',
    'CONFIG_RP23XX_BOARD_HAS_WS2812': 'y',
    'CONFIG_RP23XX_WS2812_GPIO_PIN': '16',
    'CONFIG_RP23XX_WS2812_PWR_GPIO': '-1',

    # ================= 管道 / 内存文件系统 / 日志 =================
    'CONFIG_PIPES': 'y',
    'CONFIG_FS_TMPFS': 'y',
    'CONFIG_RAMLOG': 'y',
    'CONFIG_RAMLOG_NONBLOCKING': 'y',
    'CONFIG_RAMLOG_BUFSIZE': '8192',
    'CONFIG_SYSLOG': 'y',
    'CONFIG_SYSLOG_BUFFER': 'y',
    'CONFIG_SYSLOG_CHARDEV': 'y',
    'CONFIG_SYSLOG_DEVPATH': '"/dev/log"',
    'CONFIG_SYSLOG_INTBUFFER': 'y',

    # ================= nsh 硬件工具 =================
    'CONFIG_SYSTEM_I2CTOOL': 'y',
    'CONFIG_SYSTEM_SPITOOL': 'y',
    'CONFIG_SYSTEM_ADC': 'y',
    'CONFIG_SYSTEM_CPULOAD': 'y',
    'CONFIG_SYSTEM_SYSLOGD': 'y',
    'CONFIG_SYSTEM_FLASH_ERASEALL': 'y',

    # ================= ELF 热加载 =================
    'CONFIG_ELF': 'y',
    'CONFIG_ELF_STACKSIZE': '4096',
    'CONFIG_BINFMT_ELF_RELOCATABLE': 'y',
    'CONFIG_LIBC_ELF_SYSTEM_SYMTAB': 'y',
    'CONFIG_NSH_FILE_APPS': 'y',
    'CONFIG_LIBC_ENVPATH': 'y',

    # ================= 安全网 =================
    'CONFIG_BOARD_RESET_ON_ASSERT': '1',
    'CONFIG_WATCHDOG': 'y',
}

s = io.open(CFG, encoding="utf-8").read()
out = []
seen = set()
for line in s.split("\n"):
    m = re.match(r'^(?:# )?(CONFIG_[A-Z0-9_]+)(?:=(.*))?$', line)
    if m and m.group(1) in WANT:
        out.append('%s=%s' % (m.group(1), WANT[m.group(1)]))
        seen.add(m.group(1))
        continue
    out.append(line)

missing = [k for k in WANT if k not in seen]
if missing:
    out.append('')
    out.append('# ---- 一次性全开，追加项 ----')
    for k in missing:
        out.append('%s=%s' % (k, WANT[k]))

io.open(CFG, "w", encoding="utf-8", newline="\n").write("\n".join(out))
print("覆盖 %d 项，追加 %d 项" % (len(seen), len(missing)))
for k in sorted(missing):
    print("  + %s=%s" % (k, WANT[k]))
