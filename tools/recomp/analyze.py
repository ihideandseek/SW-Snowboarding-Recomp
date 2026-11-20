"""Function discovery and control-flow recovery for the unpacked Xenon image.

Sources of function entry points:
  * .pdata RUNTIME_FUNCTION entries (authoritative extents)
  * direct `bl` targets and tail-branch targets that are not covered by .pdata
  * code in the gaps between .pdata functions (leaf functions without unwind info)
  * code pointers found in data sections (vtables, callbacks)
  * the XEX entry point
"""
import bisect
import struct

from ppc import decode


class Image:
    def __init__(self, info, data):
        self.info = info
        self.data = data
        self.base = info["base"]
        self.code = [s for s in info["sections"] if s["code"]]
        self.code_lo = min(s["address"] for s in self.code)
        self.code_hi = max(s["address"] + s["size"] for s in self.code)
        self._cache = {}
        self.thunks = {}
        for lib in info["imports"]:
            for e in lib["imports"]:
                if "thunk" in e:
                    self.thunks[e["thunk"]] = e["name"]

    def is_code(self, a):
        return any(s["address"] <= a < s["address"] + s["size"] for s in self.code)

    def u32(self, a):
        return struct.unpack_from(">I", self.data, a - self.base)[0]

    def insn(self, a):
        d = self._cache.get(a)
        if d is None:
            d = decode(self.u32(a))
            self._cache[a] = d if d is not None else False
        return d or None


def branch_cond_always(bo):
    return (bo & 0x14) == 0x14


class Function:
    __slots__ = ("start", "end", "pdata", "labels", "switches", "name")

    def __init__(self, start, end, pdata=False):
        self.start = start
        self.end = end
        self.pdata = pdata
        self.labels = set()
        self.switches = {}
        self.name = "sub_%08X" % start


def flow_extent(img, start, limit):
    """Walk reachable code from start, staying below `limit`. Returns end address (exclusive)."""
    seen = set()
    work = [start]
    end = start
    while work:
        a = work.pop()
        while start <= a < limit and a not in seen:
            seen.add(a)
            d = img.insn(a)
            if d is None:
                break
            end = max(end, a + 4)
            n = d.name
            if n == "b":
                t = d.LI if d.AA else a + d.LI
                if d.LK:
                    a += 4
                    continue
                if start <= t < limit:
                    a = t
                    continue
                break
            if n == "bc":
                t = d.BD if d.AA else a + d.BD
                if start <= t < limit and not d.LK:
                    work.append(t)
                if branch_cond_always(d.BO) and not d.LK:
                    break
                a += 4
                continue
            if n in ("bclr", "bcctr"):
                if d.LK or not branch_cond_always(d.BO):
                    a += 4
                    continue
                if n == "bcctr":
                    for t in find_switch_targets(img, a, start) or ():
                        if start <= t < limit:
                            work.append(t)
                break
            if n in ("tw", "twi", "td", "tdi") and d.TO == 31:
                break  # unconditional trap
            a += 4
    return end


def _resolve_lis_addi(img, a, reg, lo_bound, max_back=24):
    """Find value of `reg` built by lis/addi (or lis/ori) before address a."""
    lo = None
    p = a - 4
    steps = 0
    while p >= lo_bound and steps < max_back:
        d = img.insn(p)
        steps += 1
        if d is None:
            return None
        if d.name == "addi" and d.rD == reg and d.rA == reg and lo is None:
            lo = d.SIMM
        elif d.name == "ori" and d.rA == reg and d.rS == reg and lo is None:
            lo = d.UIMM
        elif d.name == "addis" and d.rD == reg and d.rA == 0:
            return ((d.SIMM << 16) + (lo or 0)) & 0xFFFFFFFF
        elif d.name == "addi" and d.rD == reg and d.rA == 0:
            return d.SIMM & 0xFFFFFFFF
        elif getattr(d, "rD", None) == reg and d.name not in ("stw", "std", "stb", "sth", "stwu", "stdu",
                                                                "stfs", "stfd", "cmpi", "cmpli", "cmp", "cmpl"):
            if d.name.startswith("st"):
                pass
            else:
                return None
        p -= 4
    return None


def _find_bound(img, a, reg, lo_bound):
    """Find `cmplwi crX, reg, N` preceding the table load (following mr/rlwinm renames); returns N+1."""
    p = a - 4
    steps = 0
    while p >= lo_bound and steps < 64:
        d = img.insn(p)
        steps += 1
        if d is None:
            return None
        if d.name == "cmpli" and d.rA == reg:
            return d.UIMM + 1
        if d.name in ("rlwinm", "or", "extsw", "rldicl", "clrlwi") and d.f.get("rA") == reg:
            reg = d.rS
        elif d.f.get("rD") == reg and not d.name.startswith(("st", "cmp")):
            return None  # index register redefined (e.g. reloaded) before any bounds check
        elif d.f.get("rA") == reg and d.name in ("and", "andc", "xor", "nor", "slw", "srw", "sraw", "srawi",
                                                   "extsb", "extsh", "andi.", "ori", "xori", "rlwimi"):
            return None
        elif d.name in ("b", "bclr", "bcctr"):
            return None  # left the straight-line block
        p -= 4
    return None


