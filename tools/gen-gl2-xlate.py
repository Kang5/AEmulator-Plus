#!/usr/bin/env python3
"""Builds native/guestshim/adss_gl2_tab.h: the table that turns the firmware's GLES2 wire format (libGLESv2_enc.so, goldfish style,
opcodes 2048..2255) into the open bridge's stream (native/glbridge, g_api.h).
  python3 tools/gen-gl2-xlate.py <libGLESv2_enc.so> > native/guestshim/adss_gl2_tab.h        (needs /usr/include/GLES2 and tools/extract_ops.py)
Wire (read off the encoders): the parameters in signature order, GLboolean/GLubyte 1 byte, GLshort 2, everything else 4 (GLintptr too);
a plain input array is {u32 len, bytes}; an output array {u32 len} and its bytes come back in the reply; a function that uses SharedPointer
leaves a 4 byte slot where each pointer parameter is and appends one 16 byte SharedPointer per pointer at the end. Replies: the output arrays
in order, then the return value (GLboolean 1 byte, else 4), then SharedPointer outputs."""
import json, re, subprocess, sys, os
sys.path.insert(0, os.path.dirname(__file__))
import gl2sigs
lib = sys.argv[1]
E = [json.loads(l) for l in subprocess.run([sys.executable, os.path.join(os.path.dirname(__file__), 'extract_ops.py'), lib, 'gl'], capture_output=True, text=True).stdout.splitlines()]
S = gl2sigs.load()
G = open(os.path.join(os.path.dirname(__file__), '..', 'native/glbridge/g_api.h')).read()
# bridge: opcode = position in the IDX_ enum; the hand-written ones have no body
enum = re.search(r'enum\s*\{(.*?)\};', G, re.S).group(1)
idx = {n: i for i, n in enumerate(re.findall(r'IDX_(\w+)', enum))}
btok = {}
for m in re.finditer(r'static [^\n]*? e_(\w+)\([^\n]*?\) \{ struct ts \*T = TS\(\);([^\n]*)\}', G):
    body = m.group(2)
    mb = re.search(r'begin\(T, (\d+),', body)
    toks = re.findall(r'\b(put32|putf|put64|putblob)\(', body)
    btok[m.group(1)] = (int(mb.group(1)) if mb else None, ''.join({'put32': '4', 'putf': '4', 'put64': '8', 'putblob': 'B'}[t] for t in toks))
for n, (op, t) in btok.items():
    if op is not None and idx.get(n) != op: print('// bridge opcode mismatch', n, op, idx.get(n), file=sys.stderr)

def tsize(t):
    t = t.replace('const', '').strip()
    return 1 if t in ('GLboolean', 'GLubyte', 'GLbyte') else 2 if t in ('GLshort', 'GLushort') else 4
ALIAS = {'glGenVertexArraysOES': 'glGenVertexArrays', 'glBindVertexArrayOES': 'glBindVertexArray', 'glDeleteVertexArraysOES': 'glDeleteVertexArrays',
         'glIsVertexArrayOES': 'glIsVertexArray', 'glTexImage3DOES': 'glTexImage3D', 'glTexSubImage3DOES': 'glTexSubImage3D',
         'glCompressedTexImage3DOES': 'glCompressedTexImage3D', 'glCompressedTexSubImage3DOES': 'glCompressedTexSubImage3D',
         'glCopyTexSubImage3DOES': 'glCopyTexSubImage3D', 'glFramebufferTexture3DOES': 'glFramebufferTexture3D', 'glDiscardFramebufferEXT': 'glInvalidateFramebuffer',
         'glGetProgramBinaryOES': 'glGetProgramBinary', 'glProgramBinaryOES': 'glProgramBinary', 'glMapBufferOES': None, 'glUnmapBufferOES': 'glUnmapBuffer'}
SPECIAL = {'glShaderString': 1, 'glVertexAttribPointerData': 2, 'glVertexAttribPointerOffset': 3, 'glDrawElementsData': 4, 'glDrawElementsOffset': 5,
           'glDrawArrays': 6, 'glFinishRoundTrip': 7, 'glGetCompressedTextureFormats': 8}
