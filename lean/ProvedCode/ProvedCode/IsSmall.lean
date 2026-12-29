import ProvedCode.Text
import ProvedCode.Fixture
import X86WP
import X86WP.Loop.Tactic
import X86WP.Heap.Bridge
import X86WP.Heap.Extra

open Kraken.X64
open Kraken.X64.Parser
open X86WP X86WP.Heap X86WP.Mech X86WP.Loop SepProp
open X86WP (XHost XInfixAt)

namespace ProvedCode


/-!
`leanf_10_ub`, the unboxed entry the nfcxx Lean route emits for `ProvedCode.isSmall` (`Fixture.lean`): it is handed
`%rdi`, the address of the result word, and `%rsi`, the address of the argument word, writes 1 or 0 to the result
word and returns 1 in `%rax` ("the unboxed entry applied"). `isSmall_meets`: on every machine that holds these
directives, called under the System V convention with an argument word that is a `Nat` below `2^63`, it returns, the
result word then holds `isSmall` of that number, `%rax` is 1, and no other memory has changed.
-/

/-- The directives `asm_text` read from `asm/leanf_10_ub.s`. -/
abbrev smallCode : Program := ProvedCode.Text.Small.fn.leanf_10_ub

variable [XHost]

/-- The contract. The ghost `x` is the argument as a number and the old content of the result word. `pre`/`post`: the
memory the function is handed and gives back (it reads the argument word, writes the result word). `acc`: the bytes
it may touch. Everything else, the caller's frame `R` of `Contract.Meets`, is unchanged; the stack reservation is 0. -/
def isSmallC : Contract (Nat × BitVec 64) where
  pre x t := (t.regs.rsi.toBitVec ↦₆₄ BitVec.ofNat 64 x.1) ∗ (t.regs.rdi.toBitVec ↦₆₄ x.2)
  args x _ := x.1 < 2 ^ 63
  post x t _ := (t.regs.rsi.toBitVec ↦₆₄ BitVec.ofNat 64 x.1) ∗
    (t.regs.rdi.toBitVec ↦₆₄ (if isSmall x.1 then 1#64 else 0#64))
  res _ _ s := s.regs.rax.toBitVec = 1#64
  acc _ t := RdOK t.regs.rsi.toBitVec 8 ∧ WrOK t.regs.rdi.toBitVec 8

def isSmallCuts (x : Nat × BitVec 64) (R : SepProp) (ra : Int64) (t : MachineData) : Cuts Unit where
  lab _ := "leanf_10_ub"
  pre _ s := s.regs = t.regs ∧ s.df = false ∧ Kept t s ∧ isSmallC.args x t ∧ isSmallC.acc x t ∧
    StackAt 0 t.regs.rsp.toBitVec
  mem _ _ := Satisfies ((t.regs.rsp.toBitVec ↦₆₄ ra.toBitVec) ∗
    ((t.regs.rsi.toBitVec ↦₆₄ BitVec.ofNat 64 x.1) ∗ (t.regs.rdi.toBitVec ↦₆₄ x.2)) ∗ R)
  meas _ _ := 0

theorem r_isSmall {k : Nat} (hk : XInfixAt smallCode k) (x : Nat × BitVec 64) (R : SepProp) (ra : Int64)
    (t : MachineData) : (isSmallCuts x R ra t).Region (isSmallC.Outcome 0 x R ra t) () := by
  xenter hk
  obtain ⟨hregs, hdf, hkept, hx, ⟨hrd, hwr⟩, hstk⟩ := hpre
  have hr := hstk.1
  simp only [isSmallC] at hx hrd hwr
  rw [← hregs] at hrd hwr hr ⊢
  simp only [BitVec.sub_zero, Nat.zero_add] at hr
  have hsv : Kraken.X64.SysV.SavedRegs t s := ⟨congrArg Reg64s.rbx hregs, congrArg Reg64s.rbp hregs,
    congrArg Reg64s.r12 hregs, congrArg Reg64s.r13 hregs, congrArg Reg64s.r14 hregs, congrArg Reg64s.r15 hregs⟩
  have hrsp : s.regs.rsp.toBitVec + 8#64 = t.regs.rsp.toBitVec + 8#64 := by rw [hregs]
  xrun hk
  xend
  have hval : BitVec.setWidth 64 (BitVec.setWidth 32 (BitVec.ofNat 8 ((BitVec.ofNat 64 x.fst).slt 1000#64).toNat)) =
      (if isSmall x.1 then 1#64 else 0#64) := by
    have e : (BitVec.ofNat 64 x.fst).slt 1000#64 = decide (x.1 < 1000) := by
      simp only [BitVec.slt, BitVec.toInt_eq_msb_cond, BitVec.msb_eq_decide, BitVec.toNat_ofNat]
      rw [Nat.mod_eq_of_lt (by omega)]
      simp; omega
    rw [e]; unfold isSmall
    by_cases h : x.1 < 1000 <;> simp [h]
  rw [hval] at hm
  refine Or.inl ⟨rfl, ⟨hrsp, hdf, hsv, sysv_ret_mem (by decide) ?_⟩, hkept, rfl⟩
  rw [memRegion_zero, emp_sepConj, ← hregs]
  refine Satisfies.mono ?_ hm
  refine entails_trans ?_ (sepConj_mono_left (pointsTo64_memRegion _ ra.toBitVec))
  simp only [isSmallC, MachineData.noMem]
  rw [← hregs]
  xent

/-- **`leanf_10_ub` meets its contract.** -/
theorem isSmall_meets {k : Nat} (hk : XInfixAt smallCode k) :
    isSmallC.Meets 0 (Kraken.Labels.label! "leanf_10_ub") := by
  intro x R ra t hcall hargs hacc hstk
  have hmem := sysv_call_heap (by decide) hcall
  obtain ⟨-, hdf, -⟩ := hcall
  rw [memRegion_zero, emp_sepConj] at hmem
  exact (isSmallCuts x R ra t).runs_label (post := isSmallC.Outcome 0 x R ra t) (fun _ => r_isSmall hk x R ra t) () rfl
    ⟨rfl, hdf, ⟨rfl, rfl, rfl, rfl⟩, hargs, hacc, hstk⟩ hmem

end ProvedCode

#print axioms ProvedCode.isSmall_meets
