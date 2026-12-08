import io, sys

p = 'nuttx-build/nuttx-patch/apps/oled_ui/oled_ui.c'
with open(p, 'rb') as f:
    b = f.read()

NUL = bytes([0])
QUOTE = bytes([0x27])
BSL = bytes([0x5c])

pat = QUOTE + NUL + QUOTE          # '\0'  but with a real NUL byte in it
rep = QUOTE + BSL + bytes([0x30]) + QUOTE   # '\0'  with backslash + '0'

n = b.count(pat)
b = b.replace(pat, rep)
with open(p, 'wb') as f:
    f.write(b)
print('replaced', n, 'remaining NUL', b.count(NUL))
