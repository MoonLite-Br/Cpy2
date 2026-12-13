# sorting (stable, typed fast paths), exact float sum, tuple unpacking / swaps, enumerate/zip
print(sum([0.1] * 10), sum([0.1, 0.2, 0.3]), sum([1e100, 1.0, -1e100]), sum([1, 2.5, 3]), sum([True, 2]), sum([[1], [2]], []), sum([]), sum([0.5], 1))
data = [(i * 7919) % 1009 for i in range(3000)]
print(sorted(data)[:8], sorted(data, reverse=True)[:8], sorted(data)[-3:])
print(sorted([3, 1.5, True, 2, 0.5]), sorted([0.0, -0.0, 1.5, -1.5, 1e300, -1e300]), sorted(["b", "é", "a", "", "ab"]))
print(sorted([(2, "x"), (1, "z"), (2, "a")]), sorted(range(10), key=lambda x: x % 3), sorted(range(10), key=lambda x: x % 3, reverse=True))
words = ["bb", "a", "ccc", "dd", "e", "fff"]
print(sorted(words, key=len), sorted(words, key=len, reverse=True), sorted(words, key=lambda w: -len(w)))
l = [5, 2, 9, 1]; l.sort(); print(l); l.sort(reverse=True); print(l)
try: sorted([1, "a"])
except TypeError as e: print("TypeError")
try: sorted([3, 1, 2], key=lambda x: 1 // (x - 2))
except ZeroDivisionError: print("ZeroDivisionError")
print(sorted([1, 2, 3]))
def f():
    a, b = 1, 2
    a, b = b, a
    x, y, z = [10, 20, 30]
    p, q = "ab"
    m, n = (i * 2 for i in range(2))
    a, b = a + b, a * b
    print(a, b, x, y, z, p, q, m, n)
    for u, v in [(1, 2), (3, 4)]:
        u, v = v, u
        print(u, v)
    try: r, s = [1]
    except ValueError as e: print(e)
    try: r, s = [1, 2, 3]
    except ValueError as e: print(e)
    for i, x in enumerate("xyz"): print(i, x)
    for a, b in zip([1, 2, 3], "pqr"): print(a, b)
    e = []
    for i, x in enumerate("ab"): e.append((i, x))
    for t in enumerate("ab"): e.append(t)
    print(e, list(zip([1, 2], [3, 4])), [t for t in zip("ab", "cd")])
    for i, (a, b) in enumerate([(1, 2), (3, 4)]): print(i, a, b)
f()
print([0] * 3, [[1]] * 2, [None] * 0, ("a", "b") * 2, "Hello é".upper(), "ABC".lower(), "aBc".swapcase(), {1, 2, 3} & {2, 3, 4}, sorted({1, 2} | {2, 3}))
print(2.0 ** -97, 6.310887241768095e-30, 0.1 + 0.2, 1e22, 5e-324, 1.7976931348623157e308, 123456.789)
