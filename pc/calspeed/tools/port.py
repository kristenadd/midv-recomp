#!/usr/bin/env python3
"""port.py <decompiled.c> <symbols> <out folder>: the game's own functions as C++ that compiles anywhere (src/game).

The decompiler's text (Ghidra, its printer changed so that every cast says whether it converts or keeps the bits, and every
global says its type) becomes C++: pointers P<T>, the globals G(type, address), a function's own records in a frame."""
import re, sys, os, struct, collections
src, syms, out = sys.argv[1:4]
AREAS = [(0x80012000,'main'),(0x8001e6d0,'loaders'),(0x80024a10,'effects'),(0x80028998,'road'),(0x8002d300,'maths'),(0x80034030,'world'),
 (0x80036124,'trackselect'),(0x80037800,'cars'),(0x8003b000,'carsel'),(0x8003d048,'driving'),(0x8003fa88,'attract'),(0x800439e4,'hud'),
 (0x800454bc,'traffic'),(0x8004bc90,'draw'),(0x80052920,'nav'),(0x80054168,'collision'),(0x8005dd00,'scores'),(0x80060100,'trees'),
 (0x80062d30,'controls'),(0x800662fc,'sound'),(0x8006cdf0,'network'),(0x80075020,None),(0x8007b000,'settings'),(0x800b0000,None)]
here = os.path.dirname(os.path.abspath(__file__))
skip = set(); fixes = {}
skiparea = set()
p = os.path.join(here, 'port_fixes.txt')     # "skip name", or "fix name", "< text" lines and "> text" lines
if os.path.exists(p):
    cur = None; old = new = None
    for l in open(p):
        l = l.rstrip('\n')
        if l.startswith('skip '): skip.update(l.split()[1:])
        elif l.startswith('leave '): skiparea.update(l.split()[1:])
        elif l.startswith('fix '): cur = l.split()[1]
        elif l.startswith('< '): fixes.setdefault(cur, []).append([l[2:], None])
        elif l.startswith('> ') or l == '>': fixes[cur][-1][1] = l[2:]
addr = {}
for l in open(syms):
    q = l.split()
    if len(q) > 5 and q[0] >= '80000000' and q[2] in '012': addr.setdefault(q[5], int(q[0], 16))
used = {}
def num(n):
    m = re.match(r'(?:[A-Za-z]*(?:Ram|_))?(0x)?([0-9a-fA-F]{8})$', n) if not n in addr else None
    if m: return '0x' + m.group(2)
    m = re.match(r'0x([0-9a-f]+)$', n)
    if m: return n
    m = re.match(r'(?:s_|u_|PTR_|switchD|DOUBLE_|FLOAT_).*_([0-9a-f]{8})(?:$|::)', n)
    if m: return '0x' + m.group(1)
    if n in addr: used[n] = addr[n]; return 'k_' + n
    m = re.search(r'([0-9a-f]{8})$', n)
    if m: return '0x' + m.group(1)
    raise SystemExit('no address for ' + n)
def typ(t): return t.replace('Zl','<').replace('Zr','>').replace('Zc',',').replace('Zs',' ')
def globs(t):
    t = re.sub(r'A?GQ(\w+?)QQ((?:(?!QE).)+)QE\._(\d+)_(\d+)_', lambda m: 'G(undefined%s, %s + %s)' % (m.group(4) if m.group(4) in '1248' else '1', num(m.group(2)), m.group(3)), t)
    t = re.sub(r'&GQ(\w+?)QQ((?:(?!QE).)+)QE', lambda m: 'A(%s, %s)' % (typ(m.group(1)), num(m.group(2))), t)
    t = re.sub(r'AGQ(\w+?)QQ((?:(?!QE).)+)QE', lambda m: 'A(%s, %s)' % (typ(m.group(1)), num(m.group(2))), t)
    return re.sub(r'GQ(\w+?)QQ((?:(?!QE).)+)QE', lambda m: 'G(%s, %s)' % (typ(m.group(1)), num(m.group(2))), t)
text = re.sub(r'\bsize_t\b', 'uint', open(src).read())
# (the pots are signed: the wheel is -100 ... 100)
text = re.sub(r'GQundefined1QQ(ad8val|DAT_804919c9|DAT_804919ca)QE', r'GQint8_tQQ\1QE', text)
funcs = []
for x in re.split(r'^//==== ', text, flags=re.M)[1:]:
    head, body = x.split('\n', 1); where, body = body.split('\n', 1)     # "//ARGS a0_lo:4 f12:4 Stack[0x10]:4 RET f0:4"
    a, n = head.split()[:2]; a = int(a, 16)
    area = None
    for b, nm in AREAS:
        if a >= b: area = nm
    if a < 0x80012000 or area is None or area in skiparea or n in skip: continue
    funcs.append([a, n, area, body, where.split(' RET ')[0].split()[1:]])
