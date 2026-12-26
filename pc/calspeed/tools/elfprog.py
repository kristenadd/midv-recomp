#!/usr/bin/env python3
"""elfprog.py <vmunix> <flat program> <symbols>: the game's program as it lies in memory from 0x80000000 (2 MB), and its symbols as
lines of "address size type bind section name" (type 2 a function, 1 a variable, 4 a source file). Written because the ELF has an odd
section index at which Ghidra's and LLVM's own readers give up on the symbols."""
import struct
import sys

e = open(sys.argv[1], 'rb').read()
ram = bytearray(0x200000)
at, count = struct.unpack_from('<I', e, 28)[0], struct.unpack_from('<H', e, 44)[0]
for i in range(count):
    kind, offset, address, _, size = struct.unpack_from('<5I', e, at + 32 * i)
    a = address & 0x1fffffff
    if kind == 1 and size and a + size <= len(ram):
        ram[a:a + size] = e[offset:offset + size]
open(sys.argv[2], 'wb').write(ram)

at, count = struct.unpack_from('<I', e, 32)[0], struct.unpack_from('<H', e, 48)[0]
S = [struct.unpack_from('<10I', e, at + 40 * i) for i in range(count)]
table = next(s for s in S if s[1] == 2)
strings = S[table[6]] if table[6] < count and S[table[6]][1] == 3 else max((s for s in S if s[1] == 3), key=lambda s: s[5])
out = []
for o in range(table[4], table[4] + table[5], 16):
    name, value, size, info, _, section = struct.unpack_from('<IIIBBH', e, o)
    p = strings[4] + name
    text = e[p:e.find(b'\0', p)].decode('latin1')
    if text:
        out.append((value, size, info & 15, info >> 4, section, text))
open(sys.argv[3], 'w').write('\n'.join('%08x %x %d %d %x %s' % x for x in sorted(out)))
print(len(out), 'symbols')
