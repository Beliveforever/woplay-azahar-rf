"""Use response files for GNU ar on Windows, where the argument limit is 32 KiB."""
from pathlib import Path
import re
import sys

rules = Path(sys.argv[1]) / "CMakeFiles/rules.ninja"
source = rules.read_text()
def archive(match):
    block = match.group()
    if "rspfile =" in block or "$in" not in block:
        return block
    return block.replace("$in", "@$out.rsp", 1) + "\n  rspfile = $out.rsp\n  rspfile_content = $in"
source = re.sub(r"(?m)^rule \S*STATIC_LIBRARY_LINKER[^\n]*\n(?:  [^\n]+\n)*  [^\n]+", archive, source)
rules.write_text(source)
