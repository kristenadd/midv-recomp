import re,collections
ins=[]
for l in open('dec/text.s'):
    m=re.match(r'^(8[0-9a-f]{7}):\s+(\S+)\s*(.*)$',l)
    if m: ins.append((int(m.group(1),16),m.group(2),re.sub(r'<(?!\w+>$).*?>','',m.group(3))))
idx={a:i for i,(a,_,_) in enumerate(ins)}
ret={}
for x in re.finditer(r'^//==== (\w+) (\S+) .*\n//ARGS.* RET (\S+)',open('dec/x.c').read(),re.M): ret[x.group(2)]=x.group(3)
names={}
for l in open('syms.txt'):
    p=l.split()
    if len(p)>5 and p[2]=='2': names[int(p[0],16)]=p[5]
import bisect
fs=sorted((int(x.group(1),16),x.group(2)) for x in re.finditer(r'^//==== (\w+) (\S+)',open('dec/x.c').read(),re.M))
def rv(a):
    i=bisect.bisect_right(fs,(a,'~'))-1
    return ret.get(fs[i][1],'').startswith('v0')
WR0={'sw','sb','sh','sd','swc1','sdc1','mtc1','mult','multu','div','divu','beq','bne','beql','bnel','blez','bgtz','bltz','bgez','blezl','bgtzl','bltzl','bgezl','beqz','bnez','beqzl','bnezl','mthi','mtlo','ctc1','dmtc1'}
r=collections.defaultdict(set)
def reads(i,seen,d):
    # is $2 read before it is written, from instruction i on?
    while i<len(ins) and d<40:
        if i in seen: return False
        seen.add(i); a,o,p=ins[i]; d+=1
        regs=re.findall(r'\$(\w+)',p)
        src=regs if o in WR0 else regs[1:]
        if o=='jr':
            b=ins[i+1] if i+1<len(ins) else None
            return p.startswith('$ra') and not(b and re.match(r'\$2\b',b[2])) and rv(a)
        if o in('jal','jalr'): return False
        if '2' in src: return True
        dst=regs[0] if regs and o not in WR0 else None
        if o=='j':
            m=re.match(r'(0x\w+)',p); t=(int(m.group(1),16)|0x80000000)
            b=ins[i+1]; br=re.findall(r'\$(\w+)',b[2])
            if '2' in (br if b[1] in WR0 else br[1:]): return True
            if br and br[0]=='2' and b[1] not in WR0: return False
            if t not in idx: return False
            i=idx[t]; continue
        if o in WR0 and o.startswith('b'):
            m=re.search(r'0x(\w+)',p)
            if m and int(m.group(1),16) in idx:
                b=ins[i+1]; br=re.findall(r'\$(\w+)',b[2])
                if '2' in (br if b[1] in WR0 else br[1:]): return True
                if not (br and br[0]=='2' and b[1] not in WR0) and reads(idx[int(m.group(1),16)],seen,d): return True
        if dst=='2': return False
        i+=1
    return False
for i,(a,o,p) in enumerate(ins):
    if o!='jal': continue
    m=re.match(r'(0x\w+)',p); t=int(m.group(1),16)|0x80000000
    n=names.get(t,'FUN_%08x'%t)
    b=ins[i+1]
    if reads(i+2,set(),0): r[n].add(a)
lib=open('../calspeed/src/game/lib.h').read()
for n,s in sorted(r.items()):
    x=ret.get(n); l=re.search(r'^(?:inline )?([\w<> ]+?) %s\('%n,lib,re.M)
    if x=='<VOID>' or (l and l.group(1)=='void'): print(n,x,l and l.group(1),len(s),['%x'%q for q in sorted(s)[:4]])
