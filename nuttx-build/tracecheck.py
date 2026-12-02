"""Independent check: decode raw I2C traces and rotate back to logical view.

Purpose: prove the on-panel image for rot=90/180/270 is exactly the logical
frame, using only what actually went out on the bus (WTRACE*.BIN), not the
MCU's own framebuffer or its own idea of what it sent.
"""
import os
import sys


def parse(path):
    d = open(path, 'rb').read()
    i = 0
    panel = [[0] * 128 for _ in range(16)]
    page = 0
    col = 0

    while i < len(d):
        n = d[i]
        i += 1
        seg = d[i:i + n]
        i += n
        ctrl = seg[0]
        body = seg[1:]

        if ctrl == 0x00:
            j = 0
            while j < len(body):
                b = body[j]
                if 0xb0 <= b <= 0xbf:
                    page = b & 0x0f
                    j += 1
                elif 0x10 <= b <= 0x1f:
                    low = body[j + 1] if j + 1 < len(body) else 0
                    col = ((b & 0x0f) << 4) | (low & 0x0f)
                    j += 2
                elif 0x00 <= b <= 0x0f:
                    col = (col & 0xf0) | b
                    j += 1
                else:
                    j += 1
        elif ctrl == 0x40:
            for v in body:
                if col < 128:
                    panel[page][col] = v
                col += 1

    return panel


def get(panel, col, row):
    return (panel[row >> 3][col] >> (row & 7)) & 1


def inv(x, y, rot):
    if rot == 90:
        return 127 - y, x
    if rot == 180:
        return 127 - x, 127 - y
    if rot == 270:
        return y, 127 - x
    return x, y


def main():
    trace_dir = sys.argv[1]
    ref_path = sys.argv[2]
    ref = [l.rstrip('\n') for l in open(ref_path)]

    for name, rot in (('13', 90), ('14', 180), ('15', 270), ('16', 0)):
        p = parse(os.path.join(trace_dir, 'WTRACE%s.BIN' % name))
        rows = [''.join('#' if get(p, *inv(x, y, rot)) else '.'
                        for x in range(128)) for y in range(128)]
        diff = sum(1 for y in range(128) for x in range(128)
                   if rows[y][x] != ref[y][x])
        print('WTRACE%s (rot %3d) vs WSHOT16 logical frame: %d differing px'
              % (name, rot, diff))


if __name__ == '__main__':
    main()