def _unbounded_table_count(img, table, fstart):
    """Switches with no range check (enum index): take consecutive entries that point back into this
    function. A table placed inline in .text ends where the first case body begins."""
    n = 0
    lowest = 0xFFFFFFFF
    while n < 256:
        addr = table + 4 * n
        if addr >= lowest:
            break
        v = img.u32(addr)
        if not (fstart <= v < fstart + 0x20000) or v & 3 or not img.is_code(v):
            break
        lowest = min(lowest, v)
        n += 1
    return n


def find_switch_targets(img, a, fstart):
    """Recognise MSVC jump-table patterns ending at `bctr` (address a). Returns list or None."""
    # find mtctr rX
    p = a - 4
    src = None
    while p >= fstart and p >= a - 16:
        d = img.insn(p)
        if d and d.name == "mtspr" and d.SPR == 9:
            src = d.rD
            break
        p -= 4
    if src is None:
        return None
    q = p - 4
    lo_bound = max(fstart, a - 0x80)
    while q >= lo_bound:
        d = img.insn(q)
        if d is None:
            return None
        if getattr(d, "rD", None) == src or getattr(d, "rA", None) == src and d.name in ("rlwinm", "or", "add"):
            break
        q -= 4
    else:
        return None
    if d.name == "lwzx" and d.rD == src:
        # absolute table: lwzx r0, rTable, rIdx(scaled)
        table = _resolve_lis_addi(img, q, d.rA, lo_bound)
        idx_reg = d.rB
        if table is None:
            table = _resolve_lis_addi(img, q, d.rB, lo_bound)
            idx_reg = d.rA
        if table is None:
            return None
        # idx_reg = rlwinm(i, 2, 0, 29)
        r = q - 4
        count = None
        while r >= lo_bound:
            e = img.insn(r)
            if e and e.name == "rlwinm" and e.rA == idx_reg:
                count = _find_bound(img, r, e.rS, lo_bound)
                break
            r -= 4
        if not count:
            count = _unbounded_table_count(img, table, fstart)
        if not count or count > 4096:
            return None
        return [img.u32(table + 4 * i) for i in range(count)]
    if d.name == "add" and d.rD == src:
        # computed table: base + (lbzx/lhzx table[i] << sh)
        for base_reg, off_reg in ((d.rA, d.rB), (d.rB, d.rA)):
            jbase = _resolve_lis_addi(img, q, base_reg, lo_bound)
            if jbase is None:
                continue
            r = q - 4
            shift = 0
            load = None
            cur = off_reg
            while r >= lo_bound:
                e = img.insn(r)
                if e is None:
                    break
                if e.name == "rlwinm" and e.rA == cur:
                    shift = e.SH
                    cur = e.rS
                elif e.name in ("lbzx", "lhzx") and e.rD == cur:
                    load = e
                    r -= 4
                    break
                r -= 4
            if load is None:
                continue
            table = _resolve_lis_addi(img, r + 4, load.rA, lo_bound)
            idx = load.rB
            if table is None:
                table = _resolve_lis_addi(img, r + 4, load.rB, lo_bound)
                idx = load.rA
            if table is None:
                continue
            count = _find_bound(img, r + 4, idx, lo_bound)
            if not count or count > 4096:
                continue
            size = 1 if load.name == "lbzx" else 2
            out = []
            for i in range(count):
                if size == 1:
                    v = img.data[table + i - img.base]
                else:
                    v = struct.unpack_from(">H", img.data, table + 2 * i - img.base)[0]
                out.append((jbase + (v << shift)) & 0xFFFFFFFF)
            return out
    return None