PIXFUNCS = {'glTexImage2D', 'glTexSubImage2D', 'glTexImage3DOES', 'glTexSubImage3DOES', 'glCompressedTexImage2D', 'glCompressedTexSubImage2D',
            'glCompressedTexImage3DOES', 'glCompressedTexSubImage3DOES'}       # the bridge sends their pixels as {mode 0 none | 1 blob, blob}
rows = {}; report = []
for e in E:
    n = e['name']; op = e['op']
    if n in SPECIAL:
        rows[op - 2048] = (n, 0xffff, SPECIAL[n], '', 'v'); continue
    if n not in S: report.append(f'{n}: no header signature'); continue
    ret, ps = S[n]
    sp = e['sp']; w = ''; tail = ''; outs = []
    for t, pn in ps:
        if '*' in t:
            if sp:
                w += 'p'; tail += ('S' if 'const' in t else 's')
            else:
                w += 'I' if 'const' in t else 'O'
        else:
            w += {1: 'b', 2: 'h', 4: 'i'}[tsize(t)]
    w += tail
    if n == 'glGetProgramInfoLog': w = 'iiOps'          # length is a plain out array, infoLog a SharedPointer (read off the encoder)
    r = 'v' if ret == 'void' else ('1' if ret == 'GLboolean' else '4')
    bn = ALIAS.get(n, n)
    if bn is None or bn not in idx: report.append(f'{n}: bridge has no {bn or n}'); continue
    bo = idx[bn]
    # check against the encoder's constant payload size
    if e['payload'] is not None and not any(c in w for c in 'IOSsp'):
        exp = sum({'b': 1, 'h': 2, 'i': 4}[c] for c in w)
        if exp != e['payload']: report.append(f'{n}: wire says {e["payload"]} bytes, signature gives {exp}')
    # bridge tokens: one per scalar / blob
    bt = btok.get(bn)
    if bt:
        want = ''.join(('B' if 'const' in t else '') if '*' in t else '4' for t, _ in ps)
        got = bt[1].replace('8', '4')
        if want != got: report.append(f'{n}: bridge sends {bt[1]} for wire {w}')
    # replies: count the encoder's reads against our idea of them
    nout = sum(1 for c in w if c == 'O') + (1 if r != 'v' else 0)
    if e['reads'] and len(e['reads']) != nout and not sp: report.append(f'{n}: encoder reads {e["reads"]}, wire {w} ret {r}')
    rows[op - 2048] = (n, bo, 1 if n in PIXFUNCS else 0, w, r, bt[1] if bt else None)

print('/* GENERATED by tools/gen-gl2-xlate.py from %s and native/glbridge/g_api.h - do not edit.\n * emugl opcode - 2048 -> bridge opcode, wire (see the generator), return. */' % os.path.basename(lib))
print('#ifndef ADSS_GL2_TAB_H\n#define ADSS_GL2_TAB_H\nstruct gl2fn { unsigned short br; unsigned char special, ret; const char *w; const char *b; const char *name; };\n#define GL2_OPS %d\nstatic const struct gl2fn gl2_tab[GL2_OPS] = {' % (max(rows) + 1))
for i in range(max(rows) + 1):
    if i in rows:
        r = rows[i]
        print('    [%d] = { %d, %d, \'%s\', "%s", "%s", "%s" },' % (i, r[1], r[2], r[4], r[3], (r[5] if len(r) > 5 and r[5] else ''), r[0]))
print('};')
for nm in ('glShaderSource', 'glVertexAttribPointer', 'glDrawArrays', 'glDrawElements', 'glFinish', 'glBindBuffer', 'glGenBuffers', 'glBufferData'):
    print('#define BR_%s %d' % (nm, idx[nm]))
print('#endif')
print('// supported: %d of %d; problems: %d' % (len(rows), len(E), len(report)), file=sys.stderr)
for x in report: print('//', x, file=sys.stderr)
