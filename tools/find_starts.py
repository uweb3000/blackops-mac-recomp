#!/usr/bin/env python3
"""Collect function starts for a mostly stripped i386 Mach-O:
   __unwind_info (compact unwind, one entry per function), __eh_frame FDEs, and direct call targets.
usage: find_starts.py BINARY MAC32_TOOLS_DIR OUT_FILE"""
import struct, subprocess, sys
sys.path.insert(0, sys.argv[2])
import lief, eh32
import capstone as cs

path, out = sys.argv[1], sys.argv[3]
b = lief.parse(path)
raw = open(path, "rb").read()
sec = {s.name: s for s in b.sections}
segs = [(s.virtual_address, s.virtual_size, s.file_offset, s.file_size) for s in b.segments if s.virtual_size]

def read(a, n):
    for va, vs, fo, fs in segs:
        if va <= a < va + vs:
            o = a - va
            return raw[fo + o: fo + o + n] if o < fs else b"\0" * n
    raise KeyError(hex(a))

text = sec["__text"]
lo, hi = text.virtual_address, text.virtual_address + text.size
starts = {}

# symbols
for line in subprocess.run(["nm", "-n", path], capture_output=True, text=True, env={"LC_ALL": "C"}).stdout.splitlines():
    p = line.split(" ", 2)
    if len(p) == 3 and p[0] and p[1] in ("T", "t"):
        v = int(p[0], 16)
        if lo <= v < hi: starts.setdefault(v, "sym")
nsym = len(starts)

# compact unwind entries mark where the unwind encoding changes: normally a function start, but hand-written code can
# have entries inside a function (Black Ops' CPU speed loop at 3afd17). Only entries at a frame-pointer prologue count.
def prologue(a):
    return read(a, 1)[0] == 0x55 or read(a, 3) == b"\x8b\xff\x55"

# compact unwind: first-level index + second-level pages
ui = sec.get("__unwind_info")
base = b.imagebase if hasattr(b, "imagebase") else 0x1000 - 0x1000
nunw = 0
if ui:
    d = read(ui.virtual_address, ui.size)
    ver, cgo, cgn, po, pn, io, ic = struct.unpack_from("<7I", d, 0)
    # function offsets are relative to the image's mach header (address of __TEXT segment)
    tseg = [s for s in b.segments if s.name == "__TEXT"][0].virtual_address
    for k in range(ic - 1):
        fo, so, lso = struct.unpack_from("<3I", d, io + 12 * k)
        if not so: continue
        kind = struct.unpack_from("<I", d, so)[0]
        if kind == 2:   # regular
            _, eo, ec = struct.unpack_from("<IHH", d, so)
            for j in range(ec):
                f = struct.unpack_from("<I", d, so + eo + 8 * j)[0] + tseg
                if lo <= f < hi and f not in starts and prologue(f): starts[f] = "unwind"; nunw += 1
        elif kind == 3: # compressed
            _, eo, ec, _, _ = struct.unpack_from("<IHHHH", d, so)
            for j in range(ec):
                e = struct.unpack_from("<I", d, so + eo + 4 * j)[0]
                f = fo + (e & 0xFFFFFF) + tseg
                if lo <= f < hi and f not in starts and prologue(f): starts[f] = "unwind"; nunw += 1

# eh_frame FDEs
neh = 0
eh = sec.get("__eh_frame")
if eh:
    fdes, _ = eh32.parse(read, eh.virtual_address, eh.size)
    for s, e in fdes:
        if lo <= s < hi and s not in starts: starts[s] = "eh"; neh += 1

# direct call targets
md = cs.Cs(cs.CS_ARCH_X86, cs.CS_MODE_32)
code = read(lo, hi - lo)
ncall = 0
for i in range(len(code) - 5):
    if code[i] == 0xE8:
        t = (lo + i + 5 + struct.unpack_from("<i", code, i + 1)[0]) & 0xFFFFFFFF
        if t in starts or not (lo <= t < hi): continue
        # accept only if it disassembles at the call site and the target is a plausible prologue
        if read(t, 3) in (b"\x55\x89\xe5", b"\x55\x8b\xec", b"\x8b\xff\x55"):   # full prologue, see dataptr below
            ins = list(md.disasm(code[i:i + 5], lo + i, 1))
            if ins and ins[0].mnemonic == "call":
                starts[t] = "call"; ncall += 1

# code pointers stored in data (vtables, callback tables): aligned words in __DATA/__const/__data that point
# into __text at a plausible function entry (frame-pointer prologue)
ndata = 0
for nm in ("__const", "__data", "__mod_init_func"):
    for s in b.sections:
        if s.name != nm or s.segment_name not in ("__DATA", "__TEXT"): continue
        d = read(s.virtual_address, s.size)
        for k in range(0, len(d) - 3, 4):
            t = struct.unpack_from("<I", d, k)[0]
            if lo <= t < hi and t not in starts:
                p = read(t, 3)
                # a full frame-pointer prologue: a lone 0x55 byte also occurs inside instructions ([ebp+disp8] modrm)
                if read(t, 3) in (b"\x55\x89\xe5", b"\x55\x8b\xec", b"\x8b\xff\x55"):
                    starts[t] = "dataptr"; ndata += 1
print("code pointers in data: +%d" % ndata)

with open(out, "w") as f:
    for a in sorted(starts):
        if starts[a] != "sym": f.write("%x %s\n" % (a, starts[a]))
print("text %x-%x  symbols %d  +unwind_info %d  +eh_frame %d  +call targets %d  = %d starts"
      % (lo, hi, nsym, nunw, neh, ncall, len(starts)))
