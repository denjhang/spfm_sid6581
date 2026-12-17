"""Build only the shared simulator UI, without rebuilding or flashing MicroPython."""
import os
from pathlib import Path
import re
import sys
import subprocess
from dev import ARM, BIN, CACHE, ROOT, SRC, TOOLS, check_inputs

HERE = Path(__file__).resolve().parent
OUT = ROOT / "build/mpy-ui"
UI = ROOT / "nuttx-build/nuttx-patch/apps/oled_ui"
SIM = ROOT / "nuttx-build/simimgui"
NATIVE = HERE / "lumen"
sys.path[:0] = [str(TOOLS / "ui-deps"), str(SRC / "tools")]
import mpy_ld
from elftools.elf.elffile import ELFFile


def pack():
    # GNU ld resolves inter-object branches, libgcc and initialized C data.
    # Only aligned absolute words require relocation by the MicroPython loader.
    with open("ui.elf", "rb") as f:
        elf = ELFFile(f)
        env = mpy_ld.LinkEnv("armv7emsp")
        env.got_entries = []
        env.full_text = bytearray(elf.get_section_by_name(".text").data())
        env.full_bss = env.full_rodata = b""
        rel = elf.get_section_by_name(".rel.text")
        symbols = elf.get_section(rel["sh_link"])
        for r in rel.iter_relocations():
            kind = r["r_info_type"]
            if kind in (3, 10, 30, 51):  # REL32, THM_CALL, THM_JUMP24, THM_JUMP19
                continue
            sym = symbols.get_symbol(r["r_info_sym"])
            pos = r["r_offset"]
            if kind != 2 or pos % 4:
                raise ValueError((sym.name, pos, kind))
            name = sym.name if sym.name in ("mp_fun_table", "mp_native_qstr_table") else ".text"
            if name == ".text" and sym["st_shndx"] != elf.get_section_index(".text"):
                raise ValueError(sym.name)
            env.mpy_relocs.append((".text", pos, name))
        env.mpy_relocs.sort()
        qstrs = re.findall(r"#define MP_QSTR_(\w+) \(mp_native_", Path("config.h").read_text())
        mpy_ld.log_level = 0
        mpy_ld.build_mpy(env, elf["e_entry"] & ~1, "lumen.mpy", qstrs)


def build():
    check_inputs()
    OUT.mkdir(parents=True, exist_ok=True)
    os.environ.update(PATH=str(ARM / "bin") + os.pathsep + os.environ["PATH"],
                      PYTHONPATH=str(TOOLS / "ui-deps"),
                      CCACHE_DIR=str(TOOLS / "cache"), CCACHE_MAXSIZE="5G")
    # Derive the vendor list directly from the simulator.
    vendor = re.findall(r"\$\{OLED_UI_DIR\}/(vendor/[\w/]+\.c)", (SIM / "CMakeLists.txt").read_text())
    sources = [NATIVE / "module.c", NATIVE / "panel.c", SIM / "src/oled/host_sh1107.c"]
    sources.extend(UI / v for v in dict.fromkeys(vendor))
    includes = [SRC, UI, UI / "vendor", SIM / "src/oled",
                ROOT / "nuttx-build/nuttx-patch/boards/arm/rp23xx/common/src"]
    includes.extend(UI / "vendor" / d for d in ("widget", "fonts", "core", "u8g2"))
    paths = " ".join(f'-I"{p.as_posix()}"' for p in includes)
    arch = "-mthumb -mcpu=cortex-m33 -mfpu=fpv5-sp-d16 -mfloat-abi=softfp"
    flags = "-Os -fno-math-errno -mword-relocations -ffunction-sections -fdata-sections -DLM_USER_CONFIG"
    rules = f"""rule config
  command = "{sys.executable}" "{SRC}/tools/mpy_ld.py" --arch armv7emsp --preprocess -o config.h $in
rule cc
  command = "{CACHE}" arm-none-eabi-gcc {arch} {flags} {paths} $extra -MD -MF $out.d -c $in -o $out
  deps = gcc
  depfile = $out.d
rule link
  command = arm-none-eabi-gcc {arch} -nostartfiles -T "{NATIVE}/module.ld" -Wl,--gc-sections,--emit-relocs -o ui.elf $in -lm
rule pack
  command = "{sys.executable}" "{__file__}" pack
build config.h: config {sources[0].as_posix()}
"""
    for i, source in enumerate(sources):
        rules += f"build {source.stem}.o: cc {source.as_posix()}"
        if i == 0:
            rules += ' | config.h\n  extra = -I. -DNO_QSTR -DMICROPY_ENABLE_DYNRUNTIME "-DMP_CONFIGFILE=<config.h>"'
        if source.stem in ("panel", "host_sh1107", "lm_gfx", "lm_ui"):
            rules += "\n  extra = -O3"
        rules += "\n"
    rules += "build ui.elf: link " + " ".join(s.stem + ".o" for s in sources)
    rules += f" | {NATIVE.as_posix()}/module.ld\nbuild lumen.mpy: pack ui.elf | {Path(__file__).as_posix()}\n"
    (OUT / "build.ninja").write_text(rules.replace(":/", "$:/"))
    subprocess.run([BIN / "ninja.exe", "-C", OUT, "-j", "2"], check=True)


if __name__ == "__main__":
    if sys.argv[1:] == ["pack"]:
        pack()
    else:
        build()
