#!/usr/bin/env python3
"""Merge repeated instruction runs of C-SKY ABIv2 gas assembly (GCC -S or
pathb-cg -t csky) into shared bodies, a simple machine outliner.

  csky-outline.py [options] IN.s OUT.s

A run is a straight line: no label, directive or conditional branch.  Three
shapes are merged, none of which moves sp or needs unwind information:

  call-free   site "bsr body", body "run; rts": lr must be dead at the site
  call tail   the run ends with a call and no other: site "bsr body", body
              "prefix; jbr callee", so the callee returns to the site and an
              exception unwinds from the site as before
  run tail    the run ends with rts, pop, jmp or jbr: the body is the run;
              the site is "bsr body" when the run reloads lr before using it,
              else "jbr body".  Such a run holds no call: it would return
              into a body with no unwind information

bsr, rts, jbr and jmpi leave the C flag, sp and every register but lr alone,
and lrw is position independent for a symbol or a number.
"""
import argparse
import collections
import heapq
import os
import re
import subprocess
import sys
import tempfile

COND = re.compile(r'^(j?b(t|f|ez|nez|hz|lz|hsz|lsz)|bnezad)$')
CALLS = {'jbsr', 'bsr', 'jsr'}
JUMPS = {'jbr', 'br', 'jmp', 'jmpi'}
# never moved: pc-relative, traps, or state the rules above do not cover
OPAQUE = {'grs', 'lrs', 'srs', 'jsri', 'trap', 'bkpt', 'rte', 'rfi', 'wait',
          'doze', 'stop', 'idly', 'mtcr', 'mfcr', 'psrset', 'psrclr', 'sync',
          'ldq', 'stq', 'ipush', 'ipop', 'nie', 'nir'}
ALIAS = {'lr': 'r15', 'l0': 'r4', 'l1': 'r5', 'l2': 'r6', 'l3': 'r7'}


def split_operands(s):
    return [x.strip() for x in s.split(',')] if s else []


def lr_access(op, args):
    """'' none, 'r' reads lr first, 'w' only writes it."""
    if op in CALLS:
        return 'r' if op == 'jsr' and args in ('r15', 'lr') else 'w'
    if op == 'rts':
        return 'r'
    regs = re.findall(r'[a-z]+\d*', args)
    ranged = False
    for lo, hi in re.findall(r'\br(\d+)\s*-\s*r(\d+)', args):
        ranged = ranged or int(lo) <= 15 <= int(hi)
    named = ranged or any(ALIAS.get(x, x) == 'r15' for x in regs)
    if op == 'pop':
        return 'w' if named else 'r'
    if not named:
        return ''
    a = split_operands(args)
    first = ALIAS.get(a[0], a[0]) if a else ''
    rest = ', '.join(a[1:])
    if op in ('ld.w', 'mov', 'movi', 'movih', 'lrw', 'ldm') and first == 'r15' \
            and not re.search(r'\b(r15|lr)\b', rest):
        return 'w'
    return 'r'


class Ins:
    __slots__ = ('line', 'op', 'args', 'text', 'lr', 'size', 'movable')

    def __init__(self, line, op, args):
        self.line = line
        self.op = op
        self.args = args
        self.text = op + ' ' + args
        self.lr = lr_access(op, args)
        self.size = 4
        self.movable = not (
            op in OPAQUE or COND.match(op) or op in ('stm', 'ldm') and self.lr
            or re.search(r'(^|[\s,(])(\.($|\s*[+-])|\d+[bf]\b)', args)
            or '@' in args)

    def terminator(self):
        return self.op in ('rts', 'pop') or self.op in JUMPS

    def call(self):
        return self.op in CALLS


def parse(lines):
    """code: per line an Ins, ('label', name), ('end',) or None."""
    code = []
    in_app = False
    for n, line in enumerate(lines):
        s = line.strip()
        item = None
        if s.startswith('#APP'):
            in_app = True
            item = ('bar',)
        elif s.startswith('#NO_APP'):
            in_app = False
        elif not s or s.startswith('#') or s.startswith('//') or \
                (s.startswith('/*') and s.endswith('*/')):
            item = None
        elif in_app:
            item = ('bar',)
        elif re.match(r'^[^\s"]+:$|^"[^"]*":$', s):
            item = ('label', s[:-1])
        elif s.startswith('.'):
            item = ('end',) if re.match(r'\.size\b', s) else ('bar',)
        else:
            m = re.match(r'^([a-z][a-z0-9.]*)(?:\s+(.*?))?\s*(?://.*)?$', s)
            if m and not (line[:1] not in ' \t' and ':' in s):
                item = Ins(n, m.group(1), (m.group(2) or '').strip())
            else:
                item = ('bar',)
        code.append(item)
    return code


def functions(code):
    start = 0
    for i, item in enumerate(code):
        if item == ('end',):
            yield start, i
            start = i + 1
    yield start, len(code)


