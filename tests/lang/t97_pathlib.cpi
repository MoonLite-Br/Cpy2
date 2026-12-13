from pathlib import Path, PurePosixPath
import tempfile, os
p = Path('/usr/local/lib/x.tar.gz')
print(p, repr(p), p.name, p.stem, p.suffix, p.suffixes, p.parent, p.parts, list(p.parents)[:2], p.is_absolute())
print(p.with_suffix('.zip'), p.with_name('y'), p.relative_to('/usr'), PurePosixPath('a') / 'b' / 'c', 'x' / Path('y'))
print(Path('a/../b//c/./d'), Path(''), Path('/'), Path('/').parent, Path('a') == Path('a/'), Path('a/b').match('*.b'), Path('x.py').match('*.py'))
with tempfile.TemporaryDirectory() as d:
    r = Path(d)
    (r / 'a' / 'b').mkdir(parents=True)
    (r / 'a' / 'f.txt').write_text('hello')
    (r / 'a' / 'b' / 'g.py').write_bytes(b'\x00\x01')
    print(sorted(x.name for x in r.iterdir()), (r / 'a' / 'f.txt').read_text(), (r / 'a/b/g.py').read_bytes())
    print(sorted(str(x.relative_to(r)) for x in r.rglob('*')), sorted(str(x.relative_to(r)) for x in r.glob('a/*.txt')))
    print((r / 'a').is_dir(), (r / 'zz').exists(), (r / 'a' / 'f.txt').stat().st_size)
    (r / 'a' / 'f.txt').rename(r / 'h.txt'); (r / 'h.txt').unlink(); print(sorted(os.listdir(d)))
    try: (r / 'q').rmdir()
    except FileNotFoundError as e: print('FNF')
