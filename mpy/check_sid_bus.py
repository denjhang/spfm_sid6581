"""Bench only. Run with no SID fitted. Sample GP0..10 at each WR# falling edge."""
import rp2, time, struct
from machine import Pin
from sid_bus import Slot
@rp2.asm_pio(in_shiftdir=rp2.PIO.SHIFT_LEFT, fifo_join=rp2.PIO.JOIN_RX)
def sample():
    wait(1, gpio, 8)
    wait(0, gpio, 8)
    in_(pins, 11)
    push(block)
for ntsc in (False,True):
    slot = Slot(ntsc, defer=True)
    monitor = rp2.StateMachine(4,sample,in_base=Pin(0))
    monitor.active(1)
    try:
        def packet(i):
            return struct.pack("<HBB", 9999, i+1, (0xA5 + i) & 255)
        first = b''.join(packet(i) for i in range(12))
        second = b''.join(packet(i) for i in range(12,24))
        slot.push(first)
        slot.push(second)
        t = time.ticks_us()
        slot.start()
        vals = []
        while len(vals)<48 and time.ticks_diff(time.ticks_us(),t)<320000:
            if monitor.rx_fifo():
                vals.append(monitor.get() & 2047)
        elapsed=time.ticks_diff(time.ticks_us(),t)
        print(ntsc,elapsed,len(vals),vals[:6],vals[-4:])
        assert slot.registers()[:24] == bytes(range(0xa5, 0xa5 + 24))
        for i in range(24):
            assert vals[2*i]==0x200+i and vals[2*i+1]==0x600+0xa5+i
        assert abs(elapsed-24*10017*1000000/(1022730 if ntsc else 985248))<2000
    finally:
        monitor.active(0)
        slot.close()

# A short transfer can finish before the next block is queued. Verify
# subsequent blocks are triggered even when the previous DMA is idle.
slot = Slot(False)
try:
    for i in range(3):
        slot.push(b'\xff\xff\x00\x00' * 3)
        time.sleep_ms(5)
        assert slot.bus.tx_fifo() >= (i + 1) * 3 - 1
finally:
    slot.close()