names = {f[1]: f[0] for f in funcs}
protos, bodies, wraps = [], collections.defaultdict(list), []
for a, n, area, b, where in funcs:
    b = re.sub(r'/\*.*?\*/', '', b, flags=re.S)
    b = globs(b)
    i = b.index('\n{'); sig = ' '.join(b[:i].split()); b = b[i+1:]
    for old, new in fixes.get(n, []):
        if old not in sig + '\n' + b: print('fix not used:', n, old); continue
        sig, b = sig.replace(old, new), b.replace(old, new)
    # a number that is none stands for -1; a switch on a float is one on its bits
    fb = lambda v: str(struct.unpack('<i', struct.pack('<f', float(v)))[0])
    b = re.sub(r'((?:[GA]\([^()]*\)|\*?\w+|\*?P<float>\([^()]*\)|\*\(P<float>\)\([^()]*\))) (==|!=) -NAN', r'bits<uint32_t>(float(\1)) \2 kAllOnes', b)
    b = b.replace('-NAN', 'bits<float>(kAllOnes)'); b = re.sub(r'(?<!\w)NAN\b', 'bits<float>(kAllButSign)', b)
    b = re.sub(r'switch\((\w+)\)( ?\{\s*case [-0-9.e]+f:)', r'switch((biti<int>)\1)\2', b)
    b = re.sub(r'case ([-0-9.e]+)f:', lambda m: 'case %s:' % fb(m.group(1)), b)
    b = re.sub(r'G\(undefined4, 0xb7100000\) = 0;', ';', b)                                    # the watchdog
    b = re.sub(r'do \{\s*\} while', 'do { idle(); } while', b)
    b = re.sub(r'\bswitch\((.*)\) \{\n', r'switch(num(\1)) {\n', b); b = re.sub(r'\bswitch\((?!num)(.*)\) \{', r'switch(num(\1)) {', b)
    # the records on the stack
    stk = re.findall(r'^  (?!return )([\w<>]+) (\w*Stack_([0-9a-f]+))((?: ?\[\d+\])*);\n', b, re.M)
    top = max([int(s[2], 16) for s in stk] + [0])
    decl = []
    for t, v, off, arr in stk:
        b = re.sub(r'^  %s %s(?: ?\[\d+\])*;\n' % (re.escape(t), v), '', b, count=1, flags=re.M)
        if arr:
            decl.append('  const P<%s> %s(fr.top - 0x%s, 0);' % (t, v, off))
        else:
            b = re.sub(r'&%s\b' % v, 'P<%s>(fr.top - 0x%s, 0)' % (t, off), b)
            if re.search(r'\b%s\b' % v, b): decl.append('  %s &%s = *P<%s>(fr.top - 0x%s, 0);' % (t, v, t, off))
    if top: decl.insert(0, '  Frame fr(0x%x);' % ((top + 0x47) & ~0xf))
    b = b.replace('{\n', '{\n' + '\n'.join(decl) + ('\n' if decl else ''), 1)
    b = re.sub(r'^  (?!return )([\w<>]+) ((?:extraout|unaff|in)_\w+);', r'  \1 \2 = \1(0);', b, flags=re.M)
    # a function's name that is not a call: its address
    b = re.sub(r'(?<![\w.])&?([A-Za-z_]\w*)\b(?!\s*\()', lambda m: 'A(undefined1, 0x%x)' % names[m.group(1)] if m.group(1) in names else m.group(0), b)
    b = re.sub(r'\n\s*\n+', '\n', b).strip()
    if n == 'main': sig = re.sub(r'\bmain\b', 'game_main', sig)
    protos.append(sig + ';')
    bodies[area].append('// %08x\n%s\n%s\n' % (a, sig, b.replace('  ', '\t') if False else b))
    m = re.match(r'([\w<>]+) (\w+)\((.*)\)$', sig)
    if not m: raise SystemExit('signature: ' + sig)
    params = [q.strip() for q in m.group(3).split(',') if q.strip() and q.strip() != 'void']
    args = []
    for k, q in enumerate(params):
        t = q.rsplit(' ', 1)[0]; w = where[k] if k < len(where) else 'a%d' % k
        if w.startswith('f1'): args.append('a.f[%d]' % (int(w[1:3]) // 2 - 6)); continue
        r_ = re.match(r'a(\d)|Stack\[0x(\w+)\]', w); at = int(r_.group(1)) if r_.group(1) else int(r_.group(2), 16) // 4
        args.append('bits<float>(uint32_t(a.i[%d]))' % at if t in ('float', 'double') else '%s(undefined8(a.i[%d]))' % (t, at))
    c = '%s(%s)' % (m.group(2), ', '.join(args))
    r = m.group(1)
    body = '%s; return 0;' % c if r == 'void' else 'return bits<uint32_t>(%s);' % c if r == 'float' else 'return bits<uint64_t>(double(%s));' % c if r == 'double' else 'return uint64_t(longlong(%s));' % c
    wraps.append('\t{0x%08x, "%s", "%s", [](const Args &a) -> uint64_t { (void)a; %s }},' % (a, n, r, body))
os.makedirs(out, exist_ok=True)
for f in os.listdir(out):
    if f.startswith('g_') and f.endswith('.cpp'): os.remove(os.path.join(out, f))
w = lambda f, t: open(os.path.join(out, f), 'w').write(t)
note = '// Written by tools/port.py from the game\'s own program; changes belong in tools/port_fixes.txt.\n'
w('game.h', note + '#pragma once\n#include "rt.h"\n#include "names.h"\n#include "lib.h"\n\nnamespace game {\n\n' + '\n'.join(protos) + '\n\n}   // namespace game\n')
for area, l in bodies.items():
    w('g_%s.cpp' % area, note + '#include "game.h"\n\nnamespace game {\n\n' + '\n'.join(l) + '\n}   // namespace game\n')
w('names.h', note + '#pragma once\n#include <cstdint>\nnamespace game {\n' + ''.join('constexpr uint32_t k_%s = 0x%08x;\n' % (k, v) for k, v in sorted(used.items(), key=lambda z: z[1])) + '}\n')
w('g_calls.cpp', note + '#include "game.h"\n#include "calls.h"\n\nnamespace game {\n\nconst Entry kEntries[] = {\n' + '\n'.join(wraps) + '\n};\nconst int kEntryCount = int(sizeof kEntries / sizeof kEntries[0]);\n\n}   // namespace game\n')
print(len(funcs), 'functions,', len(used), 'named globals')
