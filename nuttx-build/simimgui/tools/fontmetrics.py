"""解码 u8g2_font_4x6_tr，算出字形实际的 y 覆盖范围。

目的只有一个：确定"画在 y 上时，字形像素到底占哪几行"，
从而把光标框的两条横线放到真正空白的行上。
"""
import re, sys

src = open('nuttx-build/nuttx-patch/apps/oled_ui/vendor/fonts/u8g2_fonts_subset.c',
           encoding='utf-8', errors='replace').read()

m = re.search(r'u8g2_font_4x6_tr\[723\][^{]*=\s*(.*?);\s*\n\n', src, re.S)
body = m.group(1)

# C 字符串字面量拼接，取出所有转义字节
data = []
for lit in re.findall(r'"((?:[^"\\]|\\.)*)"', body):
    i = 0
    while i < len(lit):
        c = lit[i]
        if c != '\\':
            data.append(ord(c)); i += 1; continue
        n = lit[i+1]
        if n in '01234567':
            j = i + 1; v = 0
            while j < len(lit) and j < i + 4 and lit[j] in '01234567':
                v = v * 8 + int(lit[j]); j += 1
            data.append(v & 0xFF); i = j
        elif n == 'x':
            j = i + 2; v = 0
            while j < len(lit) and lit[j] in '0123456789abcdefABCDEF':
                v = v * 16 + int(lit[j], 16); j += 1
            data.append(v & 0xFF); i = j
        else:
            data.append({'n': 10, 't': 9, 'r': 13, '\\': 92, '"': 34, "'": 39,
                         'a': 7, 'b': 8, 'f': 12, 'v': 11}[n]); i += 2

print('bytes', len(data))

gp = lambda off: data[off]
gw = lambda off: (gp(off) << 8) | gp(off+1)

glyph_cnt = gp(0)
bbx_mode = gp(1)
b0, b1 = gp(2), gp(3)
bcw, bch, bcx, bcy, bdx = gp(4), gp(5), gp(6), gp(7), gp(8)
maxw, maxh = gp(9), gp(10)
x_off, y_off = gp(11), gp(12)
asc_A, dsc_g, asc_p, dsc_p = gp(13), gp(14), gp(15), gp(16)
upA = gw(17); loa = gw(19)

print('glyph_cnt', glyph_cnt, 'bbx', bbx_mode)
print('maxw/maxh', maxw, maxh, 'x_off/y_off', x_off, y_off)
print('ascent_A', asc_A, 'descent_g', dsc_g, 'ascent_para', asc_p, 'descent_para', dsc_p)


def bbx_decode(buf, pos, bits):
    """返回 (bits_used, value)"""
    v = 0
    used = 0
    for i in range(bits):
        byte = buf[pos + (i >> 3)]
        bit = (byte >> (7 - (i & 7))) & 1
        v = (v << 1) | bit
        used += 1
    return used, v


# 用 u8g2 的规则逐字形解码，统计 y 范围
def decode(font, start):
    pos = start
    out = []
    while True:
        used, w = bbx_decode(font, pos, bcw); pos += (used + 7) // 8
        if w == 0xFFF: break
        used, h = bbx_decode(font, pos, bch); pos += (used + 7) // 8
        used, x = bbx_decode(font, pos, bcx); pos += (used + 7) // 8
        used, y = bbx_decode(font, pos, bcy); pos += (used + 7) // 8
        used, dx = bbx_decode(font, pos, bdx); pos += (used + 7) // 8
        # 字形位图
        total = 0
        while True:
            used, d = bbx_decode(font, pos, b0); pos += (used + 7) // 8
            total += d
            if d < (1 << b0) - 1: break
        pos += (total * b1 + 7) // 8
        out.append((w, h, x, y, dx))
    return out

gl = decode(data, upA)
chars = [chr(c) for c in range(0x20, 0x7f)]
ymin = 999; ymax = -999
for c, g in zip(chars, gl):
    w, h, x, y, dx = g
    if h == 0: continue
    top = y            # 相对 baseline，向上为正
    bot = y - h + 1
    if top > ymax: ymax = top
    if bot < ymin: ymin = bot

print('相对 baseline：字形最高 +%d，最低 %d' % (ymax, ymin))
print('pos-top 时 y_offset=%d，所以字形占 y+%d .. y+%d'
      % (y_off, y_off - ymax, y_off - ymin))
print('=> 相对绘制点 y 的空行：上面 %d 行，下面到 y+%d'
      % (y_off - ymax, y_off - ymin))
