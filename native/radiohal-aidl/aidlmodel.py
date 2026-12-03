#!/usr/bin/env python3
"""Minimal parser for the frozen AIDL files of android.hardware.radio.* (version 5).

Only the subset of AIDL that appears in those files is supported: package, parcelable, union, enum (with @Backing),
interface, nested declarations, consts and field defaults. It is not a general AIDL compiler.
"""
import os, re, sys

TOK = re.compile(r'''\s*(?:
    (?P<num>0[xX][0-9a-fA-F]+[lL]?|\d+\.\d*(?:[eE][-+]?\d+)?[fF]?|\d+[lL]?)|
    (?P<id>[A-Za-z_][A-Za-z_0-9]*(?:\.[A-Za-z_][A-Za-z_0-9]*)*)|
    (?P<str>"(?:[^"\\]|\\.)*")|
    (?P<p><<|>>|[{}\[\]()<>;,=@:+\-*|&^~!/])
)''', re.X)


def tokenize(text):
    text = re.sub(r'/\*.*?\*/', ' ', text, flags=re.S)
    text = re.sub(r'//[^\n]*', ' ', text)
    pos, out = 0, []
    while True:
        m = TOK.match(text, pos)
        if not m:
            if text[pos:].strip():
                raise SyntaxError('bad token near %r' % text[pos:pos + 40])
            break
        pos = m.end()
        for k in ('num', 'id', 'str', 'p'):
            if m.group(k) is not None:
                out.append((k, m.group(k)))
    return out


class Ty:
    """a type reference as written in the AIDL"""
    def __init__(self, name, array=False, nullable=False, generic=None):
        self.name, self.array, self.nullable, self.generic = name, array, nullable, generic
        self.resolved = None  # filled in by Model.resolve
    def __repr__(self):
        return self.name + ('[]' if self.array else '')


class Decl:
    def __init__(self, kind, qname, pkg):
        self.kind, self.qname, self.pkg = kind, qname, pkg
        self.fields = []     # (Ty, name, expr_tokens or None)
        self.consts = {}     # name -> (Ty, expr_tokens)
        self.members = []    # enum: (name, expr_tokens or None)
        self.methods = []    # interface: dict(name, oneway, args=[(dir, Ty, name)], ret)
        self.backing = 'int'
        self.nested = []
        self.outer = None
        self.annot = {}
    def __repr__(self):
        return '<%s %s>' % (self.kind, self.qname)


