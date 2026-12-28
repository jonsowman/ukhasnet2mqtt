#!/usr/bin/env python3
"""Run Espressif's gen_appbin.py with Python 3 compatibility shims.

ESP8266_NONOS_SDK v3.0.6 still ships a Python 2 era gen_appbin.py that uses
`long(...)` and writes `chr(...)` strings to a binary file. This wrapper keeps
the vendored SDK untouched while allowing the build to run with Python 3.
"""

import os
import re
import sys

SDK = os.path.abspath(
    os.path.join(os.path.dirname(__file__), "..", "third_party", "ESP8266_NONOS_SDK")
)
SDK_SCRIPT = os.path.join(SDK, "tools", "gen_appbin.py")

with open(SDK_SCRIPT, "r", encoding="utf-8") as f:
    source = f.read()

# Python 2 -> Python 3 compatibility, applied to the in-memory copy only.
# SDK v2.2.1 mixes tabs and spaces; Python 3 requires consistent indentation.
source = source.expandtabs(8)
source = source.replace("long(", "int(")
source = source.replace("file(", "open(")
source = source.replace("ord(data_bin[loop])", "data_bin[loop]")
source = source.replace(
    "fp.write(data)",
    "fp.write(data if isinstance(data, bytes) else data.encode('latin-1'))",
)
# Convert Python 2 `print ...` statements (SDK v2.2.1) to print(...) calls.
source = re.sub(
    r"(?m)^(\s*)print\s+(.+?)\s*$",
    lambda m: f"{m.group(1)}print({m.group(2)})",
    source,
)

sys.argv = [SDK_SCRIPT] + sys.argv[1:]
exec(compile(source, SDK_SCRIPT, "exec"), {"__name__": "__main__", "__file__": SDK_SCRIPT})
