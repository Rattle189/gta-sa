#!/usr/bin/env python3
"""List sections, imports and delay imports of a PE32 file (read-only)."""
import struct, sys

def main(path):
    d = open(path, 'rb').read()
    pe = struct.unpack_from('<I', d, 0x3c)[0]
    assert d[pe:pe+4] == b'PE\0\0'
    nsec, = struct.unpack_from('<H', d, pe+6)
    optsz, = struct.unpack_from('<H', d, pe+20)
    opt = pe+24
    assert struct.unpack_from('<H', d, opt)[0] == 0x10b, 'not PE32'
    entry, = struct.unpack_from('<I', d, opt+16)
    base, = struct.unpack_from('<I', d, opt+28)
    simg, = struct.unpack_from('<I', d, opt+56)
    dirs = [struct.unpack_from('<II', d, opt+96+8*i) for i in range(16)]
    secs = []
    for i in range(nsec):
        o = opt+optsz+40*i
        name = d[o:o+8].rstrip(b'\0').decode('latin1')
        vsz, va, rsz, raw = struct.unpack_from('<IIII', d, o+8)
        ch, = struct.unpack_from('<I', d, o+36)
        secs.append((name, va, vsz, raw, rsz, ch))
    def off(rva):
        for n, va, vsz, raw, rsz, ch in secs:
            if va <= rva < va+max(vsz, rsz):
                return rva-va+raw
        raise ValueError(hex(rva))
    def cstr(rva):
        o = off(rva); e = d.index(b'\0', o); return d[o:e].decode('latin1')
    print(f'base={base:#x} entry={base+entry:#x} sizeofimage={simg:#x} relocs={dirs[5]} tls={dirs[9]}')
    for s in secs:
        print('  sec %-9s va=%08x vsz=%08x raw=%08x rsz=%08x ch=%08x' % s)
    def thunks(rva, iat, dll):
        i = 0
        while True:
            t, = struct.unpack_from('<I', d, off(rva)+4*i)
            if not t: break
            nm = f'#{t & 0xffff}' if t & 0x80000000 else cstr(t+2)
            print(f'{dll}\t{nm}\t{base+iat+4*i:#x}')
            i += 1
    r = dirs[1][0]
    while r:
        ilt, _, _, name, iat = struct.unpack_from('<IIIII', d, off(r))
        if not name: break
        thunks(ilt or iat, iat, cstr(name)); r += 20
    r = dirs[13][0]
    while r:
        attr, name, hmod, iat, int_, _, _, _ = struct.unpack_from('<8I', d, off(r))
        if not name: break
        fix = 0 if attr & 1 else base
        thunks(int_-fix, iat-fix, 'DELAY:'+cstr(name-fix)); r += 32

main(sys.argv[1])