class Parser:
    def __init__(self, toks, model):
        self.t, self.i, self.m = toks, 0, model
        self.pkg = ''

    def peek(self, k=0):
        return self.t[self.i + k] if self.i + k < len(self.t) else (None, None)
    def next(self):
        v = self.t[self.i]; self.i += 1; return v
    def accept(self, v):
        if self.peek()[1] == v:
            self.i += 1; return True
        return False
    def expect(self, v):
        k, x = self.next()
        if x != v:
            raise SyntaxError('expected %r got %r at token %d' % (v, x, self.i))

    def annotations(self):
        an = {}
        while self.peek()[1] == '@':
            self.next(); name = self.next()[1]; args = None
            if self.peek()[1] == '(':
                depth = 0; buf = []
                while True:
                    k, x = self.next()
                    if x == '(': depth += 1
                    elif x == ')':
                        depth -= 1
                        if depth == 0: break
                    elif depth >= 1: buf.append(x)
                args = ' '.join(buf)
            an[name] = args
        return an

    def file(self):
        self.expect('package' if self.peek()[1] == 'package' else 'package')
        self.pkg = self.next()[1]; self.expect(';')
        while self.peek()[1] == 'import':
            while self.next()[1] != ';': pass
        while self.i < len(self.t):
            self.decl(None)

    def decl(self, outer):
        an = self.annotations()
        kind = self.next()[1]
        if kind == 'oneway':
            kind = self.next()[1]
        if kind not in ('parcelable', 'union', 'enum', 'interface'):
            raise SyntaxError('unexpected %r' % kind)
        name = self.next()[1]
        q = (outer.qname if outer else self.pkg) + '.' + name
        d = Decl(kind, q, self.pkg); d.outer = outer; d.annot = an
        if kind == 'enum':
            b = an.get('Backing') or ''
            mm = re.search(r'"(\w+)"', b)
            d.backing = mm.group(1) if mm else 'int'
        self.m.types[q] = d
        if outer: outer.nested.append(d)
        self.expect('{')
        while not self.accept('}'):
            if kind == 'enum':
                n = self.next()[1]; ex = None
                if self.accept('='): ex = self.expr_tokens({',', '}'})
                d.members.append((n, ex)); self.accept(',')
            elif kind == 'interface':
                self.method(d)
            else:
                self.member(d)
        self.accept(';')
        return d

    def expr_tokens(self, stops):
        depth = 0; out = []
        while True:
            k, x = self.peek()
            if depth == 0 and x in stops: break
            if x == '(' : depth += 1
            if x == ')': depth -= 1
            out.append(self.next())
        return out

    def type(self):
        an = self.annotations()
        if self.peek()[1] in ('in', 'out', 'inout'):
            pass
        name = self.next()[1]
        gen = None
        if self.accept('<'):
            gen = self.type(); self.expect('>')
        arr = False
        while self.accept('['):
            self.expect(']'); arr = True
        return Ty(name, arr, 'nullable' in an, gen)

    def member(self, d):
        # nested declaration?
        j = self.i
        while self.t[j][1] == '@':
            j += 1
            if self.t[j][0] == 'id': j += 1
            if self.t[j][1] == '(':
                depth = 0
                while True:
                    if self.t[j][1] == '(': depth += 1
                    if self.t[j][1] == ')':
                        depth -= 1
                        if depth == 0: j += 1; break
                    j += 1
        if self.t[j][1] in ('parcelable', 'union', 'enum', 'interface'):
            self.decl(d); return
        if self.accept('const'):
            ty = self.type(); n = self.next()[1]; self.expect('=')
            ex = self.expr_tokens({';'}); self.expect(';')
            d.consts[n] = (ty, ex); return
        ty = self.type(); n = self.next()[1]; ex = None
        if self.accept('='): ex = self.expr_tokens({';'})
        self.expect(';')
        d.fields.append((ty, n, ex))

    def method(self, d):
        self.annotations()
        oneway = self.accept('oneway')
        self.annotations()
        if self.accept('const'):
            ty = self.type(); n = self.next()[1]; self.expect('=')
            ex = self.expr_tokens({';'}); self.expect(';')
            d.consts[n] = (ty, ex); return
        ret = self.type(); name = self.next()[1]; self.expect('(')
        args = []
        while not self.accept(')'):
            self.annotations()
            direction = 'in'
            if self.peek()[1] in ('in', 'out', 'inout'): direction = self.next()[1]
            ty = self.type(); an = self.next()[1]
            args.append((direction, ty, an)); self.accept(',')
        self.expect(';')
        d.methods.append(dict(name=name, oneway=oneway, args=args, ret=ret))


PRIMS = {'void': 0, 'int': 4, 'long': 8, 'boolean': 4, 'byte': 4, 'char': 4, 'float': 4, 'double': 8, 'String': 0}


