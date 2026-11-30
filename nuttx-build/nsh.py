import serial, time, sys, hashlib

PORT = 'COM6'

class Nsh:
    def __init__(self):
        self.s = serial.Serial(PORT, 115200, timeout=0.2)
        self.s.dtr = True
        self.s.rts = True
        time.sleep(0.8)
        self.s.reset_input_buffer()
        self.sync()

    def sync(self, tries=20):
        for _ in range(tries):
            self.s.write(b'\r\n')
            if self._wait_prompt(0.4):
                return True
        return False

    def _wait_prompt(self, timeout):
        t0 = time.time()
        buf = b''
        while time.time() - t0 < timeout:
            c = self.s.read(512)
            if c:
                buf += c
                if buf.rstrip().endswith(b'nsh>') or b'nsh> ' in buf[-64:] or buf.endswith(b'nsh>'):
                    return buf
        return buf if buf else None

    def cmd(self, c, timeout=10.0):
        self.s.reset_input_buffer()
        self.s.write((c + '\r\n').encode())
        return self._wait_prompt(timeout) or b''

    def upload(self, local, remote, chunk=1024):
        data = open(local, 'rb').read()
        n = len(data)
        self.cmd('rm %s' % remote, 2)
        self.s.reset_input_buffer()
        self.s.write(('dd if=/dev/console of=%s bs=%d count=1\r\n' % (remote, n)).encode())
        time.sleep(0.3)
        t0 = time.time()
        for i in range(0, n, chunk):
            self.s.write(data[i:i+chunk])
        # wait for the dd completion line + prompt
        self._wait_prompt(60)
        dur = time.time() - t0
        return n, dur, self.cmd('ls -l %s' % remote, 3)

if __name__ == '__main__':
    nsh = Nsh()
    if len(sys.argv) > 2:
        n, dur, out = nsh.upload(sys.argv[1], sys.argv[2])
        print('%.2f KB in %.2fs = %.1f KB/s' % (n/1024, dur, n/dur/1024))
        print(out.decode(errors='replace'))
    else:
        print(nsh.cmd('ls -l /mnt/xipfs').decode(errors='replace'))
    nsh.s.close()
