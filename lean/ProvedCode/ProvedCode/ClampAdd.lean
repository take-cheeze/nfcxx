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
`leanf_3_ub`, the unboxed entry the nfcxx Lean route emits for `ProvedCode.clampAdd` (`Fixture.lean`). It is handed
`%rdi`, the address of the result word, and `%rsi`, the address of the two argument words. `clampAdd_meets`: called
under the System V convention with argument words that are `Nat`s below `2^63`, it returns; if the sum is below
`2^63`, `%rax` is 1 and the result word holds `clampAdd a b`; if not, `%rax` is 0 and the result word is untouched
(the caller then takes the boxed path, which this file says nothing about). It uses 8 bytes of stack, restores
`%rbp`, changes no other memory, and never reaches its `callq abort`.
-/

/-! The function, cut at its labels (the stepping tactic walks a `++` of blocks). `clampCode_eq_text` below says
that this is, directive for directive, what `asm_text` read from `asm/leanf_3_ub.s`. -/

def clampEntry : Program := ⸨prog|
leanf_3_ub:
  pushq %rbp
  movq %rsp, %rbp
  movq (%rsi), %rax
  movq 8(%rsi), %rcx
  addq %rcx, %rax
  testq %rax, %rax
  jl leanf_3_ub__xbb344
  cmpq $1000, %rax
  jge leanf_3_ub__xbb342
  cmpq $1000, %rax
  jge leanf_3_ub__xbb341
  movq %rax, (%rdi)
  movl $1, %eax
  movq %rbp, %rsp
  popq %rbp
  retq⸩

def clampBig : Program := ⸨prog|
leanf_3_ub__xbb342:
  movq $1000, (%rdi)
  movl $1, %eax
  movq %rbp, %rsp
  popq %rbp
  retq⸩

def clampBail : Program := ⸨prog|
leanf_3_ub__xbb344:
  xorl %eax, %eax
  movq %rbp, %rsp
  popq %rbp
  retq⸩

def clampDead : Program := ⸨prog|
leanf_3_ub__xbb341:
  callq abort⸩

def clampCode : Program := clampEntry ++ clampBig ++ clampBail ++ clampDead

theorem clampCode_eq_text : clampCode = ProvedCode.Text.Small.fn.leanf_3_ub := by rfl

/-! Words against numbers: a `Nat` below `2^63` is the 64-bit word the unboxed entry is handed. -/

theorem word_msb {n : Nat} (h : n < 2 ^ 64) : (BitVec.ofNat 64 n).msb = decide (2 ^ 63 ≤ n) := by
  rw [BitVec.msb_eq_decide, BitVec.toNat_ofNat, Nat.mod_eq_of_lt h]

theorem word_slt {n : Nat} (h : n < 2 ^ 63) : (BitVec.ofNat 64 n).slt 1000#64 = decide (n < 1000) := by
  simp only [BitVec.slt, BitVec.toInt_eq_msb_cond, BitVec.msb_eq_decide, BitVec.toNat_ofNat]
  rw [Nat.mod_eq_of_lt (by omega)]
  simp; omega

variable [XHost]

/-- The ghost of the contract: the two arguments as numbers, the old content of the result word. -/
structure ClampArgs where
  a : Nat
  b : Nat
  old : BitVec 64

