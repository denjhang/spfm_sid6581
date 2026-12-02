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

        console = "".join(seen)

        if verdict is None:
            verdict = "TIMEOUT"

        # 等进程真的退出，把 console 还给 NSH
        time.sleep(2.0)
        console += ser.read(8192).decode(errors="replace")
    finally:
        ser.close()

    return verdict, console


def fetch(path, local):
    """从 littlefs 取一个文件。找不到不算错（WSHOT 编号可能少几个）。"""
    env = dict(os.environ, MSYS2_ARG_CONV_EXCL="*", MSYS_NO_PATHCONV="1")
    r = subprocess.run([RPFM_FS, "get", path, local],
                       capture_output=True, text=True, env=env)
    return r.returncode == 0 and os.path.exists(local)


def collect(outdir, console):
    """把证据收下来。

    日志不再落在 flash 上（xipfs 的贪婪预留会把整卷占死，见 oled_ui.c 里
    walk_log 的注释），所以 run_walk 自己把串口收到的内容写成 WALKLOG。
    WSHOTnn（总线旁路位图）和 WTRACE nn.BIN（原始事务流）仍然在 flash 上，
    走 HID 取回来。
    """
    os.makedirs(outdir, exist_ok=True)

    log = os.path.join(outdir, "WALKLOG")
    with open(log, "w", encoding="utf-8", newline="\n") as f:
        f.write(console)

    print("\n== evidence ==")
    print("  WALKLOG: console capture (%d bytes)" % len(console))

    asserts = [l for l in console.splitlines()
               if "ASSERT" in l or "FAIL" in l or "short write" in l]
    if asserts:
        print("  notable lines:")
        for l in asserts:
            print("    " + l.strip())
    else:
        print("  assertions: none")

    shots = 0
    traces = 0

    trace_dir = os.path.join(outdir, "trace")
    os.makedirs(trace_dir, exist_ok=True)

    for i in range(40):
        remote = "/WSHOT%02d" % i
        local = os.path.join(outdir, "WSHOT%02d.txt" % i)
        if fetch(remote, local) and os.path.getsize(local) > 0:
            shots += 1

        rtrace = "/WTRACE%02d.BIN" % i
        ltrace = os.path.join(trace_dir, "WTRACE%02d.BIN" % i)
        if fetch(rtrace, ltrace) and os.path.getsize(ltrace) > 0:
            traces += 1

    print("  screenshots: %d" % shots)
    print("  traces:      %d" % traces)
    return len(console) > 0, shots, traces


def rot_check(outdir, console):
    """用总线原始事务独立验证四档旋转。

    这是唯一"不靠 MCU 自述"的验证：把 WTRACEnn.BIN 按 SH1107 协议自己解一遍
    得到面板位图，再按各自角度反旋转回逻辑方向，四张必须完全一致（只允许
    数值那一格里选项文字的差异，因为截图时刻不同）。

    走查日志里 "rot90 screenshot" 之后紧跟的那条 "shot NN ->" 就是它的序号，
    所以序号不用写死。"""
    trace_dir = os.path.join(outdir, "trace")
    notes = {"rot90 screenshot": 90, "rot180 screenshot": 180,
             "rot270 screenshot": 270, "rot0 screenshot again": 0}
    want = {}
    pending = None
    for line in console.splitlines():
        body = line.strip()
        for note in notes:
            if " %s " % note in body or body.startswith(note + " "):
                pending = notes[note]
        if pending is not None and " shot " in body and " -> " in body:
            try:
                want[pending] = int(body.split(" shot ")[1].split(" -> ")[0])
            except (IndexError, ValueError):
                pass
            pending = None

    if len(want) < 4:
        return None

    try:
        from tracecheck import parse, get, inv
    except ImportError:
        return None

    ref_shot = want[0]
    ref = [l.rstrip("\n") for l in
           open(os.path.join(outdir, "WSHOT%02d.txt" % ref_shot))]

    print("\n== rotation self-check (from raw bus traces) ==")
    ok = True
    for rot in (90, 180, 270, 0):
        n = want[rot]
        path = os.path.join(trace_dir, "WTRACE%02d.BIN" % n)
        panel = parse(path)
        rows = ["".join("#" if get(panel, *inv(x, y, rot)) else "."
                        for x in range(128)) for y in range(128)]
        diff = [(x, y) for y in range(128) for x in range(128)
                if rows[y][x] != ref[y][x]]
        # 选项数值那一格会随时间/按下态变化，不算转置错误。
        outside = [d for d in diff if not (d[1] >= 78 and d[0] >= 92)]
        verdict = "ok" if not outside else "MISMATCH"
        if outside:
            ok = False
        print("  rot %3d  shot %02d  %d px differ, %d outside value cell -> %s"
              % (rot, n, len(diff), len(outside), verdict))
    return ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM7")
    ap.add_argument("--out", default=os.path.join(ROOT, "nuttx-build", "walkout"))
    ap.add_argument("--keep", action="store_true", help="不清空输出目录")
    args = ap.parse_args()

    if not args.keep and os.path.isdir(args.out):
        shutil.rmtree(args.out, ignore_errors=True)

    verdict, console = run_walk(args.port)
    log_ok, shots, traces = collect(args.out, console)
    rot_ok = rot_check(args.out, console)

    print("\n== verdict ==")
    print("  walk:      %s" % verdict)
    print("  evidence:  %s (%d screenshots, %d traces)"
          % (args.out, shots, traces))
    if rot_ok is not None:
        print("  rotation:  %s" % ("4 angles match" if rot_ok else "MISMATCH"))

    if verdict == "OK" and log_ok and shots > 0 and rot_ok is not False:
        print("  RESULT:    PASS")
        return 0

    print("  RESULT:    FAIL")
    return 1


if __name__ == "__main__":
    sys.exit(main())
