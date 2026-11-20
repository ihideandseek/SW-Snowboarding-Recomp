"""Ordinal -> export name tables for the Xbox 360 system libraries this title imports.

Tables live in tools/exports/<library>.txt as "ordinal name" lines (hex ordinal).
"""
import os

_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "exports")
_CACHE = {}


def _table(lib):
    key = lib.lower().split(".")[0]
    if key not in _CACHE:
        table = {}
        path = os.path.join(_DIR, key + ".txt")
        if os.path.exists(path):
            for line in open(path, encoding="utf-8"):
                line = line.split("#", 1)[0].split()
                if len(line) >= 2:
                    table[int(line[0], 16)] = line[1]
        _CACHE[key] = table
    return _CACHE[key]


def export_name(lib, ordinal):
    name = _table(lib).get(ordinal)
    if name:
        return name
    return "__imp_%s_%03X" % (lib.lower().split(".")[0], ordinal)
