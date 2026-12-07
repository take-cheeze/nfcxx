"""Instruction Level Analysis (Section IV) and the DFG analysis (Section V, Algorithm 1)
of arXiv:2612.06994 over parsed SASS, and the GPU-FPX baseline they are compared with.

Each analysis gives every checkable instruction a `Decision`: which of the NaN, INF and
DIV0 checks the detector inserts there. The detector reads them by (function, offset).
"""

from dataclasses import dataclass
import struct

from . import model
from .model import D_BASE, D_SAFE, Dist
from .sass import basic_blocks, dest_regs

TAU_NAN = 5e-3  # Section VI
TAU_INF = 1e-3

NAN, INF, DIV0 = 1, 2, 4

MODEL_OPS = {"FADD": "FADD", "FADD32I": "FADD", "FADD2": "FADD",
             "FMUL": "FMUL", "FMUL32I": "FMUL", "FMUL2": "FMUL",
             "FFMA": "FFMA", "FFMA32I": "FFMA", "FFMA2": "FFMA"}
# FP32 instructions GPU-FPX checks (a register destination) that the model does not cover;
# the paper skips them ("FSET is skipped entirely as outside our probability model").
OTHER_FP32 = {"FMNMX", "FSEL", "FSET", "FMNMX3"}
FP64_OPS = {"DADD", "DMUL", "DFMA"}
DIV_FNS = {"RCP", "RSQ", "RCP64H", "RSQ64H"}


@dataclass
class Decision:
    func: str
    offset: int
    sass: str
    cls: str  # FADD, FMUL, FFMA, MUFU.RCP, ..., OTHER32, FP64
    mask: int
    p_nan: float = None
    p_inf: float = None

    @property
    def nan(self):
        return bool(self.mask & NAN)

    @property
    def inf(self):
        return bool(self.mask & INF)

    @property
    def div0(self):
        return bool(self.mask & DIV0)


def classify(ins):
    """The class of an instruction GPU-FPX would check, or None."""
    if not dest_regs(ins):
        return None  # FSETP, FCHK and stores write no general register
    b = ins.base
    if b in MODEL_OPS:
        return MODEL_OPS[b]
    if b == "MUFU":
        fn = ins.mods[0] if ins.mods else ""
        return "FP64" if fn.endswith("64H") else "MUFU." + fn
    if b in OTHER_FP32:
        return "OTHER32"
    if b in FP64_OPS:
        return "FP64"
    return None


def is_div(ins):
    return ins.base == "MUFU" and bool(ins.mods) and ins.mods[0] in DIV_FNS


def _fp_operands(ins, cls):
    """Source operands of a modelled instruction, in formula order."""
    srcs = ins.operands[1:]
    n = 1 if cls.startswith("MUFU.") else 3 if cls == "FFMA" else 2
    return srcs[:n]


def _apply_mods(op, d):
    if op.abs:
        d = d.absolute()
    if op.neg:
        d = d.negated()
    return d


def _phi(ins, cls, dists, ftz=False):
    if "SAT" in ins.mods:
        return model.saturated()
    if cls == "FADD":
        return model.fadd(*dists[:2])
    if cls == "FMUL":
        return model.fmul(*dists[:2])
    if cls == "FFMA":
        return model.ffma(*dists[:3])
    return model.mufu(cls.split(".", 1)[1], dists[0], ftz=ftz)


def _flags(ins, d, tau_nan, tau_inf):
    m = 0
    if d.nan >= tau_nan:
        m |= NAN
    if d.inf >= tau_inf:
        m |= INF
    if is_div(ins):
        m |= DIV0
    return m


def _local_dist(op):
    """What one instruction alone says about an operand: immediates and RZ are known."""
    if op.kind == "imm":
        d = model.from_literal(op.value)
    elif op.kind in ("reg", "ureg") and (op.reg == 255 or op.text.strip("-|").startswith("URZ")):
        d = D_SAFE
    else:
        return None
    return _apply_mods(op, d)


def _all_safe(dists):
    return all(d == D_SAFE for d in dists)


def _omega_key(cls):
    return cls if cls in model.OMEGA else None


def _evaluate(ins, cls, dists, ftz=False):
    if "SAT" in ins.mods:
        return model.saturated()
    if _all_safe(dists):  # rule (34)-(36)
        return model.all_safe_result(_omega_key(cls))
    return _phi(ins, cls, dists, ftz)


def fpx(funcs):
    """GPU-FPX's default: every checkable instruction, every check."""
    out = []
    for f in funcs:
        for ins in f.instrs:
            cls = classify(ins)
            if cls is None:
                continue
            out.append(Decision(f.name, ins.offset, ins.text, cls,
                                NAN | INF | (DIV0 if is_div(ins) else 0)))
    return out


def ila(funcs, tau_nan=TAU_NAN, tau_inf=TAU_INF, mufu_ftz=False):
    """Section IV: each instruction scored from its opcode (and its own immediate or RZ
    operands), with D_base for every register operand."""
    out = []
    for f in funcs:
        for ins in f.instrs:
            cls = classify(ins)
            if cls is None:
                continue
            if cls == "FP64":
                out.append(Decision(f.name, ins.offset, ins.text, cls,
                                    NAN | INF | (DIV0 if is_div(ins) else 0)))
                continue
            if cls == "OTHER32":
                out.append(Decision(f.name, ins.offset, ins.text, cls, 0))
                continue
            dists = []
            for op in _fp_operands(ins, cls):
                d = _local_dist(op)
                dists.append(_apply_mods(op, D_BASE) if d is None else d)
            d = _evaluate(ins, cls, dists, mufu_ftz)
            out.append(Decision(f.name, ins.offset, ins.text, cls,
                                _flags(ins, d, tau_nan, tau_inf), d.nan, d.inf))
    return out


