import re
cases = [
 (r'(a|ab)(c|bcd)(d*)', 'abcd'), (r'^(?:(?:25[0-5]|2[0-4]\d|1?\d?\d)(?:\.(?!$)|$)){4}$', '192.168.1.1'),
 (r'(\w+)\s(?=\w)', 'foo bar baz'), (r'(?<!\d)\d{3}(?!\d)', 'a123 4567 890'), (r'<.*?>', '<a><b>'), (r'<.*>', '<a><b>'),
 (r'(?x) a b  # comment\n c', 'abc'), (r'[a-c-]+', 'a-b-c'), (r'[\]\\]+', ']\\]'), (r'\$\d+\.\d{2}', 'cost $12.50 now'),
 (r'(\d+)(?:px|em)', '12px 3em'), (r'^$', ''), (r'a{2,3}', 'aaaaa'), (r'a{,2}', 'aaa'), (r'x{2}', 'xxx'), (r'a{', 'a{'),
 (r'(a*)*', 'aaa'), (r'(a*)+', 'aaa'), (r'(a|b)*', 'abab'), (r'\Aab\Z', 'ab'), (r'\Bb', 'ab b'), (r'[[:alpha:]]', 'a'),
 (r'(?s).+', 'a\nb'), (r'(?m)^b$', 'a\nb\nc'), (r'\s*$', 'ab  '), (r'ÀÉ', 'àé'), (r'(?i)àé', 'ÀÉ'), (r'\w+', 'héllo wörld'),
 (r'(?i)[a-z]+', 'ABC'), (r'(?i)straße', 'STRASSE'), (r'\d', '٣'), (r'(?P<q>[\'"]).*?(?P=q)', 'say "hi" now'),
 (r'(a)(b)?', 'a'), (r'(?:(a)|b)*', 'ab'), (r'(a)|b', 'b'), (r'(.*)(\d+)', 'abc123'), (r'(.*?)(\d+)', 'abc123'),
 (r'\.', 'a.b'), (r'[.]', 'a.b'), (r'a|', 'b'), (r'(|a)+', 'aa'), (r'é', 'é'), (r'\x41', 'A'), (r'\101', 'A'), (r'[\d-]+', '1-2'),
]
for pat, s in cases:
    try:
        r = re.compile(pat)
        print(pat, '|', [m.span() for m in r.finditer(s)], [m.groups() for m in r.finditer(s)], r.findall(s), re.sub(pat, '<\\g<0>>', s), re.split(pat, s))
    except re.error as e:
        print(pat, 'ERR', e)
print(re.sub(r'(?P<w>\w+)', r'[\g<w>]', 'a b'), re.sub('a', r'\n', 'a'), re.sub('(a)', r'\1\1', 'xay'))
m = re.search(r'(\d+)\s*(?P<unit>[a-z]+)?', 'take 10 apples')
print(m.span(), m.group(1, 2), m.groups('-'), m.expand(r'\1:\g<unit>'), m.regs, m.lastindex, m.pos, m.endpos)
try: m.group(5)
except IndexError as e: print(e)
p = re.compile(r'(\w)(\w)?', re.I | re.M)
print(p.flags, p.groups, p.pattern, p.groupindex, p)
print(re.match('a', 'ba', 0), re.compile('b').match('ba', 1), re.compile('b').search('abab', 2), re.compile('^b').search('abab', 1))
print(re.findall(r'\bfoo\b', 'foo foobar foo.'), re.sub(r'^', '> ', 'a\nb', flags=re.M), re.escape('a b\n'))
try: re.match('a', 5)
except TypeError as e: print(e)
try: re.match(b'a', 'a')
except TypeError as e: print(e)
