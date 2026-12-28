#!/usr/bin/env python3
"""Changes a container from inside __eq__/__lt__/__hash__/__repr__ while an operation walks it.

Run with a sanitizer build: python3 tools/fuzz_mutation.py bin/cpy2-asan
Any exception is fine; a sanitizer report or a crash is not."""
import subprocess
import sys
import tempfile

PRELUDE = '''
class E:
    armed = False
    def __init__(self, v=0): self.v = v
    def _hit(self):
        if E.armed:
            E.armed = False
            mutate()
    def __eq__(self, o): self._hit(); return self is o
    def __lt__(self, o): self._hit(); return self.v < getattr(o, 'v', 0)
    __gt__ = __le__ = __ge__ = __lt__
    def __hash__(self): self._hit(); return 1
    def __repr__(self): self._hit(); return 'E'
    def __add__(self, o): self._hit(); return self
    __radd__ = __add__
    def __bool__(self): self._hit(); return False
    def __index__(self): self._hit(); return 0
'''

LIST = ['repr(c)', 'str(c)', 'c == d', 'c != d', 'c < d', 'd >= c', 'c.index(E())', 'c.count(E())', 'c.remove(E())',
        'E() in c', 'c.sort()', 'c.sort(key=lambda x: (x._hit(), x.v)[1])', 'sorted(c)', 'max(c)', 'min(c)',
        'sum(c, E())', 'any(c)', 'all(c)', 'list(map(repr, c))', 'set(c)', 'dict.fromkeys(c)', 'tuple(c).index(E())',
        'c + c == d', 'list(filter(None, c))', 'c.extend(c)', 'list(reversed(c)) == d', 'c[::2] == d', 'c * 2 == d',
        '"".join(map(repr, c))', '[x == 1 for x in c]', 'bytes(c)', '"%s" % (c,)', 'f"{c!r}"', 'ascii(c)']
DICT = ['repr(c)', 'c == d', 'E() in c', 'c.get(E())', 'c.pop(E(), 0)', 'c[E()] = 1', 'c.setdefault(E(), 1)',
        'repr(c.keys())', 'repr(c.values())', 'repr(c.items())', 'c.items() == d.items()', 'c.keys() & d.keys()',
        'c.values() and E() in c.values()', 'dict(c) == d', 'c.copy() == d', 'c | d', 'c.update(d)', 'sorted(c)']
SET = ['repr(c)', 'c == d', 'E() in c', 'c.add(E())', 'c.discard(E())', 'c & d', 'c | d', 'c - d', 'c ^ d',
       'c <= d', 'c.issubset(d)', 'c.isdisjoint(d)', 'c.update(d)', 'c.intersection_update(d)',
       'c.difference_update(d)', 'c.symmetric_difference_update(d)', 'sorted(c)', 'frozenset(c)']
SETUP = {
    'list': ('c = [E(i) for i in range(20)]; d = list(c); d[-1] = E()', LIST,
             ['c.clear()', 'c.clear(); c.extend([E() for i in range(2000)])', 'del c[1:]', 'd.clear()']),
    'dict': ('c = {E(i): E(i) for i in range(12)}; d = {k: E() for k in c}', DICT,
             ['c.clear()', 'for i in range(500): c[i] = i', 'd.clear()', 'for k in list(c): del c[k]']),
    'set': ('c = {E(i) for i in range(12)}; d = set(c)', SET,
            ['c.clear()', 'for i in range(500): c.add(i)', 'd.clear()']),
}


