"""RP2350 frontend for the simulator's LUMEN module. Ctrl-C returns to REPL."""
import binascii
import micropython
import os
import select
import sys
import time
from machine import ADC, I2C, Pin, disable_irq, enable_irq, mem32
from rp2 import DMA
import lumen

micropython.alloc_emergency_exception_buf(128)
clk = Pin(18, Pin.IN, Pin.PULL_UP)
dt = Pin(19, Pin.IN, Pin.PULL_UP)
button = Pin(22, Pin.IN, Pin.PULL_UP)
quad = (0, 1, -1, 2, -1, 0, -2, 1, 1, -2, 0, -1, 2, -1, 1, 0)
previous = clk() * 2 + dt()
quarters = 0


class Power:
    """MuLuoxing AB Pi Pico2. ADC3 senses R9 over R10 || R11 through Q1."""
    def __init__(self):
        self.vbus = Pin(24, Pin.IN, None)
        self.adc = ADC(Pin(29))
        self.adc.read_u16()  # discard the first conversion
        self.due = time.ticks_ms()
        self.mv = 0

    def update(self, buf, now):
        if time.ticks_diff(now, self.due) < 0:
            return
        self.due = time.ticks_add(now, 250)
        buf[4111] = self.vbus()
        try:
            total = 0
            for _ in range(16):
                total += self.adc.read_u16()
            raw = (total + 8) >> 4
            mv = (raw * 9900 + 32767) // 65535
            if not 1000 <= mv <= 6000:
                self.mv = 0
            else:
                self.mv = (3 * self.mv + mv + 2) // 4 if self.mv else mv
        except OSError:
            self.mv = 0
        buf[4109] = self.mv & 255
        buf[4110] = self.mv >> 8


def saved_rotation():
    try:
        with open("rotation.cfg") as f:
            angle = int(f.read(8))
        if angle in (0, 90, 180, 270):
            return angle // 90
    except (OSError, ValueError):
        pass
    return 1  # Original USBGUARD_APP_ROT on the horizontal mount


def saved_output():
    try:
        with open("output.cfg") as f:
            return int(f.read(16).strip() == "Hardware")
    except OSError:
        return 0


def save_setting(name, value):
    with open(name + ".tmp", "w") as f:
        f.write(value)
    os.rename(name + ".tmp", name + ".cfg")
    os.sync()


def edge(pin):
    global previous, quarters
    ab = clk() * 2 + dt()
    quarters += quad[ab * 4 + previous]
    previous = ab


