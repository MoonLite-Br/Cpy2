# running out of memory is a catchable MemoryError, not a process abort
try:
    a = [0] * (10 ** 10)
    print("no error")
except MemoryError:
    print("list: MemoryError")
try:
    s = "x" * (1 << 62)
    print("no error")
except (MemoryError, OverflowError):
    print("str: error caught")
x = [1, 2, 3]
print(sum(x), len(x))