@dataclass
class _Reg:
    safe: bool  # sigma
    dist: Dist = None  # tau of the FP instruction that wrote it, if any


def _is_safe_def(ins):
    """MOV32I-INIT and TID-INIT: a literal constant or a special register."""
    b = ins.base
    if b in ("S2R", "CS2R", "S2UR"):
        return True
    if b in ("MOV32I",):
        return True
    if b == "MOV" and len(ins.operands) >= 2 and ins.operands[1].kind == "imm":
        return True  # sm_70+ spells MOV32I as MOV with an immediate
    if ins.opcode in ("IMAD.MOV.U32", "IMAD.MOV") and len(ins.operands) == 4 \
            and all(o.kind == "reg" and o.reg == 255 for o in ins.operands[1:3]) \
            and ins.operands[3].kind == "imm":
        return True  # IMAD.MOV.U32 Rd, RZ, RZ, imm: also a literal move
    return False


def _literal_is_finite(ins):
    """A moved literal is a bit pattern: 0x7f800000 is +inf, -0x1 is a NaN."""
    for op in ins.operands[1:]:
        if op.kind == "imm" and op.value is not None:
            v = op.value
            if v != v or v in (float("inf"), float("-inf")):
                return False
            f = struct.unpack("<f", struct.pack("<I", int(v) & 0xFFFFFFFF))[0]
            return f == f and f not in (float("inf"), float("-inf"))
    return True


def dfg(funcs, tau_nan=TAU_NAN, tau_inf=TAU_INF, mufu_ftz=False):
    """Section V, Algorithm 1: distributions propagated through each basic block."""
    out = []
    for f in funcs:
        for block in basic_blocks(f):
            regs = {}  # sigma and tau, by register; reset at every block (Section V-H)

            def get_d(op):
                d = _local_dist(op)
                if d is not None:
                    return d
                if op.kind == "reg":
                    st = regs.get(op.reg)
                    if st is None:
                        d = D_BASE  # LIVEIN-INIT
                    elif st.safe:
                        d = D_SAFE
                    elif st.dist is not None:
                        d = st.dist
                    else:
                        d = D_BASE
                    return _apply_mods(op, d)
                return _apply_mods(op, D_BASE)  # constant bank, uniform register, ...

            for ins in block:
                cls = classify(ins)
                dsts = dest_regs(ins)
                if cls in MODEL_OPS.values() or (cls or "").startswith("MUFU."):
                    dists = [get_d(op) for op in _fp_operands(ins, cls)]
                    d = _evaluate(ins, cls, dists, mufu_ftz)
                    out.append(Decision(f.name, ins.offset, ins.text, cls,
                                        _flags(ins, d, tau_nan, tau_inf), d.nan, d.inf))
                    for r in dsts:
                        if ins.pred:  # the old value survives where the guard is false
                            old = get_d(_RegOp(r))
                            d = _max(old, d)
                        regs[r] = _Reg(False, d)
                    continue
                if cls == "FP64":
                    out.append(Decision(f.name, ins.offset, ins.text, cls,
                                        NAN | INF | (DIV0 if is_div(ins) else 0)))
                elif cls == "OTHER32":
                    out.append(Decision(f.name, ins.offset, ins.text, cls, 0))
                safe = _is_safe_def(ins) and _literal_is_finite(ins)
                for r in dsts:
                    if ins.pred:
                        st = regs.get(r)
                        safe_r = safe and st is not None and st.safe
                    else:
                        safe_r = safe
                    regs[r] = _Reg(safe_r, None)
    return out


class _RegOp:
    def __init__(self, r):
        self.kind, self.reg, self.neg, self.abs, self.text = "reg", r, False, False, f"R{r}"


def _max(a, b):
    return Dist(max(a.nan, b.nan), max(a.pinf, b.pinf), max(a.ninf, b.ninf),
                max(a.pzero, b.pzero), max(a.nzero, b.nzero), max(a.neg, b.neg),
                max(a.psub, b.psub), max(a.nsub, b.nsub))


def counts(decisions):
    """Checks per exception type, FP32 and FP64 apart (Table IV)."""
    c = {"NaN": 0, "INF": 0, "DIV0": 0, "FP64": 0, "instrs": 0}
    for d in decisions:
        if d.cls == "FP64":
            c["FP64"] += 1
            continue
        c["instrs"] += 1
        c["NaN"] += d.nan
        c["INF"] += d.inf
        c["DIV0"] += d.div0
    return c


def write_flags(decisions, fh, mode):
    fh.write(f"# fpx-static {mode}: function offset mask(1=NaN 2=INF 4=DIV0) class p_nan p_inf sass\n")
    for d in decisions:
        pn = "-" if d.p_nan is None else f"{d.p_nan:.3e}"
        pi = "-" if d.p_inf is None else f"{d.p_inf:.3e}"
        fh.write(f"{d.func}\t{d.offset:#x}\t{d.mask}\t{d.cls}\t{pn}\t{pi}\t{d.sass}\n")
