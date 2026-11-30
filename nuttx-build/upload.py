import serial, time, sys, os

path = sys.argv[1]
dest = sys.argv[2]
bs = int(sys.argv[3]) if len(sys.argv) > 3 else 32
gap = float(sys.argv[4]) if len(sys.argv) > 4 else 0.012

data = open(path, 'rb').read()
n = len(data)

s = serial.Serial('COM6', 115200, timeout=0.4)
s.dtr = True
s.rts = True
time.sleep(0.8)
s.reset_input_buffer()

def cmd(c, wait=0.4):
    s.write((c + '\r\n').encode())
    time.sleep(wait)
    return s.read(8192)

cmd('rm %s' % dest)
s.write(('dd if=/dev/console of=%s bs=%d count=1\r\n' % (dest, n)).encode())
time.sleep(0.4)
t0 = time.time()
for i in range(0, n, bs):
    s.write(data[i:i+bs])
    time.sleep(gap)
dur = time.time() - t0
time.sleep(1.2)
s.read(20000)
s.reset_input_buffer()
out = cmd('ls -l %s' % dest, 0.6)
print('sent %d B in %.2fs = %.2f KB/s  chunk=%d gap=%.3f' % (n, dur, n/dur/1024, bs, gap))
print(out.decode(errors='replace').strip())
s.close()