def lr_live_map(code):
    """lr_live[i]: lr may be read before it is written, at instruction i."""
    live = bytearray(b'\1' * len(code))
    for lo, hi in functions(code):
        idx = [i for i in range(lo, hi) if code[i] is not None
               and code[i] != ('bar',)]
        if not idx:
            continue
        labels = {code[i][1]: k for k, i in enumerate(idx)
                  if isinstance(code[i], tuple) and code[i][0] == 'label'}
        n = len(idx)
        state = bytearray(n + 1)
        state[n] = 1            # falling off the end: assume it is read
        succ = []
        anywhere = list(labels.values())
        for k, i in enumerate(idx):
            x = code[i]
            if not isinstance(x, Ins):
                succ.append([k + 1])
                continue
            target = split_operands(x.args)[-1] if x.args else ''
            if x.lr:
                succ.append([])
                state[k] = x.lr == 'r'
            elif COND.match(x.op):
                succ.append([k + 1, labels.get(target, n)])
            elif x.op in ('jbr', 'br'):
                # a jump out of the function is a sibling call
                succ.append([labels.get(target, n)])
            elif x.op in ('jmp', 'jmpi'):
                succ.append(anywhere + [n])
            else:
                succ.append([k + 1])
        changed = True
        while changed:
            changed = False
            for k in range(n - 1, -1, -1):
                if not state[k] and any(state[j] for j in succ[k]):
                    state[k] = 1
                    changed = True
        for k, i in enumerate(idx):
            live[i] = state[k]
    return live


def measure(instructions, asm):
    """the encoded size of each distinct instruction, from the assembler"""
    uniq = {}
    for x in instructions:
        uniq.setdefault(x.text, len(uniq))
    with tempfile.TemporaryDirectory() as d:
        src = os.path.join(d, 'u.s')
        obj = os.path.join(d, 'u.o')
        with open(src, 'w') as f:
            f.write('.text\n')
            for text, k in uniq.items():
                op, _, args = text.partition(' ')
                if op in CALLS or op in JUMPS or COND.match(op) \
                        or op == 'lrw' or re.search(r'\.L', args):
                    f.write('u%d:\n' % k)
                else:
                    f.write('u%d:\n\t%s\n' % (k, text))
            f.write('u%d:\n' % len(uniq))
        subprocess.run(asm.split() + ['-o', obj, src], check=True)
        nm = subprocess.run([asm.split()[0].rsplit('-', 1)[0] + '-nm', obj], check=True,
                            capture_output=True, text=True).stdout
    addr = {}
    for row in nm.splitlines():
        v, _, name = row.split()
        if name[0] == 'u' and name[1:].isdigit():
            addr[int(name[1:])] = int(v, 16)
    for x in instructions:
        k = uniq[x.text]
        if x.op in ('jbsr', 'bsr'):
            x.size = 4
        elif x.op in ('jbr', 'jmpi'):
            x.size = 8          # jmpi and its literal
        elif x.op == 'lrw':
            x.size = 4          # the insn and a share of its literal
        elif COND.match(x.op) or re.search(r'\.L', x.args) or x.op == 'jsr':
            x.size = 4
        elif x.op == 'br':
            x.size = 2
        else:
            x.size = addr[k + 1] - addr[k]


class Cand:
    __slots__ = ('n', 'pos', 'shape')

    def __init__(self, n, pos, shape):
        self.n = n
        self.pos = pos
        self.shape = shape


def candidates(seq, ids, lr_live, max_len, allow):
    """seq: instruction ids with None between straight runs"""
    groups = collections.defaultdict(list)
    for i, v in enumerate(seq):
        if v is not None:
            groups[v].append(i)
    level = [(p, False, 0) for p in groups.values() if len(p) > 1]
    # (positions, has a call before the last insn, lr state before last)
    n = 1
    while level and n <= max_len:
        if n >= 2:
            for pos, calls, lr in level:
                x = ids[seq[pos[0] + n - 1]]
                first_lr = lr or x.lr
                if x.terminator():
                    if calls or x.call():
                        continue
                    shape = 'tail-bsr' if first_lr == 'w' else 'tail-jbr'
                elif x.call():
                    if calls or lr or x.op == 'jsr' and x.lr == 'r':
                        continue
                    shape = 'call'
                else:
                    if calls or first_lr:
                        continue
                    shape = 'leaf'
                if shape not in allow:
                    continue
                if shape == 'leaf':
                    pos = [p for p in pos if not lr_live[p]]
                    if len(pos) < 2:
                        continue
                yield Cand(n, pos, shape)
        nxt = []
        for pos, calls, lr in level:
            x = ids[seq[pos[0] + n - 1]]
            if x.terminator():
                continue
            calls = calls or x.call()
            lr = lr or x.lr
            ext = collections.defaultdict(list)
            for p in pos:
                if p + n < len(seq) and seq[p + n] is not None:
                    ext[seq[p + n]].append(p)
            nxt.extend((q, calls, lr) for q in ext.values() if len(q) > 1)
        level = nxt
        n += 1


def gain(shape, k, size, last):
    """bytes saved by one body and k sites; size: of the run"""
    if shape == 'leaf':
        return k * (size - 4) - (size + 2)
    if shape == 'call':
        return k * (size - 4) - (size - last + 8)
    if shape == 'tail-bsr':
        return k * (size - 4) - size
    return k * (size - 8) - size


