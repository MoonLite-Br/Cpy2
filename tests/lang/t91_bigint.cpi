# arbitrary-precision integers: results are identical to CPython (no int64 overflow any more)
import math
def fact(n):
    r = 1
    for i in range(2, n + 1): r *= i
    return r
print(fact(25), fact(60) % (10 ** 9 + 7), len(str(fact(500))))
print(2 ** 100, -(2 ** 100), 2 ** 64 - 1, 9223372036854775807 + 1, -9223372036854775807 - 2)
big = 123456789012345678901234567890
print(big // 987654321, big % 987654321, -big // 987654321, -big % 987654321, divmod(10 ** 30, 7 ** 20))
print(big * big, big ** 3, (big * big) // big == big, big - big, (big + 1) - big)
print(1 << 100, (1 << 100) >> 99, (1 << 100) | 5, (1 << 100) & ((1 << 101) - 1), -(1 << 70) ^ 12345, ~(1 << 70), -(1 << 70) >> 3)
print(float(2 ** 80), 2 ** 80 == float(2 ** 80), 2 ** 80 > 1e20, 2 ** 1100 > 1e300, int(1e25), int(-1e30))
print((10 ** 40) / (10 ** 38), 10 ** 400 / 10 ** 399, 1 / 3 == 10 ** 50 / (3 * 10 ** 50), 7 / (2 ** 90))
print(hex(2 ** 70), bin(2 ** 65), oct(-(2 ** 66)), hex(-255), f"{2 ** 70:,}", f"{2 ** 70:x}", "%d|%x|%12d|" % (2 ** 70, -(2 ** 70), -(2 ** 70)))
print(pow(3, 1000, 10 ** 20 + 7), pow(2 ** 70, 3, 1000003), pow(7, 10 ** 20, 1000000007))
print(abs(-(2 ** 70)), sorted([2 ** 70, 5, -2 ** 71, 3, 2 ** 65]), max(2 ** 70, 2 ** 71), min(2 ** 70, 5), sum([2 ** 63] * 3))
d = {2 ** 70: "a"}
print(d[2 ** 70], 2 ** 70 in d, d[float(2 ** 70)], len({2 ** 70, 2 ** 70, float(2 ** 70)}))
print(int("123456789012345678901234567890") + 1, int("-" + "9" * 30), int("ff" * 20, 16), 0xFFFFFFFFFFFFFFFFFFFF, 0b1 << 70)
print(math.gcd(2 ** 70, 6 ** 40), math.gcd(-12, 18), math.lcm(2 ** 65, 3), math.comb(100, 50), math.perm(30, 10))
print(math.isqrt(10 ** 40), math.isqrt(10 ** 40 + 1), math.isqrt(9223372036854775807), math.isqrt(2 ** 200 - 1))
print(math.floor(1e20), math.ceil(-1e20), math.trunc(1.5e30), math.factorial(25))
a = 2 ** 70
a += 1; a *= 2; a -= 3; a //= 5; a **= 2; a %= 10 ** 20; a <<= 3; a >>= 1; a |= 1; a &= 2 ** 75 - 1; a ^= 5
print(a)
def fib(n):
    a, b = 0, 1
    for _ in range(n): a, b = b, a + b
    return a
print(fib(300), fib(1000) % 10 ** 12)
for f in (lambda: [1, 2][2 ** 70], lambda: "ab" * (2 ** 70), lambda: chr(2 ** 70), lambda: 1 << -1, lambda: 5 // 0, lambda: (2 ** 70) % 0):
    try: f()
    except Exception as e: print(type(e).__name__)
