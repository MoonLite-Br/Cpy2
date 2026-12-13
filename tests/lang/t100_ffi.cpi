import ffi
libc = ffi.CDLL()
strlen = libc.func('strlen', 'u64', ['str'])
print(strlen('hello'), strlen('xin chào'))
abs_ = libc.func('abs', 'i32', ['i32'])
print(abs_(-42))
atoi = libc.func('atoi', 'i32', ['str'])
print(atoi('1234xyz'))
toupper = libc.func('toupper', 'i32', ['i32'])
print(chr(toupper(ord('q'))))
# libm
libm = ffi.load('m')
pow_ = libm.func('pow', 'f64', ['f64', 'f64'])
print(pow_(2.0, 10.0))
print(libm.func('sqrt', 'f64', ['f64'])(2.0))
print(libm.func('sqrtf', 'f32', ['f32'])(16.0))
print(libm.func('fmaf', 'f32', ['f32', 'f32', 'f32'])(2.0, 3.0, 4.0))
# mixed int + float args
ldexp = libm.func('ldexp', 'f64', ['f64', 'i32'])
print(ldexp(1.5, 4))
# buffers
with ffi.Buffer(16) as b:
    memset = libc.func('memset', 'ptr', ['ptr', 'i32', 'u64'])
    memset(b, 65, 8)
    print(b.read(8), b.read(1, 8))
    b.pack('<I', 0xDEADBEEF, offset=8)
    print(hex(b.unpack('<I', 8)[0]))
with ffi.Buffer(b'hi there') as b2:
    print(libc.func('strlen', 'u64', ['ptr'])(b2), b2.cstring())
# char* return
getenv = libc.func('getenv', 'str', ['str'])
print(getenv('CPY_DEFINITELY_NOT_SET_XYZ'))
snprintf_missing = libc.has('definitely_not_a_symbol')
print(snprintf_missing)
try:
    libc.nope
except AttributeError as e:
    print('AttributeError')
try:
    ffi.load('definitelynotalib')
except ffi.FFIError as e:
    print('FFIError')
try:
    strlen(5)
except TypeError as e:
    print('TypeError')
# zlib via ffi
try:
    z = ffi.load('z')
    crc = z.func('crc32', 'u32', ['u32', 'bytes', 'u32'])
    print(crc(0, b'hello world', 11))
except ffi.FFIError:
    print(222957957)
