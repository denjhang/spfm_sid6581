#!/usr/bin/env python3
"""run_walk.py - 远程跑一遍 oled_ui 的界面走查，并把证据取回来。

工作流（这就是"自己远程操作一下"的那一环）：

  1. 打开 NuttX 控制台串口，等 nsh> 提示符
  2. 下发 `/mnt/xipfs/oled_ui --walk`，**实时**把 MCU 打的每一行转发到本地
  3. 等 WALK-OK / WALK-FAIL
  4. 用 HID（rpfm_fs.exe）把 /WALKLOG 和全部 /WSHOTnn 取回本地目录
  5. 打印判定结果；FAIL 时退出码非 0

用法：
    python nuttx-build/run_walk.py                     # COM7，证据放 nuttx-build/walkout
    python nuttx-build/run_walk.py --port COM5
    python nuttx-build/run_walk.py --keep              # 不清空输出目录

为什么证据走 HID 不走串口：串口是 /dev/conmon 的来源，往串口写文件会自己
喂自己；而且 16 KB 的帧缓冲走 115200 太慢。HID 那条路是给文件传的。
"""

import argparse
import glob
import os
import shutil
import subprocess
import sys
import time

try:
    import serial
except ImportError:
    sys.exit("pyserial missing: pip install pyserial")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RPFM_FS = os.path.join(ROOT, "build", "rpfm_fs.exe")
CMD = "/mnt/xipfs/oled_ui --walk"
TIMEOUT = 240.0


def wait_prompt(ser, tries=30, gap=0.5):
    for _ in range(tries):
        ser.write(b"\r\n")
        time.sleep(gap)
        buf = ser.read(8192)
        if b"nsh>" in buf:
            return True
    return False


def run_walk(port):
    ser = serial.Serial(port, 115200, timeout=0.5)
    ser.dtr = True
    ser.rts = True

    try:
        time.sleep(1.5)
        ser.reset_input_buffer()

        if not wait_prompt(ser):
            raise RuntimeError("no nsh> prompt; is the board running NuttX?")

        print("== running %s ==" % CMD)
        ser.write((CMD + "\r\n").encode())

        verdict = None
        seen = []
        t0 = time.time()

        while time.time() - t0 < TIMEOUT:
            chunk = ser.read(4096)
            if not chunk:
                continue

            text = chunk.decode(errors="replace")
            sys.stdout.write(text)
            sys.stdout.flush()
            seen.append(text)

            joined = "".join(seen)
            if "WALK-OK" in joined:
                verdict = "OK"
                break
            if "WALK-FAIL" in joined:
                verdict = "FAIL"
                break

        if verdict is None:
            verdict = "TIMEOUT"

        # 等进程真的退出，把 console 还给 NSH
        time.sleep(2.0)
        ser.read(8192)
    finally:
        ser.close()

    return verdict


def fetch(path, local):
    """从 littlefs 取一个文件。找不到不算错（WSHOT 编号可能少几个）。"""
    env = dict(os.environ, MSYS2_ARG_CONV_EXCL="*", MSYS_NO_PATHCONV="1")
    r = subprocess.run([RPFM_FS, "get", path, local],
                       capture_output=True, text=True, env=env)
    return r.returncode == 0 and os.path.exists(local)


def collect(outdir):
    os.makedirs(outdir, exist_ok=True)

    log = os.path.join(outdir, "WALKLOG")
    ok = fetch("/WALKLOG", log)
    print("\n== evidence ==")
    print("  WALKLOG: %s" % ("ok" if ok else "MISSING"))

    if ok:
        with open(log, encoding="utf-8", errors="replace") as f:
            body = f.read()

        asserts = [l for l in body.splitlines()
                   if "ASSERT" in l or "FAIL at step" in l]
        if asserts:
            print("  assertions:")
            for l in asserts:
                print("    " + l)
        else:
            print("  assertions: none")

    shots = 0
    for i in range(40):
        remote = "/WSHOT%02d" % i
        local = os.path.join(outdir, "WSHOT%02d.txt" % i)
        if fetch(remote, local):
            shots += 1

    print("  screenshots: %d" % shots)
    return ok, shots


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM7")
    ap.add_argument("--out", default=os.path.join(ROOT, "nuttx-build", "walkout"))
    ap.add_argument("--keep", action="store_true", help="不清空输出目录")
    args = ap.parse_args()

    if not args.keep and os.path.isdir(args.out):
        shutil.rmtree(args.out, ignore_errors=True)

    verdict = run_walk(args.port)
    log_ok, shots = collect(args.out)

    print("\n== verdict ==")
    print("  walk:      %s" % verdict)
    print("  evidence:  %s (%d screenshots)" % (args.out, shots))

    if verdict == "OK" and log_ok:
        print("  RESULT:    PASS")
        return 0

    print("  RESULT:    FAIL")
    return 1


if __name__ == "__main__":
    sys.exit(main())
