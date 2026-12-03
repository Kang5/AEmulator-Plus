#!/usr/bin/env python3
"""Static extraction from the firmware's encoder libraries (libGLESv1_enc, libGLESv2_enc, lib_renderControl_enc).
Every encoder is: StartSend(client, opcode, payloadBytes, option) ; stores its arguments in the buffer ; EndSend ;
[ReadResult(n, dst)...] [SharedPointer for big pointers]. Prints one JSON object per function:
  name, op, payload (constant bytes or null), opt (2 = sync), reads (ReadResult sizes in order, 'var' = computed), sp (uses SharedPointer)
usage: extract_ops.py lib.so [prefix]"""
import sys, json
from capstone import *
from capstone.arm import *
from elftools.elf.elffile import ELFFile
path=sys.argv[1]; prefix=sys.argv[2] if len(sys.argv)>2 else ''
f=open(path,'rb'); e=ELFFile(f)
segs=[(s['p_vaddr'],s.data()) for s in e.iter_segments() if s['p_type']=='PT_LOAD']
def rd(a,n):
    for b,d in segs:
        if b<=a<b+len(d): return d[a-b:a-b+n]
    return b''
dyn=list(e.get_section_by_name('.dynsym').iter_symbols())
def addr(sub):
    return {s['st_value']&~1 for s in dyn if sub in s.name and s['st_shndx']!='SHN_UNDEF'}
# mangled names: StartSend / ReadResult / SharedPointer ctors
START=addr('AdssOglClient9StartSend'); READ=addr('AdssOglClient10ReadResult'); SP=addr('SharedPointerC')
md=Cs(CS_ARCH_ARM,CS_MODE_THUMB); md.detail=True; md.skipdata=True
out=[]
for s in dyn:
    n=s.name
    if not n.endswith('_enc') or s['st_shndx']=='SHN_UNDEF' or s['st_info']['type']!='STT_FUNC': continue
    if not n.startswith(prefix or ('rc' if 'renderControl' in path else 'gl')): continue
    a=s['st_value']&~1
    op=size=opt=None; reads=[]; sp=False; regs={}
    for i in md.disasm(rd(a,s['st_size']),a):
        m=i.mnemonic
        if m in('movw','mov.w','movs','mov') and len(i.operands)==2 and i.operands[0].type==ARM_OP_REG:
            if i.operands[1].type==ARM_OP_IMM: regs[i.operands[0].reg]=i.operands[1].imm&0xffffffff
            else: regs.pop(i.operands[0].reg,None)
        elif m in('add','add.w','adds','ldr','ldr.w','lsls','sub','sub.w','subs','mul','orr') and i.operands and i.operands[0].type==ARM_OP_REG:
            regs.pop(i.operands[0].reg,None)
        if m in('bl','blx','b.w','b') and i.operands and i.operands[0].type==ARM_OP_IMM:
            t=i.operands[0].imm&~1
            if t in START and op is None:
                op=regs.get(ARM_REG_R1); size=regs.get(ARM_REG_R2); opt=regs.get(ARM_REG_R3)
                if op is not None and op<0x100: op=None
            elif t in READ: reads.append(regs.get(ARM_REG_R1,'var'))
            elif t in SP: sp=True
            if m in('bl','blx'):
                for r in (ARM_REG_R0,ARM_REG_R1,ARM_REG_R2,ARM_REG_R3): regs.pop(r,None)
    out.append(dict(name=n[:-4],op=op,payload=size,opt=opt,reads=reads,sp=sp))
for o in sorted(out,key=lambda x:(x['op'] is None,x['op'] or 0)): print(json.dumps(o))
