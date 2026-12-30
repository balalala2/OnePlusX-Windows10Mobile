#!/usr/bin/env python3
"""minasl.py - tiny ASL->AML compiler for the subset used by the Mi4 PEP0 config.

Supports: Scope, Device, Name, Method, Return, Store, If/Else, LEqual, LNot,
ShiftRight, And, Or, Index, Notify, Concatenate, Package, Buffer, strings,
integers (Zero/One/Ones/hex/dec), Arg0-6, Local0-7, NameStrings.

usage: minasl.py in.asl out.bin   -> writes raw AML TermList (no table header)
"""
import re, struct, sys

TOK = re.compile(r'\s*(?:(//[^\n]*)|(/\*.*?\*/)|("(?:\\.|[^"\\])*")|(0x[0-9A-Fa-f]+)|(\d+)|'
                 r'([\\^]*[A-Za-z_][A-Za-z0-9_]*(?:\.[A-Za-z_][A-Za-z0-9_]*)*)|([(){},]))', re.S)


def tokenize(s):
    out, i = [], 0
    s = s.rstrip()
    while i < len(s):
        m = TOK.match(s, i)
        if not m:
            raise SyntaxError('bad char at %d: %r' % (i, s[i:i + 30]))
        i = m.end()
        if m.group(1) or m.group(2):
            continue
        if m.group(3):
            raw = m.group(3)[1:-1]
            out.append(('str', re.sub(r'\\(.)', r'\1', raw)))
        elif m.group(4):
            out.append(('int', int(m.group(4), 16)))
        elif m.group(5):
            out.append(('int', int(m.group(5))))
        elif m.group(6):
            out.append(('id', m.group(6)))
        else:
            out.append(('p', m.group(7)))
    return out


def pkglen(body_len):
    for n in range(1, 5):
        total = body_len + n
        if n == 1 and total < 0x40:
            return bytes([total])
        if n > 1 and total < (1 << (4 + 8 * (n - 1))):
            b = [((n - 1) << 6) | (total & 0xF)]
            t = total >> 4
            for _ in range(n - 1):
                b.append(t & 0xFF); t >>= 8
            return bytes(b)
    raise ValueError('too long')


def seg(s):
    s = s.upper()
    assert 1 <= len(s) <= 4 and re.match(r'^[A-Z_][A-Z0-9_]*$', s), s
    return s.ljust(4, '_').encode()


def namestring(n):
    pre = b''
    while n and n[0] in '\\^':
        pre += n[0].encode(); n = n[1:]
    segs = [x for x in n.split('.') if x] if n else []
    if not segs:
        return pre + b'\x00'
    if len(segs) == 1:
        return pre + seg(segs[0])
    if len(segs) == 2:
        return pre + b'\x2e' + seg(segs[0]) + seg(segs[1])
    return pre + b'\x2f' + bytes([len(segs)]) + b''.join(seg(x) for x in segs)


def integer(v):
    if v == 0: return b'\x00'
    if v == 1: return b'\x01'
    if v == 0xFFFFFFFFFFFFFFFF: return b'\xff'
    if v <= 0xFF: return b'\x0a' + bytes([v])
    if v <= 0xFFFF: return b'\x0b' + struct.pack('<H', v)
    if v <= 0xFFFFFFFF: return b'\x0c' + struct.pack('<I', v)
    return b'\x0e' + struct.pack('<Q', v)


BIN2 = {'LEqual': b'\x93', 'LGreater': b'\x94', 'LLess': b'\x95', 'LAnd': b'\x90', 'LOr': b'\x91'}
BIN3 = {'ShiftRight': b'\x7a', 'ShiftLeft': b'\x79', 'And': b'\x7b', 'Or': b'\x7d',
        'Add': b'\x72', 'Subtract': b'\x74', 'Index': b'\x88', 'Concatenate': b'\x73'}
CONST = {'Zero': 0, 'One': 1, 'Ones': 0xFFFFFFFFFFFFFFFF}


