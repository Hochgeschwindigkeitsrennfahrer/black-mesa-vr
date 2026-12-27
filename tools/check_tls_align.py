# check_tls_align.py <dll>: fails when the DLL's thread_local block needs more than 8-byte alignment.
# 32-bit Windows and Wine allocate that block with 8 only. The compiler raises a variable to 16 by itself and uses movaps
# on it: an access violation in every new thread, and now and then the game dies at the start (2026-12-27, t_LeverHand).
# To find the variable: compile the file with -Xclang -emit-llvm and look for "thread_local ... align 16".
import struct, sys
b = open(sys.argv[1], 'rb').read()
u32 = lambda o: struct.unpack_from('<I', b, o)[0]
u16 = lambda o: struct.unpack_from('<H', b, o)[0]
pe = u32(60)
opt = pe + 24
assert b[pe:pe + 4] == b'PE\0\0' and u16(opt) == 0x10b, 'not a 32-bit PE file'
tls = u32(opt + 96 + 8 * 9)
if not tls:
    sys.exit(0)
for i in range(u16(pe + 6)):
    vsize, va, raw, at = struct.unpack_from('<4I', b, opt + u16(pe + 20) + 40 * i + 8)
    if va <= tls < va + max(vsize, raw):
        bits = u32(tls - va + at + 20) >> 20 & 15
        align = 1 << bits - 1 if bits else 1
        if align > 8:
            sys.exit('%s: a thread_local variable needs %d-byte alignment, Windows gives 8 (see tools/check_tls_align.py)' % (sys.argv[1], align))
        sys.exit(0)
sys.exit('no section holds the TLS directory')