def turn():
    global quarters
    state = disable_irq()
    steps = (abs(quarters) // 4) * (-1 if quarters < 0 else 1)
    quarters -= steps * 4
    enable_irq(state)
    return steps


class Display:
    def __init__(self):
        self.bus = I2C(0, sda=Pin(20), scl=Pin(17), freq=400000)
        self.old = bytearray(2048)
        self.level = -1
        self.on = True
        self.full = True
        self.pending = True
        self.tx = bytearray(4256)
        self.started = None
        self.frames = 0
        for cmd in bytes.fromhex("ae d5 50 a8 7f d3 00 40 8d 14 20 02 a0 c0 da 12 81 50 d9 22 db 37 a4 a6 af"):
            self.bus.writeto(60, bytes((0, cmd)))
        # I2C0 is already addressed to 0x3c. RP2350 DREQ_I2C0_TX = 44.
        self.dma = DMA()
        self.ctrl = self.dma.pack_ctrl(size=1, inc_write=False, treq_sel=44)
        mem32[0x4009008c] = 4
        mem32[0x40090088] = 2

    def close(self):
        self.dma.active(0)
        self.dma.close()
        mem32[0x40090088] = 0

    def show(self, buf, changed):
        self.pending |= changed
        if self.started is not None:
            if mem32[0x40090034] & 0x40:
                mem32[0x40090054]  # clear TX_ABRT
                raise OSError("OLED NACK")
            if self.dma.active() or (mem32[0x40090070] & 0x24) != 4:
                if time.ticks_diff(time.ticks_ms(), self.started) > 120:
                    raise OSError("OLED timeout")
                return
            self.frames += 1
            self.started = None

        if self.level != buf[2055]:
            self.bus.writeto(60, bytes((0, 0x81, buf[2055])))
            self.level = buf[2055]
        if self.on != buf[2054]:
            self.bus.writeto(60, bytes((0, 0xaf if buf[2054] else 0xae)))
            self.on = buf[2054]
        if self.pending:
            size = lumen.pack(buf, self.old, self.tx, self.full)
            if size:
                self.started = time.ticks_ms()
                self.dma.config(read=self.tx, write=0x40090010, count=size,
                                ctrl=self.ctrl, trigger=True)
            self.pending = self.full = False


class Link:
    # CDC is silent until the PC asks for a frame. ASCII keeps Ctrl-C available.
    def __init__(self):
        self.poll = select.poll()
        self.poll.register(sys.stdin, select.POLLIN)
        self.last = time.ticks_add(time.ticks_ms(), -2000)
        self.sw = 0
        self.stream = None
        self.previous_frames = 0

    def read(self):
        while self.poll.poll(0):
            ch = sys.stdin.buffer.read(1)
            if not ch:
                break
            if ch == b"!":
                line = sys.stdin.buffer.readline(8192)
                if line[:2] in (b"L1", b"L2") and line.endswith(b"\n"):
                    try:
                        data = binascii.a2b_base64(line[2:-1])
                    except ValueError:
                        continue
                    self.stream = None
                    if line[:2] == b"L2":
                        if len(data) < 7:
                            continue
                        size = data[5] | (data[6] << 8)
                        if size % 4 or size + 7 > len(data):
                            continue
                        self.stream = (data[4], data[7:7+size])
                        data = data[:4] + data[7+size:]
                    if len(data) >= 4:
                        self.last = time.ticks_ms()
                        self.sw = data[1] & 1
                        return data
        return None

    def send(self, buf, flags):
        # 4-byte sync, navigation event, page flags, 2048 logical pixels.
        frames = display.frames if display else 0
        sent = min(7, max(0, frames - self.previous_frames))
        self.previous_frames = frames
        depth = (buf[2052] & 15) | (sent << 4) | (0 if display else 128)
        packet = b"LUM1" + buf[2056:2059] + bytes((buf[2051], depth, buf[2053] | flags | 4)) + buf[:2048]
        sys.stdout.buffer.write(packet)


class Output:
    def __init__(self):
        self.slot = None
        self.failed = False
        self.pending = []

    def stop(self):
        self.pending.clear()
        if self.slot is not None:
            self.slot.close()
            self.slot = None

    def update(self, hardware, connected, stream):
        if not hardware or not connected:
            self.stop()
            self.failed = False
        elif stream is not None or self.pending:
            cmd, words = stream if stream is not None else (4, None)
            try:
                if cmd in (0, 1, 2):
                    self.stop()
                if cmd in (1, 2):
                    from sid_bus import Slot
                    self.slot = Slot(cmd == 2, defer=True)
                if cmd in (1, 2, 3):
                    if self.slot is None:
                        raise ValueError("missing slot reset")
                    self.pending.append(words)
                while self.pending and self.slot.ready():
                    self.slot.push(self.pending.pop(0))
                    if not self.slot.started and self.slot.last == 1:
                        self.slot.start()
            except Exception:
                self.stop()
                self.failed = True
        if not hardware:
            return 0
        if self.failed:
            return 0x90
        if self.slot is None:
            return 0xc0
        return 0x80 | (8 if self.slot.started else 0) | (0x40 if len(self.pending) < 1 else 0) | (0x20 if self.slot.starved else 0)


def run(output):
    global display
    buf = bytearray(4112)
    power = Power()
    buf[2048] = 2
    rotation = buf[2060] = saved_rotation()
    mode = buf[2059] = saved_output()
    retry_save = time.ticks_ms()
    link = Link()
    display = None
    retry = time.ticks_ms()
    last = time.ticks_ms()
    elapsed = 0
    for pin in (clk, dt):
        pin.irq(edge, Pin.IRQ_RISING | Pin.IRQ_FALLING, hard=True)
    while True:
        data = link.read()
        now = time.ticks_ms()
        if data is None and time.ticks_diff(now, last) < (25 if time.ticks_diff(now, link.last) < 25 else 16):
            if display and display.pending:
                try:
                    display.show(buf, False)
                except OSError:
                    display.close()
                    display = None
                    retry = time.ticks_add(now, 1000)
            time.sleep_ms(1)
            continue
        elapsed = (elapsed + time.ticks_diff(now, last)) & 0x3fffffff
        last = now
        steps = turn()
        if data is not None:
            steps += data[0] if data[0] < 128 else data[0] - 256
            if data[2] < 3:
                buf[2048] = data[2]
            buf[2049] = data[3] & 1
            buf[2050] = data[3] >> 1
            buf[2056] = 1
        elif time.ticks_diff(now, link.last) > 650:
            link.sw = 0
            buf[2056] = 2
        else:
            buf[2056] = 0
        power.update(buf, now)
        changed = lumen.step(elapsed, max(-64, min(64, steps)), link.sw or not button(),
                             buf, data[4:] if data else b"",
                             output.slot.registers() if output.slot else None)
        flags = output.update(buf[2059], time.ticks_diff(now, link.last) <= 650,
                              link.stream if data is not None else None)
        if (rotation != buf[2060] or mode != buf[2059]) and time.ticks_diff(now, retry_save) >= 0:
            try:
                if mode != buf[2059]:
                    save_setting("output", "Hardware" if buf[2059] else "PC EMU")
                    mode = buf[2059]
                if rotation != buf[2060]:
                    save_setting("rotation", str(buf[2060] * 90))
                    rotation = buf[2060]
            except OSError:
                retry_save = time.ticks_add(now, 5000)
        try:
            if display is None and time.ticks_diff(now, retry) >= 0:
                display = Display()
            if display:
                display.show(buf, changed)
        except OSError:
            if display:
                display.close()
            display = None
            retry = time.ticks_add(now, 1000)
        if data is not None:
            link.send(buf, flags)


output = Output()
display = None
try:
    run(output)
finally:
    output.stop()
    if display:
        display.close()
    clk.irq(handler=None)
    dt.irq(handler=None)
