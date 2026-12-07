"""Reading SASS as `cuobjdump -sass` (or `nvdisasm`) prints it: functions, instructions,
operands and basic blocks.

Offsets are the byte offsets printed as /*0230*/, the same numbers NVBit's
Instr::getOffset() returns, so the analysis's flags can be looked up by the detector.
"""

from dataclasses import dataclass, field
import re
import struct

_FUNC = re.compile(r"^\s*Function\s*:\s*(\S+)")
_ARCH = re.compile(r"^\s*arch\s*=\s*(sm_\w+)")
_INSTR = re.compile(r"^\s*/\*([0-9a-f]{4,})\*/\s+(.*?)\s*;")
_NVDISASM_FUNC = re.compile(r"^\s*\.text\.(\S+):")
_LABEL = re.compile(r"^\s*(\.L_\w+):")


@dataclass
class Operand:
    text: str
    kind: str  # reg, ureg, pred, imm, cbank, mem, sreg, label, other
    reg: int = -1  # register number; 255 is RZ
    neg: bool = False
    abs: bool = False
    value: float = None  # for imm


@dataclass
class Instr:
    offset: int
    pred: str  # "" or "P0", "!P0", ...
    opcode: str  # full opcode with modifiers, e.g. "FADD.FTZ"
    operands: list
    text: str

    @property
    def base(self):
        return self.opcode.split(".")[0]

    @property
    def mods(self):
        return self.opcode.split(".")[1:]

    def __str__(self):
        return f"/*{self.offset:04x}*/ {self.text}"


@dataclass
class Function:
    name: str
    instrs: list = field(default_factory=list)
    arch: str = ""
    labels: dict = field(default_factory=dict)  # nvdisasm label -> offset


def _float_of_bits(u):
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


_SPECIAL = {"+INF": float("inf"), "INF": float("inf"), "-INF": float("-inf"),
            "+QNAN": float("nan"), "-QNAN": float("nan"), "QNAN": float("nan"),
            "+SNAN": float("nan"), "-SNAN": float("nan")}


def parse_operand(tok, fp_imm_bits=False):
    t = tok.strip()
    for suffix in (".reuse",):
        t = t.replace(suffix, "")
    if t in _SPECIAL:
        return Operand(tok, "imm", value=_SPECIAL[t])
    neg = False
    ab = False
    s = t
    if s.startswith("-") and not re.match(r"^-\d", s):
        neg, s = True, s[1:]
    elif s.startswith("!"):
        return Operand(tok, "pred")
    if s.startswith("|") and s.endswith("|"):
        ab, s = True, s[1:-1]
    if s == "RZ":
        return Operand(tok, "reg", reg=255, neg=neg, abs=ab)
    m = re.match(r"^R(\d+)(\.[A-Z0-9_.]+)?$", s)
    if m:
        return Operand(tok, "reg", reg=int(m.group(1)), neg=neg, abs=ab)
    if re.match(r"^UR(\d+|Z)", s):
        return Operand(tok, "ureg", neg=neg, abs=ab)
    if re.match(r"^U?P(\d+|T)$", s):
        return Operand(tok, "pred")
    if s.startswith("SR_"):
        return Operand(tok, "sreg")
    if s.startswith("c[") or s.startswith("cx["):
        return Operand(tok, "cbank", neg=neg, abs=ab)
    if "[" in s:
        return Operand(tok, "mem")
    if s.startswith("`(") or s.startswith(".L_"):
        return Operand(tok, "label")
    m = re.match(r"^-?0x[0-9a-fA-F]+$", t)
    if m:
        v = int(t, 16)
        return Operand(tok, "imm", value=_float_of_bits(v) if fp_imm_bits else float(v))
    try:
        return Operand(tok, "imm", value=float(t))
    except ValueError:
        return Operand(tok, "other")


def _split_operands(s):
    out, depth, cur = [], 0, ""
    for ch in s:
        if ch in "[(`{":
            depth += 1
        elif ch in "])}" and depth:
            depth -= 1
        if ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
        else:
            cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


FP_IMM_OPS = {"FADD", "FADD32I", "FMUL", "FMUL32I", "FFMA", "FFMA32I", "FMNMX", "FSEL", "FSET",
              "FSETP", "MUFU", "FADD2", "FMUL2", "FFMA2"}


def parse_instr(offset, text):
    text = text.strip()
    pred = ""
    m = re.match(r"^@(!?U?P\w+)\s+(.*)$", text)
    if m:
        pred, text = m.group(1), m.group(2)
    parts = text.split(None, 1)
    opcode = parts[0]
    rest = parts[1] if len(parts) > 1 else ""
    fp = opcode.split(".")[0] in FP_IMM_OPS
    ops = [parse_operand(t, fp_imm_bits=fp) for t in _split_operands(rest)]
    return Instr(offset, pred, opcode, ops, (f"@{pred} " if pred else "") + text)