class Model:
    def __init__(self):
        self.types = {}
        self._cv = {}
        self._toks, self._pos, self._ctx = [], 0, None

    def load(self, root):
        for dp, _, fs in os.walk(root):
            for f in sorted(fs):
                if f.endswith('.aidl'):
                    p = Parser(tokenize(open(os.path.join(dp, f)).read()), self)
                    p.file()
        for d in list(self.types.values()):
            for ty, n, ex in d.fields: self.resolve(ty, d)
            for m in d.methods:
                self.resolve(m['ret'], d)
                for _, ty, _ in m['args']: self.resolve(ty, d)
            for n, (ty, ex) in d.consts.items(): self.resolve(ty, d)

    def lookup(self, name, ctx):
        if name in self.types: return self.types[name]
        c = ctx
        while c is not None:
            for cand in (c.qname + '.' + name, c.pkg + '.' + name):
                if cand in self.types: return self.types[cand]
            c = c.outer
        return None

    def resolve(self, ty, ctx):
        if ty.generic is not None:
            self.resolve(ty.generic, ctx)
            ty.array = True  # List<T> is written like T[]
            ty.resolved = ty.generic.resolved
            ty.name = ty.generic.name
            return
        if ty.name in PRIMS:
            ty.resolved = ty.name; return
        d = self.lookup(ty.name, ctx)
        if d is None: raise KeyError('unresolved type %s in %s' % (ty.name, ctx.qname))
        ty.resolved = d

    # ---- constant expressions ------------------------------------------------------------------------------------
    def evaluate(self, toks, ctx):
        self._toks, self._pos, self._ctx = toks, 0, ctx
        v = self._or()
        return v

    def _p(self):
        return self._toks[self._pos] if self._pos < len(self._toks) else (None, None)
    def _n(self):
        t = self._toks[self._pos]; self._pos += 1; return t
    def _or(self):
        v = self._xor()
        while self._p()[1] == '|': self._n(); v |= self._xor()
        return v
    def _xor(self):
        v = self._and()
        while self._p()[1] == '^': self._n(); v ^= self._and()
        return v
    def _and(self):
        v = self._sh()
        while self._p()[1] == '&': self._n(); v &= self._sh()
        return v
    def _sh(self):
        v = self._add()
        while self._p()[1] in ('<<', '>>'):
            o = self._n()[1]; r = self._add(); v = v << r if o == '<<' else v >> r
        return v
    def _add(self):
        v = self._mul()
        while self._p()[1] in ('+', '-'):
            o = self._n()[1]; r = self._mul(); v = v + r if o == '+' else v - r
        return v
    def _mul(self):
        v = self._un()
        while self._p()[1] in ('*', '/'):
            o = self._n()[1]; r = self._un(); v = v * r if o == '*' else (int(v / r) if isinstance(v, int) and isinstance(r, int) else v / r)
        return v
    def _un(self):
        k, x = self._p()
        if x == '-': self._n(); return -self._un()
        if x == '~': self._n(); return ~self._un()
        if x == '!': self._n(); return int(not self._un())
        if x == '(':
            self._n(); v = self._or(); self._n(); return v
        k, x = self._n()
        if k == 'num':
            if x.lower().startswith('0x'): return int(x.rstrip('lL'), 16)
            if '.' in x or x[-1] in 'fF': return float(x.rstrip('fF'))
            return int(x.rstrip('lL'))
        if k == 'str': return bytes(x[1:-1], 'utf8').decode('unicode_escape')
        if x == 'true': return True
        if x == 'false': return False
        return self.ref(x, self._ctx)

    def ref(self, name, ctx):
        # enum member or constant: Type.MEMBER, or MEMBER within the current declaration chain
        if '.' in name:
            tn, mem = name.rsplit('.', 1)
            d = self.lookup(tn, ctx)
            if d is not None: return self.member_value(d, mem)
        c = ctx
        while c is not None:
            if name in c.consts or any(n == name for n, _ in c.members): return self.member_value(c, name)
            c = c.outer
        raise KeyError('cannot resolve %s in %s' % (name, ctx.qname))

    def member_value(self, d, mem):
        key = (d.qname, mem)
        if key in self._cv: return self._cv[key]
        save = (self._toks, self._pos, self._ctx)
        if d.kind == 'enum':
            nxt = 0; val = None
            for n, ex in d.members:
                if ex is not None: nxt = self.evaluate(ex, d)
                self._cv[(d.qname, n)] = nxt
                if n == mem: val = nxt
                nxt += 1
            if val is None: raise KeyError('%s has no member %s' % (d.qname, mem))
            self._toks, self._pos, self._ctx = save
            return val
        if mem in d.consts:
            ty, ex = d.consts[mem]
            v = self.evaluate(ex, d)
            self._toks, self._pos, self._ctx = save
            self._cv[key] = v
            return v
        raise KeyError('%s has no member %s' % (d.qname, mem))


def load(root):
    m = Model(); m.load(root); return m


if __name__ == '__main__':
    m = load(sys.argv[1])
    kinds = {}
    for d in m.types.values(): kinds[d.kind] = kinds.get(d.kind, 0) + 1
    print(kinds)
    for q, d in sorted(m.types.items()):
        if d.kind == 'interface' and not q.endswith(('Response', 'Indication')):
            print(q, len(d.methods))