class P:
    def __init__(self, toks):
        self.t, self.i = toks, 0

    def peek(self, k=0):
        return self.t[self.i + k] if self.i + k < len(self.t) else (None, None)

    def take(self, kind=None, val=None):
        tk = self.t[self.i]
        if (kind and tk[0] != kind) or (val is not None and tk[1] != val):
            raise SyntaxError('expected %s %s got %s at tok %d (%s)' % (
                kind, val, tk, self.i, self.t[max(0, self.i - 6):self.i + 3]))
        self.i += 1
        return tk[1]

    def acc(self, v):
        if self.peek()[1] == v:
            self.i += 1; return True
        return False

    # ---- term list ----
    def termlist(self):
        out = b''
        self.take('p', '{')
        while not self.acc('}'):
            out += self.term()
        return out

    def term(self):
        k, v = self.peek()
        if k != 'id':
            raise SyntaxError('term expected, got %s at %d' % ((k, v), self.i))
        if v == 'Scope':
            self.i += 1; self.take('p', '('); n = self.take('id'); self.take('p', ')')
            body = namestring(n) + self.termlist()
            return b'\x10' + pkglen(len(body)) + body
        if v == 'Device':
            self.i += 1; self.take('p', '('); n = self.take('id'); self.take('p', ')')
            body = namestring(n) + self.termlist()
            return b'\x5b\x82' + pkglen(len(body)) + body
        if v == 'Name':
            self.i += 1; self.take('p', '('); n = self.take('id'); self.take('p', ',')
            d = self.dataobj(); self.take('p', ')')
            return b'\x08' + namestring(n) + d
        if v == 'Method':
            self.i += 1; self.take('p', '('); n = self.take('id'); self.take('p', ',')
            argc = self.take('int'); ser = 0
            if self.acc(','):
                ser = 1 if self.take('id') == 'Serialized' else 0
            self.take('p', ')')
            body = namestring(n) + bytes([argc | (ser << 3)]) + self.termlist()
            return b'\x14' + pkglen(len(body)) + body
        if v == 'If':
            self.i += 1; self.take('p', '('); pr = self.expr(); self.take('p', ')')
            body = pr + self.termlist()
            out = b'\xa0' + pkglen(len(body)) + body
            if self.peek()[1] == 'Else':
                self.i += 1
                if self.peek()[1] == 'If':          # Else If chain without braces
                    eb = self.term()
                else:
                    eb = self.termlist()
                out += b'\xa1' + pkglen(len(eb)) + eb
            return out
        if v == 'Return':
            self.i += 1; self.take('p', '(')
            r = b'\x00' if self.peek()[1] == ')' else self.expr()
            self.take('p', ')')
            return b'\xa4' + r
        if v == 'Store':
            self.i += 1; self.take('p', '('); a = self.expr(); self.take('p', ',')
            b = self.supername(); self.take('p', ')')
            return b'\x70' + a + b
        if v == 'Notify':
            self.i += 1; self.take('p', '('); a = self.supername(); self.take('p', ',')
            b = self.expr(); self.take('p', ')')
            return b'\x86' + a + b
        return self.expr()

    def supername(self):
        k, v = self.peek()
        if k == 'id' and v in BIN3:
            return self.expr()
        return self.simple(self.take('id'))

    def simple(self, v):
        m = re.match(r'^Arg([0-6])$', v)
        if m: return bytes([0x68 + int(m.group(1))])
        m = re.match(r'^Local([0-7])$', v)
        if m: return bytes([0x60 + int(m.group(1))])
        return namestring(v)

    def target(self):
        if self.acc(','):
            if self.peek()[1] == ')':
                return b'\x00'
            return self.supername()
        return b'\x00'

    def expr(self):
        k, v = self.peek()
        if k == 'int':
            self.i += 1; return integer(v)
        if k == 'str':
            self.i += 1; return b'\x0d' + v.encode() + b'\x00'
        if k == 'id':
            if v in CONST:
                self.i += 1; return integer(CONST[v])
            if v in ('Package', 'Buffer'):
                return self.dataobj()
            if v in BIN2:
                self.i += 1; self.take('p', '('); a = self.expr(); self.take('p', ',')
                b = self.expr(); self.take('p', ')')
                return BIN2[v] + a + b
            if v == 'LNot':
                self.i += 1; self.take('p', '('); a = self.expr(); self.take('p', ')')
                return b'\x92' + a
            if v in BIN3:
                self.i += 1; self.take('p', '('); a = self.expr(); self.take('p', ',')
                b = self.expr(); t = self.target(); self.take('p', ')')
                return BIN3[v] + a + b + t
            self.i += 1
            if self.peek()[1] == '(':
                raise SyntaxError('unsupported op %s at %d' % (v, self.i))
            return self.simple(v)
        raise SyntaxError('expr expected, got %s at %d' % ((k, v), self.i))

    def count(self):
        k, v = self.peek()
        if k == 'id' and v in CONST:
            self.i += 1; return CONST[v]
        return self.take('int')

    def dataobj(self):
        k, v = self.peek()
        if v == 'Package':
            self.i += 1; self.take('p', '('); n = self.count(); self.take('p', ')')
            self.take('p', '{'); els = []
            while not self.acc('}'):
                k2, v2 = self.peek()
                if k2 == 'id' and v2 not in CONST and v2 not in ('Package', 'Buffer'):
                    self.i += 1; els.append(namestring(v2))
                else:
                    els.append(self.expr())
                self.acc(',')
            if len(els) > n:
                raise SyntaxError('package has %d > %d' % (len(els), n))
            if n > 255:
                body = integer(n) + b''.join(els)
                return b'\x13' + pkglen(len(body)) + body
            body = bytes([n]) + b''.join(els)
            return b'\x12' + pkglen(len(body)) + body
        if v == 'Buffer':
            self.i += 1; self.take('p', '('); n = self.count(); self.take('p', ')')
            self.take('p', '{'); bs = []
            while not self.acc('}'):
                bs.append(self.take('int')); self.acc(',')
            bs += [0] * (n - len(bs))
            body = integer(n) + bytes(bs)
            return b'\x11' + pkglen(len(body)) + body
        return self.expr()


def compile_text(s):
    p = P(tokenize(s))
    out = b''
    while p.i < len(p.t):
        out += p.term()
    return out


if __name__ == '__main__':
    src = open(sys.argv[1]).read()
    aml = compile_text(src)
    open(sys.argv[2], 'wb').write(aml)
    print('AML', len(aml), 'bytes')
