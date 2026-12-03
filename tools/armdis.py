#!/usr/bin/env python3
"""Thumb/ARM disassembler with literal-pool + PC-relative string resolution.
usage: dis.py file.so start end [--arm]"""
import sys, struct
from capstone import *
from capstone.arm import *
from elftools.elf.elffile import ELFFile

def load(path):
    f=open(path,'rb'); e=ELFFile(f)
    segs=[]
    for s in e.iter_segments():
        if s['p_type']=='PT_LOAD':
            f.seek(s['p_offset']); segs.append((s['p_vaddr'],f.read(s['p_filesz'])))
    syms={}
    for sec in e.iter_sections():
        if sec.name in('.dynsym','.symtab'):
            for s in sec.iter_symbols():
                if s['st_value'] and s.name: syms[s['st_value']&~1]=s.name
    # plt/got relocs
    relocs={}
    for sec in e.iter_sections():
        if sec.name.startswith('.rel') and hasattr(sec,'iter_relocations'):
            sym=e.get_section(sec['sh_link']) if sec['sh_link'] else None
            for r in sec.iter_relocations():
                if sym is not None and r['r_info_sym']:
                    relocs[r['r_offset']]=sym.get_symbol(r['r_info_sym']).name
    return segs,syms,relocs

def rd(segs,addr,n):
    for base,data in segs:
        if base<=addr<base+len(data):
            return data[addr-base:addr-base+n]
    return b''
def cstr(segs,addr):
    b=rd(segs,addr,160)
    if not b: return None
    s=b.split(b'\0')[0]
    if len(s)>=3 and all(32<=c<127 or c in (9,10) for c in s): return s.decode()
    return None

def main():
    path=sys.argv[1]
    if not sys.argv[2][0].isdigit():                       # a symbol name: disassemble the whole function
        e=ELFFile(open(path,'rb')); name=sys.argv[2]
        for sec in e.iter_sections():
            if sec.name in('.dynsym','.symtab'):
                for sy in sec.iter_symbols():
                    if sy.name==name and sy['st_size']:
                        lo=sy['st_value']&~1; hi=lo+sy['st_size']
        sys.argv[2:4]=[str(lo),str(hi)]
    lo,hi=int(sys.argv[2],0),int(sys.argv[3],0)
    arm='--arm' in sys.argv
    segs,syms,relocs=load(path)
    md=Cs(CS_ARCH_ARM,CS_MODE_ARM if arm else CS_MODE_THUMB); md.detail=True; md.skipdata=True
    # plt stubs: map plt addr -> name via simple decode of stubs
    pltname={}
    data=rd(segs,lo,hi-lo)
    regs={}
    for i in md.disasm(data,lo):
        ann=''
        if i.id==ARM_INS_LDR and len(i.operands)==2 and i.operands[1].type==ARM_OP_MEM and i.operands[1].mem.base==ARM_REG_PC:
            pc=(i.address+(4 if not arm else 8))&~3
            a=pc+i.operands[1].mem.disp
            v=struct.unpack('<I',rd(segs,a,4) or b'\0\0\0\0')[0]
            regs[i.operands[0].reg]=v
            ann=f'; =0x{v:x}'
        elif i.mnemonic.startswith('add') and len(i.operands)>=2 and i.operands[-1].type==ARM_OP_REG and i.operands[-1].reg==ARM_REG_PC:
            r=i.operands[0].reg
            if r in regs:
                v=(regs[r]+i.address+(4 if not arm else 8))&0xffffffff
                s=cstr(segs,v); ann=f'; ->0x{v:x}'+(f' "{s}"' if s else '')+(f' <{syms[v]}>' if v in syms else '')
                regs[r]=v
        elif i.mnemonic in('movw','mov','movt') :
            pass
        sym=syms.get(i.address)
        if sym: print(f'\n<{sym}>:')
        print(f'{i.address:6x}: {i.mnemonic:8} {i.op_str:30} {ann}')
main()
