#!/usr/bin/env python3
"""Turn nuttx-usbnsh-all.config into the one-shot 'everything exposed' baseline.

Every option set here exists so that a later change to an app, a pin, a screen
or an LED needs no firmware flash.  Run inside WSL on a .config copy, then
`make olddefconfig` to let Kconfig resolve depends/selects.
"""
import io
import re
import sys

CFG = sys.argv[1] if len(sys.argv) > 1 else '.config'

# symbol -> value (None means "set =y")
WANT = {
    # ---- GPIO: every line as /dev/gpioN, driven from NSH or an app ----
    'CONFIG_DEV_GPIO': 'y',
    'CONFIG_DEV_GPIO_NSIGNALS': '4',
    'CONFIG_DEV_GPIO_NPOLLWAITERS': '2',
    'CONFIG_GPIO_PROCFS': 'y',
    'CONFIG_EXAMPLES_GPIO': 'y',
    'CONFIG_EXAMPLES_GPIO_PRIORITY': '100',

    # ---- I2C0 on GPIO20/GPIO17, exposed as /dev/i2c0 ----
    'CONFIG_I2C': 'y',
    'CONFIG_I2C_DRIVER': 'y',
    'CONFIG_RP23XX_I2C': 'y',
    'CONFIG_RP23XX_I2C0': 'y',
    'CONFIG_RP23XX_I2C_DRIVER': 'y',
    'CONFIG_RP23XX_I2C0_SDA_GPIO': '20',
    'CONFIG_RP23XX_I2C0_SCL_GPIO': '17',

    # ---- 4 WS2812 on GPIO16 as /dev/leds0 (PIO + DMA, no SPI) ----
    'CONFIG_DMA': 'y',
    'CONFIG_WS2812': 'y',
    'CONFIG_WS2812_NON_SPI_DRIVER': 'y',
    'CONFIG_WS2812_LED_COUNT': '4',
    'CONFIG_WS2812_FREQUENCY': '800000',
    'CONFIG_RP23XX_BOARD_HAS_WS2812': 'y',
    'CONFIG_RP23XX_WS2812_GPIO_PIN': '16',
    'CONFIG_RP23XX_WS2812_PWR_GPIO': '-1',

    # ---- ELF modules can call kernel symbols (PIO, GPIO, I2C, DMA) ----
    'CONFIG_ELF': 'y',
    'CONFIG_LIBC_ELF_SYSTEM_SYMTAB': 'y',
    'CONFIG_BINFMT_ELF_RELOCATABLE': 'y',
}

DROP = [
    # Anything the settings above must not be shadowed by
]

s = io.open(CFG, encoding='utf-8').read()
lines = s.split('\n')

out = []
seen = set()
for line in lines:
    m = re.match(r'^(?:# )?(CONFIG_[A-Z0-9_]+)(?:=(.*))?$', line)
    if m:
        sym = m.group(1)
        if sym in WANT:
            val = WANT[sym]
            out.append('%s=%s' % (sym, val))
            seen.add(sym)
            continue
        if sym in DROP:
            continue
    out.append(line)

missing = [k for k in WANT if k not in seen]
if missing:
    out.append('')
    out.append('# ---- added by all-in-one baseline ----')
    for k in missing:
        out.append('%s=%s' % (k, WANT[k]))

io.open(CFG, 'w', encoding='utf-8', newline='\n').write('\n'.join(out))
print('set %d symbols, appended %d missing' % (len(seen), len(missing)))
for k in sorted(missing):
    print('  + %s=%s' % (k, WANT[k]))
