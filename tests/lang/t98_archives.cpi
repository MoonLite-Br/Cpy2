import tarfile, zipfile, gzip, os, tempfile, shutil, io
d = tempfile.mkdtemp()
os.makedirs(d + '/src/sub'); open(d + '/src/a.txt', 'w').write('alpha'); open(d + '/src/sub/b.bin', 'wb').write(bytes(range(256)) * 5)
os.chmod(d + '/src/a.txt', 0o755); os.symlink('a.txt', d + '/src/ln')
long = d + '/src/' + 'x' * 120 + '.txt'; open(long, 'w').write('long')
with tarfile.open(d + '/t.tar.gz', 'w:gz') as t: t.add(d + '/src', arcname='pkg')
with tarfile.open(d + '/t.tar.gz') as t:
    print(sorted(t.getnames())[:4], len(t.getmembers()), t.extractfile('pkg/a.txt').read())
    t.extractall(d + '/out')
print(sorted(os.listdir(d + '/out/pkg')), open(d + '/out/pkg/sub/b.bin', 'rb').read() == bytes(range(256)) * 5, oct(os.stat(d + '/out/pkg/a.txt').st_mode & 0o777), os.readlink(d + '/out/pkg/ln'))
import subprocess
print(subprocess.run(['tar', 'tzf', d + '/t.tar.gz'], capture_output=True, text=True).stdout.count('\n'))
subprocess.run(['tar', 'czf', d + '/sys.tgz', '-C', d, 'src'])
with tarfile.open(d + '/sys.tgz') as t: print(sorted(t.getnames())[:3])
with zipfile.ZipFile(d + '/z.zip', 'w', zipfile.ZIP_DEFLATED) as z:
    z.write(d + '/src/a.txt', 'a.txt'); z.writestr('dir/x.txt', 'hello zip' * 100); z.mkdir('emptydir')
with zipfile.ZipFile(d + '/z.zip') as z:
    print(z.namelist(), z.read('dir/x.txt')[:9], z.testzip(), z.getinfo('dir/x.txt').compress_size < 900)
    z.extractall(d + '/zout')
print(sorted(os.listdir(d + '/zout')))
with gzip.open(d + '/g.gz', 'wb') as g: g.write(b'gzip data' * 10)
print(gzip.open(d + '/g.gz').read()[:9], gzip.decompress(gzip.compress(b'abc')))
# traversal protection
evil = d + '/evil.tar'
with tarfile.open(evil, 'w') as t:
    ti = tarfile.TarInfo('../../escape.txt'); ti.size = 3; t.addfile(ti, io.BytesIO(b'bad'))
try: tarfile.open(evil).extractall(d + '/safe')
except tarfile.OutsideDestinationError as e: print('blocked:', 'outside the destination' in str(e))
shutil.rmtree(d)
