#!/bin/bash
set -e
export PATH=/home/administrator/picotool/build:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
REPO=/mnt/e/working/zcode-projects/spfm_sid6581
NUTTX=/home/administrator/nuttx-ws/nuttx

cd "$NUTTX"
cp "$REPO/nuttx-build/nuttx-usbnsh-all.config" .config
python3 "$REPO/nuttx-build/tmp/cfg_all.py" .config
make olddefconfig 2>&1 | tail -20
echo "=== 关键项解析结果 ==="
grep -E "^CONFIG_(I2C|SPI|I2S|PWM|ADC|RNG|RTC|TIMER|DMA|PIPES|FS_TMPFS|RAMLOG|SYSLOG|MMCSD|RP23XX_(I2C0|SPI0|SPI1|I2S|PWM0|ADC|RNG|RTC|TIMER0|TIMER1|SPISD|UART0|UART1)|WS2812|DEV_GPIO|ELF|EXAMPLES_GPIO|SYSTEM_(I2CTOOL|SPITOOL|ADC))?" .config 2>/dev/null | head -60
