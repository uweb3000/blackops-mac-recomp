#!/usr/bin/env python3
"""Annotated disassembly of the i386 game binary.
usage: dis.py BINARY ADDR [ADDR...]          disassemble the functions at ADDR (hex)
       dis.py BINARY --xref ADDR             functions that call / reference ADDR
       dis.py BINARY --str TEXT              addresses of C strings containing TEXT, and the functions using them
Annotations: import stubs by name, symbols, C strings, Objective-C selectors."""
import bisect, os, struct, subprocess, sys
import lief
import capstone as cs
from capstone import x86 as X

path = sys.argv[1]
here = os.path.dirname(os.path.abspath(__file__))
b = lief.parse(path)
raw = open(path, "rb").read()
segs = [(s.virtual_address, s.virtual_size, s.file_offset, s.file_size) for s in b.segments if s.virtual_size and s.name != "__PAGEZERO"]
sec = {s.name + "." + s.segment_name: s for s in b.sections}


def read(a, n):
    for va, vs, fo, fs in segs:
        if va <= a < va + vs:
            o = a - va
            return raw[fo + o: fo + o + n] if o < fs else b"\0" * n
    return None


def cstr(a, maxlen=120):
    d = read(a, maxlen)
    if not d: return None
    z = d.find(b"\0")
    if z < 2: return None
    s = d[:z]
    if all(32 <= c < 127 or c in (9, 10) for c in s):
        return s.decode().replace("\n", "\\n")
    return None


text = [s for s in b.sections if s.name == "__text"][0]
lo, hi = text.virtual_address, text.virtual_address + text.size

# symbols and function starts
names = {}
for line in subprocess.run(["nm", "-n", path], capture_output=True, text=True, env={"LC_ALL": "C"}).stdout.splitlines():
    p = line.split(" ", 2)
    if len(p) == 3 and p[0]:
        names.setdefault(int(p[0], 16), p[2])
starts_file = os.path.join(here, "..", "game", "starts.txt")
starts = set(a for a in names if lo <= a < hi)
if os.path.exists(starts_file):
    for ln in open(starts_file):
        if ln.strip(): starts.add(int(ln.split()[0], 16))
starts = sorted(starts)

# import stubs + pointer slots
INDIRECT_LOCAL = 0x80000000
ind = b.dynamic_symbol_command
raw_idx = struct.unpack_from("<%dI" % ind.nb_indirect_symbols, raw, ind.indirect_symbol_offset)
syms = list(b.symbols)
def iname(i):
    v = raw_idx[i]
    return None if v & (INDIRECT_LOCAL | 0x40000000) else syms[v].name