def outline(lines, code, asm, max_len=64,
            allow=('leaf', 'call', 'tail-bsr', 'tail-jbr'), tag=''):
    measure([x for x in code if isinstance(x, Ins)], asm)
    lr = lr_live_map(code)
    ids = []
    table = {}
    seq = []
    where = []          # seq index -> code index
    for i, x in enumerate(code):
        if x is None:
            continue
        if isinstance(x, Ins) and x.movable:
            key = x.text
            v = table.get(key)
            if v is None:
                v = table[key] = len(ids)
                ids.append(x)
            seq.append(v)
            where.append(i)
        elif seq and seq[-1] is not None:
            seq.append(None)
            where.append(i)
    lr_live = bytearray(lr[i] for i in where)
    prefix = [0]
    for v in seq:
        prefix.append(prefix[-1] + (ids[v].size if v is not None else 0))

    cands = list(candidates(seq, ids, lr_live, max_len, allow))
    heap = []
    for c, cand in enumerate(cands):
        p = cand.pos[0]
        size = prefix[p + cand.n] - prefix[p]
        g = gain(cand.shape, len(cand.pos), size,
                 ids[seq[p + cand.n - 1]].size)
        if g > 0:
            heap.append((-g, -cand.n, c))
    heapq.heapify(heap)
    used = bytearray(len(seq))
    chosen = []
    while heap:
        neg, nn, c = heapq.heappop(heap)
        cand = cands[c]
        n = cand.n
        take = []
        end = -1
        for p in cand.pos:
            if p > end and used.find(1, p, p + n) < 0:
                take.append(p)
                end = p + n - 1
        if len(take) < 2:
            continue
        p = take[0]
        size = prefix[p + n] - prefix[p]
        g = gain(cand.shape, len(take), size, ids[seq[p + n - 1]].size)
        if g <= 0:
            continue
        if heap and g < -heap[0][0]:
            heapq.heappush(heap, (-g, nn, c))
            continue
        cand.pos = take
        for p in take:
            used[p:p + n] = b'\1' * n
        chosen.append((cand, g))

    out = list(lines)
    bodies = []
    stats = collections.Counter()
    saved = collections.Counter()
    for num, (cand, g) in enumerate(chosen):
        name = '__outlined_%s%d' % (tag, num)
        run = [code[where[cand.pos[0] + k]] for k in range(cand.n)]
        body = [x.text for x in run]
        if cand.shape == 'leaf':
            body.append('rts')
        elif cand.shape == 'call':
            last = run[-1]
            body[-1] = ('jmp ' if last.op == 'jsr' else 'jbr ') + last.args
        site = 'jbr' if cand.shape == 'tail-jbr' else 'bsr'
        for p in cand.pos:
            first = code[where[p]].line
            out[first] = '\t%s\t%s\n' % (site, name)
            for k in range(1, cand.n):
                out[code[where[p + k]].line] = ''
        bodies.append(
            '\t.section\t.text.%s,"ax",@progbits\n\t.align\t1\n'
            '\t.type\t%s, @function\n%s:\n%s\t.size\t%s, .-%s\n'
            % (name, name, name,
               ''.join('\t%s\n' % t.replace(' ', '\t', 1).rstrip()
                       for t in body), name, name))
        stats[cand.shape] += 1
        saved[cand.shape] += g
    return out + bodies, stats, saved


def align_pools(lines):
    """A literal pool must be word aligned where the linker puts it: align
    the bodies that need one.  Done last, as a round can put a jbr into a
    body an earlier one made."""
    at = None           # the .align line of the body being read
    for i, line in enumerate(lines):
        if line.startswith('\t.section\t.text.__outlined_'):
            at = i + 1
        elif at is not None and i > at:
            if line.startswith('\t.size\t'):
                at = None
            elif re.match(r'\t(lrw|jbr|jbsr|jmpi)\s', line):
                lines[at] = '\t.align\t2\n'


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('input')
    ap.add_argument('output')
    ap.add_argument('--as', dest='asm',
                    default=os.environ.get('CSKY_AS',
                                           'csky-elf-as') + ' -mcpu=ck803')
    ap.add_argument('--max-len', type=int, default=64)
    ap.add_argument('--shapes', default='leaf,call,tail-bsr,tail-jbr')
    ap.add_argument('--rounds', type=int, default=3,
                    help='merge again what the previous round left')
    ap.add_argument('--stats', action='store_true')
    a = ap.parse_args()
    with open(a.input) as f:
        lines = f.readlines()
    for r in range(a.rounds):
        out, stats, saved = outline(lines, parse(lines), a.asm, a.max_len,
                                    tuple(a.shapes.split(',')),
                                    '%d_' % r if r else '')
        if a.stats:
            for k in stats:
                print('round %d %-9s %6d bodies, %8d bytes estimated' %
                      (r + 1, k, stats[k], saved[k]), file=sys.stderr)
        # one string per line again, for the next round
        lines = ''.join(out).splitlines(True)
    align_pools(lines)
    with open(a.output, 'w') as f:
        f.writelines(lines)


if __name__ == '__main__':
    main()
