"""Temporary SH1107 scan-clock comparison. Keep the current OLED RAM image."""
from machine import I2C, Pin
from time import sleep


bus = I2C(0, sda=Pin(20), scl=Pin(17), freq=400000)


def clock(value):
    bus.writeto(0x3C, bytes((0, 0xD5, value)))


# main.py and the module's Arduino example use 0x50. The panel specification
# uses 0x80. Both use divide-by-one. Don't change contrast or OLED power.
try:
    for value in (0x50, 0x80, 0x50):
        clock(value)
        print("SH1107 D5 = 0x%02X (6 s)" % value)
        sleep(6)
finally:
    clock(0x50)