imp = {}
s = sec["__symbol_stub.__TEXT"]
for k in range(s.size // s.reserved2):
    imp[s.virtual_address + k * s.reserved2] = iname(s.reserved1 + k)
for nm in ("__nl_symbol_ptr.__DATA", "__la_symbol_ptr.__DATA"):
    s = sec[nm]
    for k in range(s.size // 4):
        imp[s.virtual_address + 4 * k] = "[" + str(iname(s.reserved1 + k)) + "]"

# objc selector refs (old ABI: __OBJC,__message_refs holds pointers to selector strings)
selref = {}
for k, s in sec.items():
    if s.name in ("__message_refs", "__cls_refs"):
        d = read(s.virtual_address, s.size)
        for j in range(0, s.size, 4):
            p = struct.unpack_from("<I", d, j)[0]
            t = cstr(p)
            if t: selref[s.virtual_address + j] = ("@sel " if s.name == "__message_refs" else "@class ") + t


def func_of(a):
    i = bisect.bisect_right(starts, a) - 1
    return starts[i] if i >= 0 else None


def func_end(a):
    i = bisect.bisect_right(starts, a)
    return starts[i] if i < len(starts) else hi


def label(a):
    if a in imp: return imp[a]
    if a in names: return names[a]
    if a in selref: return selref[a]
    if lo <= a < hi:
        f = func_of(a)
        if f == a: return "sub_%x" % a
        return None
    t = cstr(a)
    if t is not None: return '"%s"' % t
    return None


md = cs.Cs(cs.CS_ARCH_X86, cs.CS_MODE_32)
md.detail = True


def notes(i):
    out = []
    for op in i.operands:
        v = None
        if op.type == X.X86_OP_IMM: v = op.imm & 0xFFFFFFFF
        elif op.type == X.X86_OP_MEM and not op.mem.base and not op.mem.index: v = op.mem.disp & 0xFFFFFFFF
        elif op.type == X.X86_OP_MEM and op.mem.base: v = None
        if v is not None and v > 0x1000:
            l = label(v)
            if l: out.append(l)
    return out


def pic_base_notes(ins_list):
    """Mach-O i386 PIC: call next; pop reg -> reg holds that address; annotate [reg+disp]."""
    base = {}
    res = {}
    for k, i in enumerate(ins_list):
        if i.mnemonic == "call" and i.operands[0].type == X.X86_OP_IMM and i.operands[0].imm == i.address + i.size \
                and k + 1 < len(ins_list) and ins_list[k + 1].mnemonic == "pop":
            base[ins_list[k + 1].operands[0].reg] = i.address + i.size
            continue
        for op in i.operands:
            if op.type == X.X86_OP_MEM and op.mem.base in base and not op.mem.index:
                a = (base[op.mem.base] + op.mem.disp) & 0xFFFFFFFF
                l = label(a)
                res.setdefault(i.address, []).append("%x %s" % (a, l or ""))
        if i.operands and i.operands[0].type == X.X86_OP_REG and i.operands[0].reg in base and i.mnemonic not in ("push", "cmp", "test"):
            if not (i.mnemonic == "pop" and k > 0 and ins_list[k - 1].mnemonic == "call"):
                base.pop(i.operands[0].reg, None)
    return res


def dis(a):
    f = func_of(a) if lo <= a < hi else a
    e = func_end(f)
    ins = list(md.disasm(read(f, e - f), f))
    print("\n==== %s  %x-%x (%d bytes)" % (names.get(f, "sub_%x" % f), f, e, e - f))
    pn = pic_base_notes(ins)
    for i in ins:
        n = notes(i) + pn.get(i.address, [])
        print("  %06x  %-7s %-42s %s" % (i.address, i.mnemonic, i.op_str, ("; " + " | ".join(n)) if n else ""))


def all_ins():
    return md.disasm(read(lo, hi - lo), lo)


def xref(t):
    hits = {}
    for f in starts:
        e = func_end(f)
        ins = list(md.disasm(read(f, e - f), f))
        pn = pic_base_notes(ins)
        for i in ins:
            refs = []
            for op in i.operands:
                if op.type == X.X86_OP_IMM: refs.append(op.imm & 0xFFFFFFFF)
                elif op.type == X.X86_OP_MEM and not op.mem.base and not op.mem.index: refs.append(op.mem.disp & 0xFFFFFFFF)
            refs += [int(x.split()[0], 16) for x in pn.get(i.address, [])]
            if t in refs:
                hits.setdefault(f, []).append(i.address)
    for f, l in hits.items():
        print("%s (%x): %s" % (names.get(f, "sub_%x" % f), f, " ".join("%x" % x for x in l)))
    return hits


def summary(f, depth, seen, indent=0):
    """callees, imports and strings used by f (recursively to depth)"""
    f = func_of(f) if lo <= f < hi else f
    if f in seen:
        print("  " * indent + "sub_%x (seen)" % f); return
    seen.add(f)
    e = func_end(f)
    ins = list(md.disasm(read(f, e - f), f))
    strs, calls, imps = [], [], []
    for i in ins:
        for n in notes(i):
            if n.startswith('"') and n not in strs: strs.append(n)
            elif n.startswith("[") or n.startswith("_") and i.mnemonic == "call":
                if n not in imps: imps.append(n)
        if i.mnemonic == "call" and i.operands[0].type == X.X86_OP_IMM:
            t = i.operands[0].imm & 0xFFFFFFFF
            if lo <= t < hi and t not in calls: calls.append(t)
            elif t in imp and imp[t] not in imps: imps.append(imp[t])
    print("  " * indent + "%s (%x, %d bytes)  strings: %s  imports: %s" % (
        names.get(f, "sub_%x" % f), f, e - f, " ".join(strs[:8]) or "-", " ".join(imps[:8]) or "-"))
    if depth > 0:
        for t in calls: summary(t, depth - 1, seen, indent + 1)


args = sys.argv[2:]
if args and args[0] == "--sum":
    d = int(args[1])
    for a in args[2:]: summary(int(a, 16), d, set())
elif args and args[0] == "--xref":
    for a in args[1:]: xref(int(a, 16))
elif args and args[0] == "--str":
    needle = args[1].encode()
    for nm in ("__cstring.__TEXT", "__const.__TEXT"):
        s = sec.get(nm)
        if not s: continue
        d = read(s.virtual_address, s.size)
        p = d.find(needle)
        while p >= 0:
            st = d.rfind(b"\0", 0, p) + 1
            a = s.virtual_address + st
            print("--- %x %r" % (a, d[st:d.find(b'\0', p)][:100]))
            if len(args) > 2: xref(a)
            p = d.find(needle, p + 1)
else:
    for a in args: dis(int(a, 16))
