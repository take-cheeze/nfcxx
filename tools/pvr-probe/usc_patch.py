#!/usr/bin/env python3
"""Patch the USC int8_16 instruction into closed-driver OpenCL program binaries (docs/notes/pvr-probe.md, D8).

The binaries are the ones `cl_sem -dump` and `cl_peak -t i32 -dump` produce with Imagination's driver
24.2@6643903 on a BXM-4-64. The script checks every byte it changes, so it refuses binaries from another
driver or kernel source instead of corrupting them.

  usc_patch.py sem SEM_BIN OUTDIR    one patched cl_sem binary per int8_16 form (1-byte and 3-byte ext_sel)
  usc_patch.py loop I32_BIN OUTDIR   cl_peak's i32 loop with its 128 imadd32 swapped for an int8_16 form

Encodings (Mesa src/imagination/pco/pco_isa.py, I_MAIN): byte 0 [7:5] main_op 0b101 = int8_16, [4] ext0,
[3:2] add/mul/mad_0_1/mad_2_3, [1] signed, [0] 0 = 8-bit / 1 = 16-bit. ext_sel adds byte 1 [7] s2ch,
[5] s2neg, [4] s2abs, [3] s1abs, [2] s0neg, [1] s0abs, [0] sat, and byte 2 [3:2] / [1:0] element selects.
"""
import os
import sys

# cl_sem's kernel: where its USC code starts in the binary, and its one imadd32 group.
SEM_CODE, SEM_LEN = 0x1945, 0x110
SEM_GROUP = 0xD8          # 12 bytes: hdr 26 02, imadd32 0xea, 4 lower-src, 1 upper, 1 iss, 2 dst, pad ff
SEM_BRANCH = 0x14         # control group: branch over the body to cndend at 0xfa, offset in its byte 4
SEM_TAIL = 0x108          # nop group (4 bytes), then a 4-byte alignment block
# cl_peak's i32 kernel (4 chains x 8 unrolled): 128 12-byte imadd32 groups from 0x1aa.
I32_CODE, I32_LOOP, I32_COUNT = 0x1FA5, 0x1AA, 128


def b0(op, signed=0, fmt=0, ext=0):
    return 0xA0 | (ext << 4) | (op << 2) | (signed << 1) | fmt


MAD01, MAD23, MUL, ADD = 2, 3, 1, 0

SHORT = {  # 1-byte form, in place of the 1-byte imadd32
    'add8': b0(ADD), 'mul8': b0(MUL), 'mad01_8': b0(MAD01), 'mad23_8': b0(MAD23),
    'mad01_s8': b0(MAD01, 1), 'mad23_s8': b0(MAD23, 1), 'add16': b0(ADD, 0, 1), 'mul16': b0(MUL, 0, 1),
    'mad01_16': b0(MAD01, 0, 1),
}
SEL = {  # 3-byte ext_sel form: (byte 0, byte 1, byte 2)
    'sel_plain': (b0(MAD01, ext=1), 0x00, 0x00),
    'sel_s0e1_s1e2': (b0(MAD01, ext=1), 0x00, (2 << 2) | 1),
    'sel_s0e3_s1e3': (b0(MAD01, ext=1), 0x00, (3 << 2) | 3),
    'sel_sat': (b0(MAD01, ext=1), 0x01, 0x00),
    'sel_ssat': (b0(MAD01, 1, ext=1), 0x01, 0x00),
    'sel_s2ehi': (b0(MAD01, ext=1), 0x80, 0x00),
    'sel_mad23': (b0(MAD23, ext=1), 0x00, 0x00),
    'sel_16_s0e1': (b0(MAD01, 0, 1, ext=1), 0x00, 0x01),
}


def sem(src, outdir):
    d = open(src, 'rb').read()
    code = bytearray(d[SEM_CODE:SEM_CODE + SEM_LEN])
    g = code[SEM_GROUP:SEM_GROUP + 12]
    assert g[:3] == bytes([0x26, 0x02, 0xEA]) and g[11] == 0xFF, 'not the expected imadd32 group'
    assert code[SEM_BRANCH + 4] == 0xE6, 'not the expected branch'
    assert code[SEM_TAIL:SEM_TAIL + 8] == bytes.fromhex('0480ee00f2ffffff'), 'not the expected tail'
    for name, v in SHORT.items():
        c = bytearray(code)
        c[SEM_GROUP + 2] = v
        write(outdir, f'sem_{name}.bin', d[:SEM_CODE] + bytes(c) + d[SEM_CODE + SEM_LEN:])
    for name, (x, y, z) in SEL.items():
        # The group grows by 2 bytes (length 6 -> 7 words); the branch over it moves 2 further; the end
        # alignment block shrinks from 4 bytes to 2, so the program keeps its size.
        ng = bytes([0x27, g[1], x, y, z]) + g[3:11] + b'\xff'
        c = (code[:SEM_GROUP] + ng + code[SEM_GROUP + 12:SEM_TAIL] + code[SEM_TAIL:SEM_TAIL + 4] +
             bytes.fromhex('f1ff'))
        assert len(c) == SEM_LEN
        c[SEM_BRANCH + 4] = 0xE8
        write(outdir, f'sem_{name}.bin', d[:SEM_CODE] + bytes(c) + d[SEM_CODE + SEM_LEN:])


def loop(src, outdir):
    d = bytearray(open(src, 'rb').read())
    offs = [I32_CODE + I32_LOOP + 12 * i for i in range(I32_COUNT)]
    for o in offs:
        assert d[o:o + 3] == bytes([0x26, 0x02, 0xEA]), f'no imadd32 group at 0x{o:x}'
    for name in ('mad01_8', 'mad01_16', 'mul8', 'add8'):
        e = bytearray(d)
        for o in offs:
            e[o + 2] = SHORT[name]
        write(outdir, f'i32_{name}.bin', bytes(e))


def write(outdir, name, data):
    with open(os.path.join(outdir, name), 'wb') as f:
        f.write(data)
    print(name)


if __name__ == '__main__':
    if len(sys.argv) != 4 or sys.argv[1] not in ('sem', 'loop'):
        sys.exit(__doc__)
    os.makedirs(sys.argv[3], exist_ok=True)
    (sem if sys.argv[1] == 'sem' else loop)(sys.argv[2], sys.argv[3])
