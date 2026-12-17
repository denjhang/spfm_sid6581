"""Run upstream QSTR preprocessing without cmd.exe pipes or long command lines."""
from pathlib import Path
import re
import subprocess
import sys

mode, gcc, target, *paths = sys.argv[1:]
flags, sources = Path("spfm-qstr.args").read_text().split("\n--sources\n")
flags = flags.splitlines()
if mode == "join":
    # makeqstrdefs.py 1.26.1 reads source markers and four families of macros.
    # Unrelated C text must not invalidate all four downstream scans.
    output = bytearray()
    source_marker = re.compile(rb'^#(?:line)?\s+\d+\s"[^"]+\.(?:c|cc|cp|cxx|cpp|CPP|c\+\+|C)"')
    for part in sources.splitlines():
        for line in Path(part).read_bytes().splitlines(keepends=True):
            if (line.startswith(b"#") and source_marker.match(line)) or (b"MP_" in line and
                    (b"MP_QSTR_" in line or b"MP_REGISTER_" in line or
                     b"MP_COMPRESSED_ROM_TEXT" in line)):
                output.extend(line)
    dest = Path(target)
    if not dest.exists() or dest.read_bytes() != output:
        dest.write_bytes(output)
else:
    data = b"".join(Path(p).read_bytes() for p in paths)
    data = re.sub(rb"^Q\(.*\)", rb'"\g<0>"', data, flags=re.M)
    out = subprocess.check_output([gcc, "-E", *flags, "-"], input=data)
    Path(target).write_bytes(re.sub(rb'^"(Q\(.*\))"', rb'\1', out, flags=re.M))
