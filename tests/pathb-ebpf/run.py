#!/usr/bin/env python3
"""Path B IR -> eBPF prototype suite (docs/notes/pathb-ebpf.md).

For each tests/pathb-ebpf/*.ir:
  - `; EXPECT: N`      the emitter accepts it; clang builds it for bpf; the kernel verifier accepts the program;
                       BPF_PROG_TEST_RUN returns N (as a signed 32-bit value).
  - `; REFUSE: TEXT`   the emitter refuses it (exit 3) with TEXT in its message.
  - `; ENTRY: NAME`    the entry function (default main). An entry with one pointer parameter gets the program type's
                       context. The test run passes 64 bytes. On a socket filter the kernel strips the 14-byte Ethernet
                       header (len 50); on sched_cls (tc) nothing is stripped (len 64, the packet starts at byte 0).
  - `; DATA: HEX ...`  the 64 bytes the test run passes, as hex byte pairs from the start (default all zero).
  - `; PROG-TYPE: socket_filter|sched_cls|xdp|kprobe`  the program type (default socket_filter). Direct packet access (data,
                       data_end) needs sched_cls or xdp here: the socket filter's context rejects those fields on this kernel.
                       An xdp program's context is struct xdp_md (data at 0, data_end at 4).
  - `; LOAD-ONLY`  the kernel verifier must accept the program; it is not run (kprobe: the kernel's test run does not take it).
  - `; VERIFIER-REJECT: TEXT`  the emitter and clang accept it, and the kernel verifier rejects the program, with
                       TEXT in its log. A program that loads is a failure.

Needs ruby, clang with the bpf target, llvm-objcopy and a Linux kernel that allows bpf(2) for this user (root,
or unprivileged_bpf_disabled=0). Exits 77 (skip) when a tool or the syscall is missing.
"""
import ctypes
import glob
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
EMIT = os.path.join(ROOT, 'scripts', 'pathb-ebpf-emit.rb')

SYS_BPF = 321  # x86-64
BPF_PROG_LOAD = 5
BPF_PROG_TEST_RUN = 10
BPF_PROG_TYPE_SOCKET_FILTER = 1
BPF_PROG_TYPE_SCHED_CLS = 3  # tc: the one that allows direct packet access (data, data_end) on this kernel
BPF_PROG_TYPE_XDP = 6  # the context is struct xdp_md: data at 0, data_end at 4 (u32 each)
BPF_PROG_TYPE_KPROBE = 2  # the context is struct pt_regs; this kernel's test run does not take kprobe programs
PROG_TYPES = {
    'socket_filter': BPF_PROG_TYPE_SOCKET_FILTER, 'sched_cls': BPF_PROG_TYPE_SCHED_CLS,
    'xdp': BPF_PROG_TYPE_XDP, 'kprobe': BPF_PROG_TYPE_KPROBE,
}
LOG_SIZE = 1 << 24  # the verifier returns ENOSPC when its log overflows, even for an accepted program

libc = ctypes.CDLL(None, use_errno=True)
libc.syscall.restype = ctypes.c_long


def bpf(cmd, attr):
    buf = ctypes.create_string_buffer(bytes(attr), len(attr))
    r = libc.syscall(SYS_BPF, cmd, buf, len(attr))
    return r, ctypes.get_errno(), buf


