#!/usr/bin/env python3
"""List the call sites of renderControl client-context slots (slot = (rc index + 1) * 4) in a library: rcsites.py lib.so 0x58 [window]"""
import sys,re
from capstone import *
from capstone.arm import *
from elftools.elf.elffile import ELFFile
sys.path.insert(0,'tools')
path=sys.argv[1]; want=[int(x,0) for x in sys.argv[2].split(',')]; win=int(sys.argv[3]) if len(sys.argv)>3 else 14
e=ELFFile(open(path,'rb'))
segs=[(s['p_vaddr'],s.data()) for s in e.iter_segments() if s['p_type']=='PT_LOAD']
text=e.get_section_by_name('.text'); base=text['sh_addr']; data=text.data()
for mode in (CS_MODE_THUMB,):
    md=Cs(CS_ARCH_ARM,mode); md.detail=True; md.skipdata=True
    ins=list(md.disasm(data,base))
    for k,i in enumerate(ins):
        if i.mnemonic.startswith('ldr') and len(i.operands)==2 and i.operands[1].type==ARM_OP_MEM and i.operands[1].mem.disp in want and i.operands[1].mem.base!=ARM_REG_PC and i.operands[1].mem.base!=ARM_REG_SP:
            # followed by a blx of that register within 14 instructions
            reg=i.operands[0].reg
            if any(j.mnemonic in('blx','bx') and j.operands and j.operands[0].type==ARM_OP_REG and j.operands[0].reg==reg for j in ins[k+1:k+16]):
                print('=== slot 0x%x at 0x%x'%(i.operands[1].mem.disp,i.address))
                for j in ins[max(0,k-win):k+14]: print('  %x: %s %s'%(j.address,j.mnemonic,j.op_str))
