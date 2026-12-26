import Vision.Onnx

/-!
From filters to ONNX nodes. `lower` answers only when it can be exact; `lower_correct` says that then the nodes compute the
filter, bit for bit, whichever of the two ways `QLinearConv` is computed.

The encodings are chosen for speed (`docs/notes/vision-onnx.md` has the measurements), and three are not obvious:

- a kernel's image is cut in strips that become the channels of a depthwise convolution, which runtimes run in parallel
  and with their best kernels. The strips overlap, and the border is in the index list that cuts them;
- rounding half up is not something `QLinearConv` can do. With the weights doubled and a bias of one more, no sum is
  halfway between two pixels, and rounding to nearest gives the same;
- a table is replaced by arithmetic when some is found that agrees on all 256 values.

The searches need no proof: what they find is checked (`Quant.check`, `checkCodes`), on every sum a window can have.
-/

namespace Nfcxx.Vision

open Nfcxx.Arith.Requant (rnd fl)

/-- `p` on `lo`, ..., `lo + n - 1`. -/
def allFrom (p : Int → Bool) : Nat → Int → Bool
  | 0, _ => true
  | n + 1, lo => if p lo then allFrom p n (lo + 1) else false

theorem allFrom_spec {p : Int → Bool} : ∀ {n : Nat} {lo : Int}, allFrom p n lo = true →
    ∀ x, lo ≤ x → x < lo + n → p x = true
  | 0, _, _, _, _, _ => by omega
  | n + 1, lo, h, x, h1, h2 => by
    unfold allFrom at h
    split at h
    · next hp =>
      by_cases e : x = lo
      · rw [e]; exact hp
      · exact allFrom_spec h x (by omega) (by omega)
    · cases h

/-! ### Tables -/

def evalCodes : List Code → Int → Int
  | [], v => v
  | c :: cs, v => evalCodes cs (c.eval v)

def checkCodes (t : List Int) (cs : List Code) : Bool :=
  cs.all Code.fits && allFrom (fun v => evalCodes cs v == t.getD v.toNat 0) 256 0

/-- `n / d` as `(m, s)` for `m / 2^s`, `m` of 24 bits. -/
def toFloat (n d : Int) : Int × Nat :=
  let rec go : Nat → Nat → Int × Nat
    | 0, s => (rnd (n * 2 ^ s) d, s)
    | k + 1, s => if 8388608 * d ≤ n * 2 ^ s then (rnd (n * 2 ^ s) d, s) else go k (s + 1)
  go 64 0

/-- The slopes with which the line through `(zx, zy)` rounds to `t`: a lower and an upper bound, as fractions. -/
def slopes (t : List Int) (zx zy : Int) : Option ((Int × Int) × (Int × Int)) :=
  let rec go : List Int → Int → (Int × Int) → (Int × Int) → Option ((Int × Int) × (Int × Int))
    | [], _, lo, hi => some (lo, hi)
    | v :: vs, x, lo, hi =>
      let dx := x - zx
      if dx = 0 then go vs (x + 1) lo hi
      else
        -- in halves: `2v - 1 < 2 (dx * slope + zy) < 2v + 1`, and only one of them at 0 and at 255
        let a := 2 * (v - zy) - 1
        let b := 2 * (v - zy) + 1
        let (l, u) := if 0 < dx then ((a, 2 * dx), (b, 2 * dx)) else ((-b, -2 * dx), (-a, -2 * dx))
        let skipLo := if 0 < dx then v = 0 else v = 255
        let skipHi := if 0 < dx then v = 255 else v = 0
        let lo := if skipLo then lo else if lo.1 * l.2 < l.1 * lo.2 then l else lo
        let hi := if skipHi then hi else if u.1 * hi.2 < hi.1 * u.2 then u else hi
        if lo.1 * hi.2 < hi.1 * lo.2 then go vs (x + 1) lo hi else none
  go t 0 (0, 1) (256, 1)

def findAffine (t : List Int) : Option Code :=
  let rec go : Nat → Option Code
    | 0 => none
    | n + 1 =>
      let zy := t.getD n 0
      match slopes t n zy with
      | none => go n
      | some (lo, hi) =>
        let f := toFloat (lo.1 * hi.2 + hi.1 * lo.2) (2 * lo.2 * hi.2)
        let c := Code.affine f.1 f.2 n zy
        if checkCodes t [c] then some c else go n
  go 256

/-- What to try for a table, in the order of the cost. -/
def candidates (t : List Int) : List (List Code) :=
  let a := t.getD 0 0
  let z := t.getD 255 0
  let above := (t.takeWhile (· == a)).length
  [[], [.not], [.clip a z], [.not, .clip z a], [.step (above - 1) a z]]

def lowerPoint (t : List Int) : List Code :=
  match (candidates t).find? (checkCodes t) with
  | some cs => cs
  | none =>
    match findAffine t with
    | some c => if checkCodes t [c] then [c] else [.table t]
    | none =>
      match findAffine t.reverse with
      | some c => if checkCodes t [.not, c] then [.not, c] else [.table t]
      | none => [.table t]

/-! ### Kernels -/

def rowPos : List Int → Int
  | [] => 0
  | w :: ws => (if 0 < w then w else 0) + rowPos ws
def rowNeg : List Int → Int
  | [] => 0
  | w :: ws => (if 0 < w then 0 else w) + rowNeg ws
def kPos : List (List Int) → Int
  | [] => 0
  | r :: rs => rowPos r + kPos rs
def kNeg : List (List Int) → Int
  | [] => 0
  | r :: rs => rowNeg r + kNeg rs

def scale (c : Int) (k : List (List Int)) : List (List Int) := k.map fun r => r.map (c * ·)