def load_prog(insns, log, prog_type=BPF_PROG_TYPE_SOCKET_FILTER):
    logbuf = ctypes.create_string_buffer(LOG_SIZE)
    license_ = ctypes.create_string_buffer(b'GPL')
    insn_buf = ctypes.create_string_buffer(insns, len(insns))
    attr = bytearray(128)
    struct.pack_into('<II', attr, 0, prog_type, len(insns) // 8)
    struct.pack_into('<QQ', attr, 8, ctypes.addressof(insn_buf), ctypes.addressof(license_))
    struct.pack_into('<II', attr, 24, 1, LOG_SIZE)
    struct.pack_into('<Q', attr, 32, ctypes.addressof(logbuf))
    fd, err, _ = bpf(BPF_PROG_LOAD, attr)
    log.append(logbuf.value.decode('utf-8', 'replace'))
    return fd, err


BPF_MAP_CREATE = 0
BPF_PSEUDO_MAP_FD = 1


def readelf(flag, path):
    return subprocess.run(['llvm-readelf', flag, '-W', path], capture_output=True, text=True, check=True).stdout


def create_map(mtype, key_size, value_size, max_entries):
    attr = bytearray(128)
    struct.pack_into('<IIII', attr, 0, mtype, key_size, value_size, max_entries)
    fd, err, _ = bpf(BPF_MAP_CREATE, attr)
    if fd < 0:
        raise RuntimeError(f'BPF_MAP_CREATE failed (errno {err})')
    return fd


def load_maps(obj, insns, tmp):
    """Create the object's maps (its section "maps" holds each struct nfcx_map_def) and patch every ld_imm64 that the
    object relocates against one of them to the map's fd, as libbpf does. Returns (insns, fds to close)."""
    idx = {}
    for line in readelf('-S', obj).splitlines():
        m = re.match(r'\s*\[\s*(\d+)\]\s+(\S+)', line)
        if m:
            idx[m.group(2)] = int(m.group(1))
    if 'maps' not in idx:
        return insns, []
    binp = os.path.join(tmp, 'maps.bin')
    subprocess.run(['llvm-objcopy', '-O', 'binary', '--only-section=maps', obj, binp], check=True)
    with open(binp, 'rb') as f:
        mapdata = f.read()
    fds = {}
    for line in readelf('-s', obj).splitlines():
        m = re.match(r'\s*\d+:\s+([0-9a-f]+)\s+(\d+)\s+\S+\s+\S+\s+\S+\s+(\d+)\s+(\S+)', line)
        if m and int(m.group(3)) == idx['maps']:
            mtype, key, vsize, entries = struct.unpack_from('<IIII', mapdata, int(m.group(1), 16))
            fds[m.group(4)] = create_map(mtype, key, vsize, entries)
    if not fds:
        return insns, []
    insns = bytearray(insns)
    in_prog = False
    for line in readelf('-r', obj).splitlines():
        if 'Relocation section' in line:
            in_prog = "'.relprog'" in line or "'.rel.prog'" in line
            continue
        m = re.match(r'\s*([0-9a-f]+)\s+[0-9a-f]+\s+(\S+)\s+[0-9a-f]+\s+(\S+)', line)
        if in_prog and m and m.group(3) in fds:
            off = int(m.group(1), 16)
            assert insns[off] == 0x18, 'a map relocation is not on an ld_imm64'
            insns[off + 1] = (BPF_PSEUDO_MAP_FD << 4) | (insns[off + 1] & 0x0F)
            struct.pack_into('<i', insns, off + 4, fds[m.group(3)])
    return bytes(insns), list(fds.values())


def test_run(fd, payload):
    data = ctypes.create_string_buffer(bytes(payload), 64)
    attr = bytearray(128)
    struct.pack_into('<I', attr, 0, fd)
    struct.pack_into('<II', attr, 8, 64, 0)
    struct.pack_into('<Q', attr, 16, ctypes.addressof(data))
    r, err, buf = bpf(BPF_PROG_TEST_RUN, attr)
    if r != 0:
        return None, err
    retval = struct.unpack_from('<I', buf.raw, 4)[0]
    return (retval - (1 << 32) if retval >= 1 << 31 else retval), 0


def run_case(path, tmp):
    name = os.path.basename(path)
    with open(path) as f:
        text = f.read()
    expect = refuse = reject = None
    load_only = False
    entry = 'main'
    payload = bytes(64)
    prog_type = 'socket_filter'
    for line in text.splitlines():
        s = line.strip()
        if s.startswith('; EXPECT:'):
            expect = int(s.split(':', 1)[1])
        elif s.startswith('; REFUSE:'):
            refuse = s.split(':', 1)[1].strip()
        elif s.startswith('; LOAD-ONLY'):
            load_only = True
        elif s.startswith('; VERIFIER-REJECT:'):
            reject = s.split(':', 1)[1].strip()
        elif s.startswith('; ENTRY:'):
            entry = s.split(':', 1)[1].strip()
        elif s.startswith('; PROG-TYPE:'):
            prog_type = s.split(':', 1)[1].strip()
            if prog_type not in PROG_TYPES:
                return 'FAIL', f'unknown PROG-TYPE {prog_type!r}'
        elif s.startswith('; DATA:'):
            payload = bytes.fromhex(s.split(':', 1)[1].replace(' ', ''))
            if len(payload) > 64:
                return 'FAIL', 'DATA longer than the 64-byte test run'
            payload = payload + bytes(64 - len(payload))

    cfile = os.path.join(tmp, name + '.c')
    proc = subprocess.run(['ruby', EMIT, f'--entry={entry}', path], capture_output=True, text=True)
    if refuse is not None:
        if proc.returncode == 3 and refuse in proc.stderr:
            return 'ok', f'refused as expected: {proc.stderr.strip()}'
        return 'FAIL', f'expected refusal {refuse!r}, got rc={proc.returncode} {proc.stderr.strip()!r}'
    if proc.returncode != 0:
        return 'FAIL', f'emitter rc={proc.returncode}: {proc.stderr.strip()}'
    with open(cfile, 'w') as f:
        f.write(proc.stdout)

    obj = cfile[:-2] + '.o'
    bin_ = cfile[:-2] + '.bin'
    cc = subprocess.run(['clang', '-O2', '-target', 'bpf', '-Wall', '-Werror', '-c', cfile, '-o', obj],
                        capture_output=True, text=True)
    if cc.returncode != 0:
        return 'FAIL', f'clang: {cc.stderr.strip()}'
    oc = subprocess.run(['llvm-objcopy', '-O', 'binary', '--only-section=prog', obj, bin_],
                        capture_output=True, text=True)
    if oc.returncode != 0:
        return 'FAIL', f'objcopy: {oc.stderr.strip()}'
    with open(bin_, 'rb') as f:
        insns = f.read()

    insns, map_fds = load_maps(obj, insns, tmp)
    log = []
    fd, err = load_prog(insns, log, PROG_TYPES[prog_type])
    if reject is not None:
        if fd >= 0:
            os.close(fd)
            return 'FAIL', 'verifier accepted a program expected to be rejected'
        if reject in log[0]:
            return 'ok', f'verifier rejected as expected (errno {err}): {reject}'
        return 'FAIL', f'expected verifier rejection {reject!r}, got errno {err}:\n{log[0].strip()}'
    if fd < 0:
        return 'FAIL', f'verifier rejected (errno {err}):\n{log[0].strip()}'
    if load_only:
        os.close(fd)
        for mfd in map_fds:
            os.close(mfd)
        return 'ok', f'accepted by the verifier ({len(insns) // 8} instructions); not run (no test run for {prog_type})'
    got, err = test_run(fd, payload)
    os.close(fd)
    for mfd in map_fds:
        os.close(mfd)
    if got is None:
        return 'FAIL', f'test run failed (errno {err})'
    if got != expect:
        return 'FAIL', f'expected {expect}, got {got}'
    return 'ok', f'returned {got}, {len(insns) // 8} instructions'


def main():
    for tool in ['ruby', 'clang', 'llvm-objcopy']:
        if shutil.which(tool) is None:
            print(f'SKIP: {tool} not found')
            return 77
    probe = bpf(BPF_PROG_LOAD, bytearray(128))
    if probe[0] < 0 and probe[1] == 1:  # EPERM
        print('SKIP: bpf(2) not permitted here')
        return 77

    cases = sorted(glob.glob(os.path.join(HERE, '*.ir')))
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        for path in cases:
            status, msg = run_case(path, tmp)
            print(f'{status:4} {os.path.basename(path)}: {msg}')
            if status != 'ok':
                failed += 1
    print(f'{len(cases) - failed}/{len(cases)} passed')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