/-- The contract: `pre`/`post` the memory handed over and given back, `res` the returned `%rax`, `acc` the bytes the
function may read and write besides its stack. -/
def clampAddC : Contract ClampArgs where
  pre x t := (t.regs.rsi.toBitVec ↦₆₄ BitVec.ofNat 64 x.a) ∗ ((t.regs.rsi.toBitVec + 8#64) ↦₆₄ BitVec.ofNat 64 x.b) ∗
    (t.regs.rdi.toBitVec ↦₆₄ x.old)
  args x _ := x.a < 2 ^ 63 ∧ x.b < 2 ^ 63
  post x t _ := (t.regs.rsi.toBitVec ↦₆₄ BitVec.ofNat 64 x.a) ∗ ((t.regs.rsi.toBitVec + 8#64) ↦₆₄ BitVec.ofNat 64 x.b) ∗
    (t.regs.rdi.toBitVec ↦₆₄ (if x.a + x.b < 2 ^ 63 then BitVec.ofNat 64 (clampAdd x.a x.b) else x.old))
  res x _ s := s.regs.rax.toBitVec = (if x.a + x.b < 2 ^ 63 then 1#64 else 0#64)
  acc _ t := RdOK t.regs.rsi.toBitVec 16 ∧ WrOK t.regs.rdi.toBitVec 8

def clampCuts (x : ClampArgs) (R : SepProp) (ra : Int64) (t : MachineData) : Cuts Unit where
  lab _ := "leanf_3_ub"
  pre _ s := s.regs = t.regs ∧ s.df = false ∧ Kept t s ∧ clampAddC.args x t ∧ clampAddC.acc x t ∧
    StackAt 8 t.regs.rsp.toBitVec
  mem _ _ := Satisfies ((t.regs.rsp.toBitVec ↦₆₄ ra.toBitVec) ∗ memRegion (t.regs.rsp.toBitVec - BitVec.ofNat 64 8) 8 ∗
    (((t.regs.rsi.toBitVec ↦₆₄ BitVec.ofNat 64 x.a) ∗ ((t.regs.rsi.toBitVec + 8#64) ↦₆₄ BitVec.ofNat 64 x.b) ∗
      (t.regs.rdi.toBitVec ↦₆₄ x.old)) ∗ R))
  meas _ _ := 0

/-- A return of the function: what is left to show is the result word and the returned `%rax`. -/
theorem clamp_ret {x : ClampArgs} {R : SepProp} {ra : Int64} {t s st : MachineData} {v : BitVec 64}
    (hregs : s.regs = t.regs) (hdf : st.df = false) (hkept : Kept t st)
    (hsv : Kraken.X64.SysV.SavedRegs t st) (hrsp : st.regs.rsp.toBitVec = s.regs.rsp.toBitVec + 8#64)
    (hv : v = (if x.a + x.b < 2 ^ 63 then BitVec.ofNat 64 (clampAdd x.a x.b) else x.old))
    (hax : st.regs.rax.toBitVec = (if x.a + x.b < 2 ^ 63 then 1#64 else 0#64))
    (hm : st.dmem ⊨ (s.regs.rsp.toBitVec - 8#64) ↦₆₄ s.regs.rbp.toBitVec ∗ s.regs.rsp.toBitVec ↦₆₄ ra.toBitVec ∗
      ((s.regs.rsi.toBitVec ↦₆₄ BitVec.ofNat 64 x.a ∗ (s.regs.rsi.toBitVec + 8#64) ↦₆₄ BitVec.ofNat 64 x.b ∗
        s.regs.rdi.toBitVec ↦₆₄ v) ∗ R)) :
    clampAddC.Outcome 8 x R ra t ⟨st, ra⟩ := by
  refine Or.inl ⟨rfl, ⟨by rw [hrsp, hregs]; rfl, hdf, hsv, sysv_ret_mem (by decide) ?_⟩, hkept, hax⟩
  refine Satisfies.mono ?_ hm
  simp only [clampAddC, MachineData.noMem]
  rw [← hregs, ← hv]
  refine entails_trans ?_ (sepConj_mono (pointsTo64_memRegion _ ra.toBitVec)
    (sepConj_mono_left (pointsTo64_memRegion _ s.regs.rbp.toBitVec)))
  xent

theorem r_clamp {k : Nat} (hk : XInfixAt clampCode k) (x : ClampArgs) (R : SepProp) (ra : Int64)
    (t : MachineData) : (clampCuts x R ra t).Region (clampAddC.Outcome 8 x R ra t) () := by
  xenter hk
  obtain ⟨hregs, hdf, hkept, ⟨ha, hb⟩, ⟨hrd, hwr⟩, hstk⟩ := hpre
  try simp only [clampAddC] at ha hb hrd hwr
  rw [← hregs] at hrd hwr hstk hmem ⊢
  have hr : RdOK s.regs.rsp.toBitVec 8 := StackOK.ret (t := s) hstk (by decide)
  have hsv : Kraken.X64.SysV.SavedRegs t s := ⟨congrArg Reg64s.rbx hregs, congrArg Reg64s.rbp hregs,
    congrArg Reg64s.r12 hregs, congrArg Reg64s.r13 hregs, congrArg Reg64s.r14 hregs, congrArg Reg64s.r15 hregs⟩
  have hws : WrOK (s.regs.rsp.toBitVec - 8#64) 8 := by simpa using hstk.2.sub 0 8 (by omega)
  have hrs : RdOK (s.regs.rsp.toBitVec - 8#64) 8 := RdOK.of_wr hws
  have hsum : BitVec.ofNat 64 x.b + BitVec.ofNat 64 x.a = BitVec.ofNat 64 (x.a + x.b) := by
    rw [← BitVec.ofNat_add, Nat.add_comm]
  xrun hk
  · -- the sum is a small number below 1000
    rename_i hmsb hlt _
    rw [hsum, word_msb (by omega), decide_eq_false_iff_not] at hmsb
    rw [hsum, word_slt (by omega), decide_eq_true_iff] at hlt
    xend
    rw [hsum] at hm
    refine clamp_ret hregs hdf hkept hsv rfl ?_ ?_ (by xsep hm)
    · simp only [show x.a + x.b < 2 ^ 63 from by omega, ↓reduceIte]; simp [clampAdd, hlt]
    · simp only [show x.a + x.b < 2 ^ 63 from by omega, ↓reduceIte]
  · -- the sum does not fit 63 bits: the entry gives up (`%eax = 0`), the result word untouched
    rename_i hmsb _
    rw [hsum, word_msb (by omega), decide_eq_true_iff] at hmsb
    xend
    refine clamp_ret hregs hdf hkept hsv rfl ?_ ?_ (by xsep hm)
    · simp only [show ¬ (x.a + x.b < 2 ^ 63) from by omega, ↓reduceIte]
    · simp only [show ¬ (x.a + x.b < 2 ^ 63) from by omega, ↓reduceIte]
  · -- 1000 or more
    rename_i hmsb hlt
    rw [hsum, word_msb (by omega), decide_eq_false_iff_not] at hmsb
    rw [hsum, word_slt (by omega), decide_eq_false_iff_not] at hlt
    xend
    refine clamp_ret hregs hdf hkept hsv rfl ?_ ?_ (by xsep hm)
    · simp only [show x.a + x.b < 2 ^ 63 from by omega, ↓reduceIte]; simp [clampAdd, hlt]
    · simp only [show x.a + x.b < 2 ^ 63 from by omega, ↓reduceIte]
  · -- the `callq abort`: never reached, the same comparison cannot go both ways
    rename_i h1 h2
    rw [h1] at h2; exact absurd h2 (by decide)

/-- **`leanf_3_ub` meets its contract**, with a stack reservation of 8 bytes (the one `pushq`). -/
theorem clampAdd_meets_code {k : Nat} (hk : XInfixAt clampCode k) :
    clampAddC.Meets 8 (Kraken.Labels.label! "leanf_3_ub") := by
  intro x R ra t hcall hargs hacc hstk
  have hmem := sysv_call_heap (by decide) hcall
  obtain ⟨-, hdf, -⟩ := hcall
  exact (clampCuts x R ra t).runs_label (post := clampAddC.Outcome 8 x R ra t) (fun _ => r_clamp hk x R ra t) () rfl
    ⟨rfl, hdf, ⟨rfl, rfl, rfl, rfl⟩, hargs, hacc, hstk⟩ hmem

/-- The same, about the directives `asm_text` read from `asm/leanf_3_ub.s`. -/
theorem clampAdd_meets {k : Nat} (hk : XInfixAt ProvedCode.Text.Small.fn.leanf_3_ub k) :
    clampAddC.Meets 8 (Kraken.Labels.label! "leanf_3_ub") :=
  clampAdd_meets_code (clampCode_eq_text ▸ hk)

end ProvedCode

#print axioms ProvedCode.clampAdd_meets
