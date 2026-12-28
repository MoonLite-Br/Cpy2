#!/usr/bin/env python3
"""Evaluates random expressions under Cpy2 and CPython and reports where they differ.

python3 tools/fuzz_diff.py bin/cpy2 [seed]      (same seed, same expressions)"""
import random
import subprocess
import sys
import tempfile

R = random.Random()


def pick(*a):
    return R.choice(a)


def integer():
    return pick(lambda: R.randint(-20, 20), lambda: R.randint(-10 ** 6, 10 ** 6), lambda: R.choice([0, 1, -1]) * 2 ** R.randint(0, 80) + R.randint(-2, 2))()


def real():
    return pick(lambda: R.uniform(-1000, 1000), lambda: float(R.randint(-50, 50)), lambda: R.uniform(-1, 1) * 10.0 ** R.randint(-30, 30),
                lambda: pick(0.0, -0.0, 0.5, 2.5, -1.5, 1e16, 1e-7))()


def number():
    return repr(integer()) if R.random() < 0.6 else repr(real())


def text():
    return repr(''.join(R.choice('aAbB cz019_-.,\t\néÉßµ中') for _ in range(R.randint(0, 9))))


def small_int():
    return str(R.randint(-12, 12))


def arithmetic():
    op = pick('+', '-', '*', '/', '//', '%', '**', '<', '==', '>=', '&', '|', '^', '<<', '>>')
    a, b = number(), number()
    if op == '**':
        b = small_int()
    if op in ('<<', '>>'):
        a, b = repr(integer()), str(R.randint(0, 70))
    return '(%s) %s (%s)' % (a, op, b)


def format_spec():
    fill = pick('', '<', '>', '^', '=', '*<', '0=')
    spec = fill + pick('', '+', '-', ' ') + pick('', '#') + pick('', '0') + pick('', str(R.randint(0, 14))) + pick('', ',', '_')
    spec += pick('', '.%d' % R.randint(0, 8))
    spec += pick('', 'd', 'x', 'X', 'o', 'b', 'e', 'f', 'g', 'G', '%', 'n', 's', 'c')
    return 'format(%s, %r)' % (pick(number(), text()), spec)


def percent():
    spec = '%' + pick('', '-', '+', ' ', '#', '0') + pick('', str(R.randint(0, 10))) + pick('', '.%d' % R.randint(0, 6)) + pick(*'diouxXeEfFgGsrc')
    return '%r %% (%s,)' % (spec, pick(number(), text()))


def string_method():
    s = text()
    name = pick('upper', 'lower', 'title', 'swapcase', 'capitalize', 'split', 'rsplit', 'strip', 'lstrip', 'splitlines', 'center', 'zfill',
                'find', 'rfind', 'count', 'replace', 'partition', 'rpartition', 'startswith', 'isidentifier', 'istitle', 'expandtabs', 'join')
    args = {'center': '%d' % R.randint(0, 15), 'zfill': '%d' % R.randint(0, 15), 'expandtabs': '%d' % R.randint(0, 8)}.get(name)
    if args is None:
        if name in ('find', 'rfind', 'count', 'startswith'):
            args = ', '.join([text()] + [small_int() for _ in range(R.randint(0, 2))])
        elif name == 'replace':
            args = '%s, %s, %s' % (text(), text(), small_int())
        elif name in ('partition', 'rpartition'):
            args = repr(pick(' ', 'a', ',', 'ab'))
        elif name in ('split', 'rsplit'):
            args = pick('', 'None, %s' % small_int(), '%r, %s' % (pick(' ', 'a', 'é'), small_int()))
        elif name in ('strip', 'lstrip'):
            args = pick('', text())
        elif name == 'join':
            args = '[%s]' % ', '.join(text() for _ in range(R.randint(0, 3)))
        else:
            args = ''
    return '%s.%s(%s)' % (s, name, args)


def slicing():
    seq = pick(text(), repr(list(range(R.randint(0, 8)))), 'range(%s, %s, %s)' % (small_int(), small_int(), pick('1', '2', '-1', '-3')),
               'b"abcdefg"')
    bound = lambda: pick('', small_int(), 'None')
    return '%s[%s:%s:%s]' % (seq, bound(), bound(), pick('', '1', '2', '-1', '-3', 'None'))


def builtin():
    items = '[%s]' % ', '.join(number() for _ in range(R.randint(1, 5)))
    return pick('sorted(%s)' % items, 'sum(%s)' % items, 'min(%s)' % items, 'round(%s, %s)' % (number(), small_int()),
                'round(%s)' % number(), 'divmod(%s, %s)' % (number(), number()), 'int(%s)' % number(), 'float(%r)' % number(),
                'str(%s)' % number(), 'repr(%s)' % text(), 'hex(%d)' % integer(), 'bin(%d)' % integer(), 'abs(%s)' % number(),
                'pow(%d, %d, %d)' % (integer(), R.randint(-3, 50), integer()), 'int(%r, %d)' % (str(integer()), pick(0, 8, 10, 16, 36)),
                'isqrt(%d)' % integer(), 'gcd(%d, %d)' % (integer(), integer()), '(%s).as_integer_ratio()' % repr(real()),
                '(%d).bit_length()' % integer(), 'hash(%s)' % pick(number(), '-1'))  # hashes of tuples are Cpy2's own


def regex():
    atom = lambda: pick('a', 'b', '.', '\\d', '\\w', '\\s', '[ab]', '[^a ]', 'é', '(a|b)', '(?:ab)', '(c)')
    pat = ''.join(atom() + pick('', '', '*', '+', '?', '{2}', '*?', '{1,3}') for _ in range(R.randint(1, 4)))
    return pick('re.findall(%r, %s)', 're.split(%r, %s)', 're.sub(%r, "<>", %s)') % (pat, text())


KINDS = [arithmetic, format_spec, percent, string_method, slicing, builtin, regex]

PRELUDE = '''import re
from math import isqrt, gcd
def show(i, f):
    try:
        print(i, ascii(f()))
    except Exception as e:
        print(i, "!", type(e).__name__)
'''


def evaluate(binary, expressions):
    with tempfile.NamedTemporaryFile('w', suffix='.cpi', encoding='utf-8') as f:
        f.write(PRELUDE + ''.join('show(%d, lambda: %s)\n' % (i, e) for i, e in enumerate(expressions)))
        f.flush()
        try:
            r = subprocess.run([binary, f.name], capture_output=True, text=True, timeout=120)
        except subprocess.TimeoutExpired:
            return None, 'timeout'
    return r, dict(line.split(' ', 1) for line in r.stdout.splitlines())


def main():
    binary = sys.argv[1]
    R.seed(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
    found = []
    total = 0
    for _ in range(20):
        expressions = [R.choice(KINDS)() for _ in range(500)]
        _, want = evaluate(sys.executable, expressions)
        r, got = evaluate(binary, expressions)
        total += len(expressions)
        if r is None or r.returncode != 0:
            i = 0 if r is None else len(got)
            found.append('CRASH or hang at: %s\n%s' % (expressions[i], '' if r is None else r.stderr[-300:]))
            continue
        for i, e in enumerate(expressions):
            if want.get(str(i)) != got.get(str(i)):
                found.append('%s\n    cpython %s\n    cpy2    %s' % (e, str(want.get(str(i)))[:120], str(got.get(str(i)))[:120]))
    print('\n'.join(found[:200]))
    print('%d expressions, %d differences' % (total, len(found)))
    sys.exit(1 if found else 0)


if __name__ == '__main__':
    main()
