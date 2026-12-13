import subprocess, shutil, tempfile, os
r = subprocess.run(['echo', 'hi'], capture_output=True, text=True)
print(r.returncode, repr(r.stdout), r)
print(subprocess.run('echo err 1>&2; exit 3', shell=True, capture_output=True))
print(subprocess.check_output(['cat'], input=b'abc'), subprocess.getoutput('echo x'))
try: subprocess.run(['false'], check=True)
except subprocess.CalledProcessError as e: print(e)
try: subprocess.run(['nonexistent_cmd_zz'])
except FileNotFoundError as e: print('FNF', e)
try: subprocess.run(['sleep', '5'], timeout=0.3)
except subprocess.TimeoutExpired as e: print(e)
with tempfile.TemporaryDirectory() as d:
    os.makedirs(d + '/a/b'); open(d + '/a/b/f', 'w').write('x')
    shutil.copytree(d + '/a', d + '/c'); print(sorted(os.listdir(d)), open(d + '/c/b/f').read())
    shutil.move(d + '/c', d + '/m'); shutil.rmtree(d + '/a'); print(sorted(os.listdir(d)), shutil.which('sh'))
print(os.path.exists(d))
with tempfile.NamedTemporaryFile('w+', suffix='.txt') as f:
    f.write('hello'); f.flush(); print(f.name.endswith('.txt'), open(f.name).read())