def parse_sass(text, arch=None):
    """Functions from cuobjdump -sass or nvdisasm output. With several cubins for different
    architectures, `arch` (e.g. "sm_120") selects one; otherwise the first copy of each
    function wins."""
    funcs = {}
    cur = None
    cur_arch = ""
    pending = []
    for line in text.splitlines():
        m = _ARCH.match(line)
        if m:
            cur_arch = m.group(1)
            continue
        m = _FUNC.match(line) or _NVDISASM_FUNC.match(line)
        if m:
            name = m.group(1)
            if (arch and cur_arch and cur_arch != arch) or name in funcs:
                cur = None
            else:
                cur = Function(name, arch=cur_arch)
                funcs[name] = cur
            continue
        if cur is None:
            continue
        m = _LABEL.match(line)
        if m:
            pending.append(m.group(1))
            continue
        m = _INSTR.match(line)
        if m:
            off = int(m.group(1), 16)
            for lab in pending:
                cur.labels[lab] = off
            pending = []
            cur.instrs.append(parse_instr(off, m.group(2)))
    for f in funcs.values():
        _trim_padding(f)
    return list(funcs.values())


def _trim_padding(f):
    """Drop the `BRA self` + NOP tail the assembler pads functions with."""
    ins = f.instrs
    while ins and ins[-1].base == "NOP":
        ins.pop()
    if ins and ins[-1].base == "BRA" and _target(ins[-1]) == ins[-1].offset:
        ins.pop()


def _target(ins):
    for op in reversed(ins.operands):
        if op.kind == "imm" and op.value is not None and op.value == op.value:
            return int(op.value)
        if op.kind == "label":
            return op.text.strip("`()")
    return None


# Instructions after which control may not fall through to the next one (or may leave and
# come back with registers clobbered), and those whose target starts a block.
_ENDS_BLOCK = {"BRA", "BRX", "BRXU", "JMP", "JMX", "JMXU", "EXIT", "RET", "CALL", "BREAK", "KILL",
               "BPT", "RTT", "SYNC", "WARPSYNC", "BSYNC", "YIELD"}
_HAS_TARGET = {"BRA", "BRX", "JMP", "CALL", "BSSY", "SSY", "PBK", "PCNT", "BMOV"}


def basic_blocks(func):
    """Split a function into basic blocks: lists of instructions in program order."""
    ins = func.instrs
    if not ins:
        return []
    leaders = {ins[0].offset}
    for i, x in enumerate(ins):
        if x.base in _HAS_TARGET:
            t = _target(x)
            t = func.labels.get(t, t)
            if isinstance(t, int):
                leaders.add(t)
        if x.base in _ENDS_BLOCK and i + 1 < len(ins):
            leaders.add(ins[i + 1].offset)
    blocks, cur = [], []
    for x in ins:
        if x.offset in leaders and cur:
            blocks.append(cur)
            cur = []
        cur.append(x)
    if cur:
        blocks.append(cur)
    return blocks


def dest_regs(ins):
    """General registers an instruction writes (the first operand, by convention), with
    the width the opcode implies."""
    if not ins.operands:
        return []
    base = ins.base
    if base in ("ST", "STG", "STS", "STL", "RED", "REDG", "REDUX", "BAR", "MEMBAR", "EXIT",
                "BRA", "BSSY", "BSYNC", "WARPSYNC", "CALL", "RET", "NOP", "DEPBAR", "ERRBAR",
                "CCTL", "FENCE", "STSM", "SYNCS", "UBLKCP", "UTMASTG", "UTMALDG"):
        return []
    first = ins.operands[0]
    if base in ("SHFL", "ATOM", "ATOMG", "ATOMS", "VOTE", "LDGSTS") and first.kind == "pred":
        first = ins.operands[1] if len(ins.operands) > 1 else first
    if first.kind != "reg" or first.reg == 255:
        return []
    return list(range(first.reg, first.reg + dest_width(ins)))


def dest_width(ins):
    base, mods = ins.base, ins.mods
    if "128" in mods or "U128" in mods:
        return 4
    if "64" in mods or "U64" in mods or "S64" in mods or "WIDE" in mods or "F64" in mods:
        return 2
    if base.startswith("D") and base in ("DADD", "DMUL", "DFMA", "DMNMX", "DSETP"):
        return 2 if base != "DSETP" else 0
    if ins.opcode.startswith("MUFU.") and ins.opcode.split(".")[1].endswith("64H"):
        return 1
    if base in ("FADD2", "FMUL2", "FFMA2", "MOV64", "IMAD64"):
        return 2
    if base in ("HMMA", "IMMA", "DMMA", "BMMA", "QMMA", "OMMA", "UTCHMMA"):
        return 4
    if base == "LDSM":
        return 4 if "X4" in mods else 2 if "X2" in mods else 1
    if base == "CS2R":
        return 2 if "32" not in mods else 1
    return 1
