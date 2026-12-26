import Vision.Image

/-!
The ONNX operators the filters are lowered to, on 8-bit tensors of four axes, and what they compute. This is the second
half of the specification, written after the operators' documentation; `Text.lean` prints a `Node` as ONNX nodes.

A program is a list of nodes. Each puts its result in front of the values so far and reads the newest one, unless it names
others by how far back they are.
-/

namespace Nfcxx.Vision

open Nfcxx.Arith.Requant (rnd fl)

structure Ten where
  d0 : Nat
  d1 : Nat
  d2 : Nat
  d3 : Nat
  at' : Nat → Nat → Nat → Nat → Int

def ten (d0 d1 d2 d3 : Nat) (f : Nat → Nat → Nat → Nat → Int) : Ten :=
  ⟨d0, d1, d2, d3, fun a b c d => if a < d0 ∧ b < d1 ∧ c < d2 ∧ d < d3 then f a b c d else 0⟩

theorem ten_congr {d0 d1 d2 d3 : Nat} {f g : Nat → Nat → Nat → Nat → Int}
    (e : ∀ a b c d, a < d0 → b < d1 → c < d2 → d < d3 → f a b c d = g a b c d) :
    ten d0 d1 d2 d3 f = ten d0 d1 d2 d3 g := by
  unfold ten; congr 1; funext a b c d; split
  · next h => exact e a b c d h.1 h.2.1 h.2.2.1 h.2.2.2
  · rfl

theorem ten_at {d0 d1 d2 d3 : Nat} {f : Nat → Nat → Nat → Nat → Int} {a b c d : Nat}
    (h0 : a < d0) (h1 : b < d1) (h2 : c < d2) (h3 : d < d3) : (ten d0 d1 d2 d3 f).at' a b c d = f a b c d := by
  simp [ten, h0, h1, h2, h3]

def none' : Ten := ⟨0, 0, 0, 0, fun _ _ _ _ => 0⟩

/-! ### Operators on each pixel -/

inductive Code
  /-- `BitwiseNot` -/
  | not
  /-- `Clip` -/
  | clip (lo hi : Int)
  /-- `Greater` with `t`, and `Where`: `hi` above `t`, else `lo` -/
  | step (t lo hi : Int)
  /-- `DequantizeLinear` with scale `m / 2^s` and zero point `zx`, then `QuantizeLinear` with scale 1 and zero point `zy` -/
  | affine (m : Int) (s : Nat) (zx zy : Int)
  /-- `Cast` to int32, then `Gather` from a table -/
  | table (t : List Int)
  deriving Repr

def Code.eval : Code → Int → Int
  | .not, v => 255 - v
  | .clip lo hi, v => let a := if v < lo then lo else v; if hi < a then hi else a
  | .step t lo hi, v => if t < v then hi else lo
  | .affine m s zx zy, v => clamp (rnd (fl ((v - zx) * m)) (2 ^ s) + zy)
  | .table t, v => t.getD v.toNat 0

def isByte (v : Int) : Bool := decide (0 ≤ v) && decide (v ≤ 255)

/-- The constants fit their ONNX types: uint8, and a scale that is a positive float. -/
def Code.fits : Code → Bool
  | .not => true
  | .clip lo hi => isByte lo && isByte hi
  | .step t lo hi => isByte t && isByte lo && isByte hi
  | .affine m s zx zy => decide (0 < m) && decide (m ≤ 16777216) && decide (s ≤ 64) && isByte zx && isByte zy
  | .table t => t.all isByte

/-! ### `QLinearConv` -/

/-- Two's complement in 32 bits: the accumulator. -/
def wrap32 (x : Int) : Int := (x + 2147483648) % 4294967296 - 2147483648

/-- A quantized convolution whose input has scale 1 and zero point 0, as the output; the weights have scale 1. -/
structure Quant where
  weights : List (List Int)
  bias : Int
  /-- The output's scale is `d / 2^t`. -/
  d : Nat
  t : Nat
  /-- `m / 2^s` is the float nearest to `1 / scale`. -/
  m : Int
  s : Nat
  deriving Repr

