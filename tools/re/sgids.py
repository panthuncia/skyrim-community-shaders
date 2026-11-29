"""Address Library id lookups for Skyrim SE 1.5.97 and AE 1.6.1170.

Usage:
  python tools/re/sgids.py ae=0x1406474c0 se=0x1405b4330   # address -> id (or the nearest id below it, with the offset)
  python tools/re/sgids.py aeid=36581 seid=35578            # id -> address

Needs BethesdaGhidraScripts' address_library module and the two Address Library bins. Set GHIDRA_SCRIPTS to that checkout
(default: ~/source/repos/BethesdaGhidraScripts).

Ghidra trap: the AE program sometimes reports a function about 0x20 bytes away from its Address Library entry, because it
decompiles the containing function. Trust the ids from this script.
"""
import os
import sys

root = os.environ.get("GHIDRA_SCRIPTS", os.path.join(os.path.expanduser("~"), "source", "repos", "BethesdaGhidraScripts"))
sys.path.insert(0, os.path.join(root, "scripts", "commonlibsse"))
from address_library import AddressLibrary  # noqa: E402

al = AddressLibrary()
base = os.path.join(root, "addresslibrary", "sse")
se = al.load_bin(os.path.join(base, "version-1-5-97-0.bin"))
ae = al.load_bin(os.path.join(base, "versionlib-1-6-1170-0.bin"))
rse = {v: k for k, v in se.items()}
rae = {v: k for k, v in ae.items()}
for arg in sys.argv[1:]:
    k, v = arg.split("=")
    if k in ("se", "ae"):
        off = int(v, 16) - 0x140000000
        r = rse if k == "se" else rae
        h = r.get(off)
        if h is None:
            b = max((o for o in r if o <= off), default=None)
            print(k, v, "nearest id", r[b], "+", hex(off - b))
        else:
            print(k, v, "id", h)
    else:
        t = se if k == "seid" else ae
        i = int(v)
        print(k, i, hex(t[i] + 0x140000000) if i in t else None)
