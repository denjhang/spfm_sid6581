"""Single SID slot. GP0..14 and GP21 as wired in rp23xx_sid_hw.c."""
import rp2
import time
from machine import Pin, mem32
from rp2 import PIO


@rp2.asm_pio(set_init=PIO.OUT_LOW)
def _phi():
    set(pins, 1)
    set(pins, 0)


@rp2.asm_pio(out_init=(PIO.OUT_HIGH,) * 8,
             sideset_init=(PIO.OUT_HIGH, PIO.OUT_HIGH, PIO.OUT_LOW),
             out_shiftdir=PIO.SHIFT_RIGHT, fifo_join=PIO.JOIN_TX)
def _write():
    # Side bits A0 / RD# / WR#. All transitions occur during PHI2 low.
    label("start")
    pull(block)
    out(x, 16)
    label("delay")
    wait(1, gpio, 14)
    wait(0, gpio, 14)
    jmp(x_dec, "delay")
    out(y, 8)
    jmp(not_y, "start")
    jmp(y_dec, "address")
    label("address")
    mov(pins, y).side(3)
    wait(1, gpio, 14)
    wait(0, gpio, 14)
    nop().side(2)
    wait(1, gpio, 14)
    wait(0, gpio, 14)
    nop().side(3)
    wait(1, gpio, 14)
    wait(0, gpio, 14)
    out(pins, 8).side(7)
    wait(1, gpio, 14)
    wait(0, gpio, 14)
    set(x, 11).side(6)
    label("hold")
    wait(1, gpio, 14)
    wait(0, gpio, 14)
    jmp(x_dec, "hold")
    nop().side(7)
    wait(1, gpio, 14)
    wait(0, gpio, 14)
    mov(pins, invert(null)).side(3)


class Slot:
    def __init__(self, ntsc, defer=False):
        self.dma = []
        self.data = [None, None]
        self.shadow = bytearray(32)
        self.blocks = []
        self.left = self.pos = 0
        self.last = -1
        self.started = False
        self.cs = Pin(12, Pin.OUT, value=1)
        Pin(13, Pin.OUT, value=1)
        self.reset = Pin(21, Pin.OUT, value=0)
        self.bus = self.phi = None
        try:
            self.bus = rp2.StateMachine(0, _write, out_base=Pin(0), sideset_base=Pin(8))
            self.phi = rp2.StateMachine(1, _phi, set_base=Pin(14),
                                       freq=2 * (1022730 if ntsc else 985248))
            self.dma.append(rp2.DMA())
            self.dma.append(rp2.DMA())
            Pin(11, Pin.OUT, value=1)
            self.phi.active(1)
            time.sleep_ms(100)
            if not defer:
                self.start()
        except BaseException:
            self.close()
            raise

    def start(self):
        self.reset(1)
        self.cs(0)
        # RP2350 PIO0 FDEBUG.TXSTALL[0] is sticky and write-one-to-clear.
        mem32[0x50200008] = 1 << 24
        self.bus.active(1)
        self.started = True

    @property
    def starved(self):
        return self.started and bool(mem32[0x50200008] & (1 << 24))

    def ready(self):
        return not self.dma[1 if self.last == 0 else 0].active()

    def registers(self):
        # Follow what the PIO has consumed, not the PC's precomputed end of
        # block. The current PIO instruction can lead the write by one word.
        if not self.started:
            return self.shadow
        prev = self.dma[1 - self.last]
        if prev.active():
            remaining = prev.count + len(self.data[self.last]) // 4
        else:
            remaining = self.dma[self.last].count
        count = self.left - remaining - self.bus.tx_fifo()
        while count > 0:
            block = self.blocks[0]
            stop = min(self.pos + count * 4, len(block))
            for offset in range(self.pos, stop, 4):
                reg = block[offset+2]
                if 0 < reg <= 32:
                    self.shadow[reg-1] = block[offset+3]
            consumed = (stop - self.pos) // 4
            count -= consumed
            self.left -= consumed
            self.pos = stop
            if stop == len(block):
                self.blocks.pop(0)
                self.pos = 0
        return self.shadow

    def push(self, words):
        if not self.ready() or not words or len(words) % 4:
            raise ValueError("invalid DMA block")
        i = 1 if self.last == 0 else 0
        d = self.dma[i]
        # Keep the Python allocation alive through the entire DMA transfer.
        self.data[i] = words
        self.blocks.append(words)
        self.left += len(words) // 4
        d.config(read=words, write=self.bus, count=len(words) // 4,
                 ctrl=d.pack_ctrl(size=2, inc_write=False, treq_sel=0, chain_to=d.channel))
        if self.last >= 0:
            prev = self.dma[self.last]
            start = d.read
            # Only the active channel can chain. The new tail stops at zero,
            # even when the host disappears before it can refill the queue.
            prev.ctrl = prev.pack_ctrl(size=2, inc_write=False, treq_sel=0, chain_to=d.channel)
            # RP2350 TRANS_COUNT reports the live count. Before a trigger
            # it can still be zero even after writing the new reload value.
            # An unchanged read pointer distinguishes this from a short
            # transfer that finished between arming and checking the chain.
            if not prev.active() and not d.active() and d.read == start:
                d.active(1)
        else:
            d.active(1)
        self.last = i

    def close(self):
        self.cs(1)
        self.reset(0)
        # Disarm both links before aborting either leg on a track change.
        for d in self.dma:
            d.ctrl = d.pack_ctrl(size=2, inc_write=False, treq_sel=0, chain_to=d.channel)
        for d in self.dma:
            d.active(0)
        for d in self.dma:
            d.close()
        if self.bus:
            self.bus.active(0)
        if self.phi:
            self.phi.active(0)
        Pin(11, Pin.OUT, value=0)
        for pin in range(11):
            Pin(pin, Pin.IN)
        Pin(14, Pin.OUT, value=0)