/-- The accumulator to a pixel: by the exact quotient (the definition in ONNX), or, with `rt`, as runtimes do it, by the
rounded product with the float reciprocal of the scale. -/
def Quant.requant (rt : Bool) (q : Quant) (acc : Int) : Int :=
  if rt then clamp (rnd (fl (fl acc * q.m)) (2 ^ q.s)) else clamp (rnd (acc * 2 ^ q.t) q.d)

/-! ### Nodes -/

inductive Node
  | point (c : Code)
  /-- `Gather` on axis 2 -/
  | gather2 (idx : List Nat)
  /-- `Gather` on axis 3 -/
  | gather3 (idx : List Nat)
  /-- `Slice` of `len` from `start` on axis 2, of the value `ref` back -/
  | slice2 (start len ref : Nat)
  | slice3 (start len ref : Nat)
  /-- `Concat` on axis 3 of the columns `l`, everything, and the columns `r` -/
  | halo3 (l r : List Nat)
  /-- `Reshape` -/
  | reshape (d0 d1 d2 d3 : Nat)
  /-- `Transpose` with `perm = [0, 1, 3, 2]` -/
  | transpose
  /-- `Max` or `Min` of the `n + 1` newest values -/
  | ext (mx : Bool) (n : Nat)
  /-- `QLinearConv`, one group for each channel, no padding, the same weights of `2r + 1` by `2r + 1` for each -/
  | qconv (r : Nat) (q : Quant)
  deriving Repr

def back (env : List Ten) (n : Nat) : Ten := env.getD n none'

def evalNode (rt : Bool) (env : List Ten) : Node → Ten
  | .point c => let x := back env 0; ten x.d0 x.d1 x.d2 x.d3 fun a b i j => c.eval (x.at' a b i j)
  | .gather2 idx => let x := back env 0; ten x.d0 x.d1 idx.length x.d3 fun a b i j => x.at' a b (idx.getD i 0) j
  | .gather3 idx => let x := back env 0; ten x.d0 x.d1 x.d2 idx.length fun a b i j => x.at' a b i (idx.getD j 0)
  | .slice2 s n ref => let x := back env ref; ten x.d0 x.d1 n x.d3 fun a b i j => x.at' a b (s + i) j
  | .slice3 s n ref => let x := back env ref; ten x.d0 x.d1 x.d2 n fun a b i j => x.at' a b i (s + j)
  | .halo3 l r => let x := back env 0; ten x.d0 x.d1 x.d2 (l.length + x.d3 + r.length) fun a b i j =>
      if j < l.length then x.at' a b i (l.getD j 0)
      else if j < l.length + x.d3 then x.at' a b i (j - l.length)
      else x.at' a b i (r.getD (j - (l.length + x.d3)) 0)
  | .reshape d0 d1 d2 d3 => let x := back env 0; ten d0 d1 d2 d3 fun a b i j =>
      let n := ((a * d1 + b) * d2 + i) * d3 + j  -- the row-major position, and its indices in `x`
      x.at' (n / x.d3 / x.d2 / x.d1) (n / x.d3 / x.d2 % x.d1) (n / x.d3 % x.d2) (n % x.d3)
  | .transpose => let x := back env 0; ten x.d0 x.d1 x.d3 x.d2 fun a b i j => x.at' a b j i
  | .ext mx n => let x := back env 0; ten x.d0 x.d1 x.d2 x.d3 fun a b i j =>
      Vision.ext mx n fun k => (back env k).at' a b i j
  | .qconv r q => let x := back env 0; ten x.d0 x.d1 (x.d2 - 2 * r) (x.d3 - 2 * r) fun a b i j =>
      q.requant rt (wrap32 (kSum q.weights (fun u v => x.at' a b (i + u) (j + v)) + q.bias))

def run (rt : Bool) : List Node → List Ten → List Ten
  | [], env => env
  | n :: ns, env => run rt ns (evalNode rt env n :: env)

theorem run_append (rt : Bool) : ∀ (a b : List Node) (env : List Ten), run rt (a ++ b) env = run rt b (run rt a env)
  | [], _, _ => rfl
  | _ :: a, b, _ => run_append rt a b _

/-- An image as a tensor of shape `[1, 1, h, w]`. -/
def Img.ten (x : Img) : Ten := Vision.ten 1 1 x.h x.w fun _ _ i j => x.at' i j

end Nfcxx.Vision