def discover(img, pdata_funcs, extra_entries=()):
    funcs = {}
    for a, l in pdata_funcs:
        if a not in funcs or funcs[a].end < a + l:
            funcs[a] = Function(a, a + l, True)

    def sorted_starts():
        return sorted(funcs)

    entries = set(extra_entries)
    entries.add(img.info["entry_point"])

    # 1) gap code: split gaps between pdata functions into leaf functions
    starts = sorted_starts()
    bounds = [(s.start, s.end) for s in sorted(funcs.values(), key=lambda f: f.start)]
    gap_list = []
    cursor = img.code_lo
    for s, e in bounds:
        if s > cursor:
            gap_list.append((cursor, s))
        cursor = max(cursor, e)
    for sec in img.code:
        se = sec["address"] + sec["size"]
        if cursor < se:
            gap_list.append((max(cursor, sec["address"]), se))
    for gs, ge in gap_list:
        a = gs
        while a < ge:
            w = img.u32(a)
            if w == 0 or img.insn(a) is None:
                a += 4
                continue
            entries.add(a)
            end = flow_extent(img, a, ge)
            a = max(end, a + 4)

    # 2) direct call / tail targets and data pointers into code
    changed = True
    rounds = 0
    while changed and rounds < 8:
        rounds += 1
        changed = False
        for e in list(entries):
            if e in funcs or not img.is_code(e) or img.insn(e) is None:
                continue
            starts = sorted_starts()
            i = bisect.bisect_right(starts, e)
            limit = starts[i] if i < len(starts) else img.code_hi
            # entries inside an existing function get their own (overlapping) body
            j = i - 1
            if j >= 0 and e < funcs[starts[j]].end:
                limit = funcs[starts[j]].end
            funcs[e] = Function(e, flow_extent(img, e, limit))
            changed = True
        new_entries = set()
        for f in funcs.values():
            a = f.start
            while a < f.end:
                d = img.insn(a)
                if d is not None and d.name == "b":
                    t = d.LI if d.AA else a + d.LI
                    if (d.LK or not (f.start <= t < f.end)) and t not in funcs and t not in img.thunks \
                            and img.is_code(t):
                        new_entries.add(t)
                elif d is not None and d.name == "bc":
                    t = d.BD if d.AA else a + d.BD
                    if not (f.start <= t < f.end) and t not in funcs and img.is_code(t):
                        new_entries.add(t)
                a += 4
        new_entries -= set(funcs)
        if new_entries:
            entries |= new_entries
            changed = True
    return funcs


def data_code_pointers(img):
    """Aligned 32-bit words in data sections that point at plausible instruction starts."""
    out = set()
    for s in img.info["sections"]:
        if s["code"] or s["name"] in (".pdata", ".reloc"):
            continue
        off = s["address"] - img.base
        blob = img.data[off:off + s["size"]]
        for i in range(0, len(blob) - 3, 4):
            v = struct.unpack_from(">I", blob, i)[0]
            if img.code_lo <= v < img.code_hi and not v & 3 and img.is_code(v):
                out.add(v)
    return out


def code_address_constants(img, funcs):
    """lis/addi pairs that materialise code addresses (callbacks, thread entry points)."""
    out = set()
    for f in funcs.values():
        a = f.start
        hi = {}
        while a < f.end:
            d = img.insn(a)
            if d is not None:
                if d.name == "addis" and d.rA == 0:
                    hi[d.rD] = (d.SIMM << 16) & 0xFFFFFFFF
                elif d.name == "addi" and d.rA in hi:
                    v = (hi[d.rA] + d.SIMM) & 0xFFFFFFFF
                    if img.code_lo <= v < img.code_hi and not v & 3 and img.is_code(v):
                        out.add(v)
                elif d.name in ("ori",) and d.rS in hi:
                    v = hi[d.rS] | d.UIMM
                    if img.code_lo <= v < img.code_hi and not v & 3 and img.is_code(v):
                        out.add(v)
            a += 4
    return out


def label_pass(img, funcs):
    """Record branch-target labels and switch tables inside each function.

    Switch targets outside the function body (a later entry point truncated it) become tail calls;
    their addresses are returned so the caller can create functions for them.
    """
    unresolved = 0
    needed = set()
    for f in funcs.values():
        a = f.start
        while a < f.end:
            d = img.insn(a)
            if d is not None:
                if d.name == "b" and not d.LK:
                    t = d.LI if d.AA else a + d.LI
                    if f.start <= t < f.end:
                        f.labels.add(t)
                elif d.name == "bc" and not d.LK:
                    t = d.BD if d.AA else a + d.BD
                    if f.start <= t < f.end:
                        f.labels.add(t)
                elif d.name == "bcctr" and not d.LK:
                    targets = find_switch_targets(img, a, f.start)
                    if targets and all(img.is_code(t) for t in targets):
                        f.switches[a] = targets
                        for t in targets:
                            if f.start <= t < f.end:
                                f.labels.add(t)
                            elif t not in funcs:
                                needed.add(t)
                    else:
                        unresolved += 1
            a += 4
    return unresolved, needed


def add_entries(img, funcs, entries):
    """Create functions for extra entry points (flow-bounded by the next known start)."""
    starts = sorted(funcs)
    for e in sorted(entries):
        if e in funcs:
            continue
        i = bisect.bisect_right(starts, e)
        limit = starts[i] if i < len(starts) else img.code_hi
        j = i - 1
        if j >= 0 and e < funcs[starts[j]].end:
            limit = funcs[starts[j]].end
        funcs[e] = Function(e, flow_extent(img, e, limit))