HOOKS = '''
def mutate():
    global n
    %s
class D:
    def __del__(s): mutate()
class I:
    def __init__(s, v): s.v = v
    def __index__(s):
        mutate()
        return s.v
def gen():
    yield 1
    mutate()
    yield 2
'''
HOOKED = {
    'list': ('[D() for i in range(10)]', ['c.clear()', 'c.pop(0)', 'c.pop()', 'del c[0]', 'del c[2:5]', 'del c[::2]',
             'c[0:5] = []', 'c[::2] = [0] * 5', 'c[0] = 1', 'c.remove(c[0])', 'c *= 0', 'c = None']),
    'ints': ('list(range(50))', ['c[:I(5)] = [1, 2]', 'c[I(1):40]', 'c[I(1):I(40):2]', 'del c[:I(30)]',
             'del c[I(3)]', 'c[I(3)] = 4', 'c[I(3)]', 'c.insert(I(3), 1)', 'c.pop(I(3))', 'c.index(3, I(1))',
             'c * I(3)', 'c *= I(3)', 'c[1:3] = gen()', 'c.extend(gen())', 'c += gen()', 'list(c) + [I(1)]']),
    'bytes': ('bytearray(range(50))', ['c[1:3] = gen()', 'c[:I(5)] = b"ab"', 'c[I(1):40]', 'del c[:I(30)]',
              'c[I(3)] = 4', 'c.extend(gen())', 'c += bytes(gen())', 'c.insert(I(3), 1)', 'c.pop(I(3))',
              'c * I(3)', 'c *= I(3)']),
    'deque': ('__import__("collections").deque(D() for i in range(10))', ['c.clear()', 'c.pop()', 'c.popleft()',
              'del c[0]', 'c.remove(c[0])', 'c[0] = 1']),
    'dictd': ('{i: D() for i in range(10)}', ['c.clear()', 'del c[0]', 'c.pop(0)', 'c[0] = 1', 'c.popitem()',
              'c.update({0: 1})', 'c = None']),
    'setd': ('{D() for i in range(10)}', ['c.clear()', 'c.pop()', 'c = None']),
}


def hooked_cases():
    for kind, (make, ops) in HOOKED.items():
        for op in ops:
            for mutation in ['c.clear()', 'ADD', 'SHRINK', 'GROW']:
                if mutation != 'c.clear()':
                    m = {'ADD': {'dictd': 'c[99] = D()', 'setd': 'c.add(99)', 'bytes': 'c.append(1)'},
                         'SHRINK': {'dictd': 'c.pop(1, 0)', 'setd': 'c.discard(1)', 'bytes': 'del c[1:]', 'deque': 'c.pop()'},
                         'GROW': {'dictd': 'c.update({k: 0 for k in range(500)})', 'setd': 'c.update(range(500))',
                                  'bytes': 'c.extend(bytes(5000))'}}[mutation].get(kind)
                    m = m or {'ADD': 'c.append(9)', 'SHRINK': 'del c[1:]' if kind != 'deque' else 'c.pop()',
                              'GROW': 'c.extend(range(2000))'}[mutation]
                else:
                    m = mutation
                body = 'global n\n    if n: return\n    n = 1\n    if c is not None: ' + m
                code = 'n = 1\n' + HOOKS.replace('    global n\n    %s', '    ' + body)
                code += 'c = %s\nn = 0\ntry:\n    %s\nexcept Exception:\n    pass\n' % (make, op)
                yield kind, op, m, code


def main():
    binary = sys.argv[1]
    bad = []
    total = 0
    for kind, op, mutation, code in hooked_cases():
        with tempfile.NamedTemporaryFile('w', suffix='.cpi') as f:
            f.write(code)
            f.flush()
            try:
                r = subprocess.run([binary, f.name], capture_output=True, timeout=20)
            except subprocess.TimeoutExpired:
                bad.append((kind, op, mutation, 'timeout'))
                continue
        total += 1
        err = r.stderr.decode(errors='replace')
        if r.returncode != 0 or 'Sanitizer' in err or 'runtime error' in err:
            lines = [x for x in err.splitlines() if 'ERROR' in x or ' in ' in x or 'rror' in x]
            bad.append((kind, op, mutation, '%d %s' % (r.returncode, ' | '.join(x.strip()[-60:] for x in lines[:3]))))
    for kind, (setup, ops, mutations) in SETUP.items():
        for op in ops:
            for mutation in mutations:
                code = '%s\ndef mutate():\n    global c, d\n    %s\n%s\nE.armed = True\ntry:\n    %s\nexcept Exception:\n    pass\n' % (
                    PRELUDE, mutation, setup, op)
                with tempfile.NamedTemporaryFile('w', suffix='.cpi') as f:
                    f.write(code)
                    f.flush()
                    try:
                        r = subprocess.run([binary, f.name], capture_output=True, timeout=20)
                    except subprocess.TimeoutExpired:
                        bad.append((kind, op, mutation, 'timeout'))
                        continue
                total += 1
                if r.returncode != 0 or b'Sanitizer' in r.stderr:
                    lines = [x for x in r.stderr.decode(errors='replace').splitlines() if 'ERROR' in x or ' in ' in x]
                    bad.append((kind, op, mutation, '%d %s' % (r.returncode, ' | '.join(x.strip()[-70:] for x in lines[:4]))))
    for item in bad:
        print('%s: %s  [%s]  -> %s' % item)
    print('%d cases, %d failures' % (total, len(bad)))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
