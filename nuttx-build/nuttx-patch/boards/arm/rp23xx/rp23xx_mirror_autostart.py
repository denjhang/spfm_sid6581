#!/usr/bin/env python3
"""把"开机顺带起 mirror"补进 rp23xx_usbguard.c。

## 为什么不塞进 rp23xx_ui_autostart.py

那个脚本是一整块 replace，并且开头有 MARKER 判断 —— 树里已经打过标记的
时候它直接 `return`，所以后面加的 mirror 分支永远不会生效（实测：编译出来
的固件里 `grep mirror rp23xx_usbguard.c` 一条都没有，而脚本打印的是
"already patched"）。

这里用**独立的 marker**，和上面那个互不干扰，可以反复跑。

## 补什么

1. 一个 `USBGUARD_MIRROR_PATH` 定义
2. 一个 `usbguard_spawn_mirror()`，和 UI 那个一样用 posix_spawn
3. UI spawn 成功那一拍顺手把它也起了

失败只打一行错误，不影响 UI：投屏是可选的，主机看不到画面但屏照常工作。
"""
import io
import os
import sys

NUTTX = os.environ.get("NUTTX", "/home/administrator/nuttx-ws/nuttx")
GUARD = os.path.join(NUTTX, "boards/arm/rp23xx/common/src/rp23xx_usbguard.c")

MARKER = "/* mirror auto-start, see nuttx-patch/rp23xx_mirror_autostart.py */"

DEF_ANCHOR = "#define USBGUARD_SPAWN_RETRY_MS  500"

DEFS = MARKER + """
#define USBGUARD_MIRROR_PATH     "/mnt/xipfs/mirror"
"""

HELPER_ANCHOR = "/****************************************************************************\n * Private Functions\n ****************************************************************************/"

HELPER = """/* Start the mirror consumer.  Optional: if it fails the UI still runs, the
 * host just receives no frame chunks.
 */

static int usbguard_spawn_mirror(void)
{
  char *argv[2];

  argv[0] = (char *)"mirror";
  argv[1] = NULL;

  return posix_spawn(NULL, USBGUARD_MIRROR_PATH, NULL, NULL, argv, NULL);
}

"""

CALL_OLD = """          if (ret == 0)
            {
              app_started = true;
            }"""

CALL_NEW = """          if (ret == 0)
            {
              /* 界面起来就顺手起投屏消费者。它失败不影响 UI —— 投屏是
               * 可选的，只是主机收不到画面。开机就起是为了让主机不必先
               * 开串口跑一遍 runelf（那样 DTR 一掉就把进程带走）。
               */

              if (usbguard_spawn_mirror() != 0)
                {
                  _err("usbguard: mirror spawn failed\\n");
                }

              app_started = true;
            }"""


def main():
    s = io.open(GUARD, encoding="utf-8").read()

    if MARKER in s:
        print("  rp23xx_usbguard.c: mirror auto-start already present")
        return 0

    for name, anchor in (("define", DEF_ANCHOR),
                         ("helper", HELPER_ANCHOR),
                         ("call", CALL_OLD)):
        if anchor not in s:
            sys.stderr.write("anchor not found: %s\n" % name)
            return 1

    s = s.replace(DEF_ANCHOR, DEFS + DEF_ANCHOR, 1)
    s = s.replace(HELPER_ANCHOR, HELPER + HELPER_ANCHOR, 1)
    s = s.replace(CALL_OLD, CALL_NEW, 1)

    io.open(GUARD, "w", encoding="utf-8", newline="\n").write(s)
    print("  rp23xx_usbguard.c: mirror auto-start")
    return 0


if __name__ == "__main__":
    sys.exit(main())
