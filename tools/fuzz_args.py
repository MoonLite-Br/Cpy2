#!/usr/bin/env python3
"""Calls every method of the built-in types with odd argument lists and compares with CPython.

python3 tools/fuzz_args.py bin/cpy2
Reports crashes, uncatchable errors and calls Cpy2 accepts although CPython raises TypeError."""
import subprocess
import sys
import tempfile

OBJECTS = {'str': '"ab"', 'bytes': 'b"ab"', 'bytearray': 'bytearray(b"ab")', 'list': '[1, 2]', 'tuple': '(1, 2)',
           'dict': '{1: 2}', 'set': '{1, 2}', 'frozenset': 'frozenset((1,))', 'int': '5', 'float': '1.5',
           'range': 'range(3)'}
ARGS = ['', '1', '"a"', 'None', '1, 2', '"a", "b"', '1, 2, 3', '1, 2, 3, 4', '1.5', '[1]', '-1', 'b"a"', 'x=1']
# methods Cpy2 does not have are not a finding here
SKIP = {'sort', 'format'}


def program(cases):
    lines = []
    for i, (obj, name, args) in enumerate(cases):
        lines.append('try:\n    o = %s\n    f = getattr(o, %r, None)\n    if f is None:\n        print(%d, "missing")\n'
                     '    else:\n        f(%s)\n        print(%d, "ok")\nexcept TypeError:\n    print(%d, "TypeError")\n'
                     'except BaseException as e:\n    print(%d, "other")\n' % (obj, name, i, args, i, i, i))
    return ''.join(lines)


def run(binary, cases):
    with tempfile.NamedTemporaryFile('w', suffix='.cpi') as f:
        f.write(program(cases))
        f.flush()
        r = subprocess.run([binary, f.name], capture_output=True, text=True, timeout=120)
    out = dict(line.split(' ', 1) for line in r.stdout.splitlines() if ' ' in line)
    return r, out


def main():
    binary = sys.argv[1]
    found = []
    total = 0
    for kind, obj in OBJECTS.items():
        names = [n for n in dir(eval(obj)) if not n.startswith('_') and n not in SKIP]
        cases = [(obj, n, a) for n in names for a in ARGS]
        total += len(cases)
        _, want = run(sys.executable, cases)
        r, got = run(binary, cases)
        if r.returncode != 0 or len(got) != len(cases):
            i = len(got)
            found.append('CRASH %s.%s(%s) rc=%d %s' % (kind, cases[i][1], cases[i][2], r.returncode, r.stderr[-200:]))
            continue
        for i, (_, n, a) in enumerate(cases):
            if want.get(str(i)) == 'TypeError' and got[str(i)] == 'ok':
                found.append('ACCEPTS %s.%s(%s)' % (kind, n, a))
    print('\n'.join(found))
    print('%d calls, %d findings' % (total, len(found)))
    sys.exit(1 if found else 0)


if __name__ == '__main__':
    main()
