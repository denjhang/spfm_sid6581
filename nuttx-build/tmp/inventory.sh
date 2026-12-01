#!/bin/bash
N=/home/administrator/nuttx-ws/nuttx
echo "=== 已启用的外设与驱动 ==="
for s in ANALOG ADC RTC TIMER PWM SPI I2C I2S DMA PIPES FS_TMPFS RAMLOG SYSLOG MMCSD \
         RP23XX_UART0 RP23XX_UART1 RP23XX_SPI0 RP23XX_SPI1 RP23XX_I2C0 \
         RP23XX_PWM0 RP23XX_PWM7 RP23XX_ADC RP23XX_RNG RP23XX_RTC \
         RP23XX_TIMER0 RP23XX_TIMER1 RP23XX_SPISD RP23XX_I2S \
         WS2812 DEV_GPIO ELF BINFMT_ELF_RELOCATABLE LIBC_ELF_SYSTEM_SYMTAB \
         SYSTEM_I2CTOOL SYSTEM_SPITOOL SYSTEM_SYSLOGD SYSTEM_CPULOAD; do
  printf "%-32s %s\n" "$s" "$(grep -E "^(# )?CONFIG_${s}(=| is not set)" $N/.config | head -1)"
done
echo
echo "=== 大小 ==="
arm-none-eabi-size $N/nuttx | tail -1