/-- `c * sum + bias` through the convolution's rescaling is what the filter makes of `sum`, for each sum there can be. -/
def Quant.check (q : Quant) (c : Int) (k : List (List Int)) (p : Post) : Bool :=
  q.weights == scale c k &&
  allFrom (fun s => let v := p.eval s
      q.requant false (wrap32 (c * s + q.bias)) == v && q.requant true (wrap32 (c * s + q.bias)) == v)
    (255 * kPos k - 255 * kNeg k + 1).toNat (255 * kNeg k)

/-- The weights fit in int8. -/
def fits (k : List (List Int)) : Bool := k.all fun r => r.all fun w => decide (-128 ≤ w) && decide (w ≤ 127)

def mkQuant (c : Int) (k : List (List Int)) (bias : Int) (d : Int) (t : Nat) : Quant :=
  let f := toFloat (2 ^ t) d
  { weights := scale c k, bias := bias, d := d.toNat, t := t, m := f.1, s := f.2 }

/-- Weights as they are, or doubled; for ffmpeg's float also the scale to the nearest integer or to 24 bits. -/
def quants (k : List (List Int)) : Post → List (Int × Quant)
  | .halfEven d => [(1, mkQuant 1 k 0 d 0)]
  | .halfUp d => [(1, mkQuant 1 k 0 d 0), (2, mkQuant 2 k 1 (2 * d) 0)]
  | .ffmpeg m s b =>
    if m ≤ 0 then [] else
    let whole := rnd (2 ^ s) m
    let fine := toFloat (2 ^ s) m
    [(1, mkQuant 1 k (rnd b m) whole 0), (2, mkQuant 2 k (rnd (2 * b) m + 1) (2 * whole) 0),
     (1, mkQuant 1 k (rnd b m) fine.1 fine.2), (2, mkQuant 2 k (rnd (2 * b) m + 1) (2 * fine.1) fine.2)]

def findQuant (k : List (List Int)) (p : Post) : Option (Int × Quant) :=
  (quants k p).find? fun cq => decide (0 < cq.2.d) && fits cq.2.weights && cq.2.check cq.1 k p

/-- How many strips an image of `h` rows is cut in. -/
def strips (h : Nat) : Nat := if h < 32 then h else 32

def inside (h v : Nat) : Nat := if v < h then v else 0

/-- The rows of all strips, one after the other: `g` strips of `n` rows and `r` more on each side. -/
def stripRows (b : Border) (h r g n : Nat) : List Nat :=
  (List.range (g * (n + 2 * r))).map fun i => inside h (b.read h r (i / (n + 2 * r) * n + i % (n + 2 * r)))

def haloL (b : Border) (w r : Nat) : List Nat := (List.range r).map (b.read w r)
def haloR (b : Border) (w r : Nat) : List Nat := (List.range r).map fun j => b.read w r (r + w + j)

def lowerKernel (h w : Nat) (b : Border) (r : Nat) (q : Quant) : List Node :=
  let g := strips h
  let n := (h + g - 1) / g
  [.gather2 (stripRows b h r g n), .reshape 1 g (n + 2 * r) w, .halo3 (haloL b w r) (haloR b w r), .qconv r q,
   .reshape 1 1 (g * n) w, .slice2 0 h 0]

/-! ### Windows' extremes -/

/-- The slices from `c - 1` down to 0 of the value `ref` back. -/
def slices2 (len : Nat) : Nat → Nat → List Node
  | 0, _ => []
  | c + 1, ref => .slice2 c len ref :: slices2 len c (ref + 1)
def slices3 (len : Nat) : Nat → Nat → List Node
  | 0, _ => []
  | c + 1, ref => .slice3 c len ref :: slices3 len c (ref + 1)

def lowerMorph (h w : Nat) (mx : Bool) (bh bw : Border) (r : Nat) : List Node :=
  .gather2 ((List.range (h + 2 * r)).map (bh.read h r)) :: (slices2 h (2 * r + 1) 0 ++ [.ext mx (2 * r)] ++
    (.halo3 (haloL bw w r) (haloR bw w r) :: (slices3 w (2 * r + 1) 0 ++ [.ext mx (2 * r)])))

/-! ### Geometry -/

/-- `idx` is a run: then its start. -/
def runOf (idx : List Nat) : Option Nat :=
  let s := idx.getD 0 0
  if idx = (List.range idx.length).map (s + ·) then some s else none

def lowerRows (h : Nat) (idx : List Nat) : List Node :=
  if idx = List.range h then [] else
  match runOf idx with
  | some s => [.slice2 s idx.length 0]
  | none => [.gather2 idx]
def lowerCols (w : Nat) (idx : List Nat) : List Node :=
  if idx = List.range w then [] else
  match runOf idx with
  | some s => [.slice3 s idx.length 0]
  | none => [.gather3 idx]

/-! ### Programs -/

def lowerOp (h w : Nat) : Op → Option (List Node)
  | .point t => some ((lowerPoint t).map .point)
  | .geom rows cols => some (lowerRows h rows ++ lowerCols w cols)
  | .transpose => some [.transpose]
  | .kernel b r k p => match findQuant k p with
    | some cq => some (lowerKernel h w b r cq.2)
    | none => none
  | .morph mx bh bw r => some (lowerMorph h w mx bh bw r)

def lower : Nat → Nat → List Op → Option (List Node)
  | _, _, [] => some []
  | h, w, o :: os =>
    if okOp h w o then
      match lowerOp h w o, lower (outH h w o) (outW h w o) os with
      | some a, some b => some (a ++ b)
      | _, _ => none
    else none

end Nfcxx.Vision
