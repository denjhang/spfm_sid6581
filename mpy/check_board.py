"""Run on a freshly flashed board via dev.py run. No user files are overwritten."""
import os
import rp2
import sys

device = rp2.Flash()
size = device.ioctl(4, 0) * device.ioctl(5, 0)
print(sys.implementation)
print("Flash filesystem partition:", size, "bytes")
assert size in (3 * 1024**2, 15 * 1024**2), "Unexpected partition size"
assert ("16MiB" in os.uname().machine) == (size == 15 * 1024**2)
stats = os.statvfs("/")
print("Mounted:", stats[0] * stats[2], "bytes")
assert stats[0] * stats[2] == size
path = "spfm-check-" + os.urandom(6).hex()
assert path not in os.listdir("/")
try:
    with open(path, "wb") as f:
        f.write(b"SPFM")
    os.sync()
    with open(path, "rb") as f:
        assert f.read() == b"SPFM"
finally:
    if path in os.listdir("/"):
        os.remove(path)
print("LittleFS2 read/write OK")
