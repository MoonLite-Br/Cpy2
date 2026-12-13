import gc
class Node:
    def __init__(self, name):
        self.name = name
        self.peer = None
        self.kids = []

def make_cycles(n):
    for i in range(n):
        a = Node('a'); b = Node('b')
        a.peer = b; b.peer = a
        a.kids.append(a)

gc.collect()
gc.disable()
make_cycles(5000)
found = gc.collect()
print('collected cycles:', found >= 10000)

lst = []
lst.append(lst)
d = {'self': None}
d['self'] = d
del lst, d
print('self refs:', gc.collect() >= 2)

def closure_cycle():
    def f(n):
        return 0 if n == 0 else f(n - 1)
    return f(2)
for i in range(1000):
    closure_cycle()
print('closure cycles:', gc.collect() >= 1000)

gc.enable()
keep = Node('keep')
keep.peer = keep
gc.collect()
print('live survives:', keep.peer is keep, keep.name)

gc.disable()
print(gc.isenabled())
gc.enable()
print(gc.isenabled())
print(gc.get_stats()[0]['collections'] >= 4)
# automatic collection keeps long loops bounded
for i in range(200):
    make_cycles(1000)
print('auto ok')
