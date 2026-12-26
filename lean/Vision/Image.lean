import Arith.Requant

/-!
Filters of ffmpeg and OpenCV on one plane of 8-bit pixels, written after their C source: this file is the specification.
`Ops` below names the filters; each is one of five kinds, and `evalOp` is what a kind computes.

An image is its size and its pixels as integers, 0 outside. Nothing here is about ONNX.
-/

namespace Nfcxx.Vision

open Nfcxx.Arith.Requant (rnd fl)

structure Img where
  h : Nat
  w : Nat
  at' : Nat → Nat → Int

/-- The image of size `h` by `w` with the pixels `f i j`. -/
def img (h w : Nat) (f : Nat → Nat → Int) : Img := ⟨h, w, fun i j => if i < h ∧ j < w then f i j else 0⟩

theorem img_congr {h w : Nat} {f g : Nat → Nat → Int} (e : ∀ i j, i < h → j < w → f i j = g i j) :
    img h w f = img h w g := by
  unfold img; congr 1; funext i j; split
  · next c => exact e i j c.1 c.2
  · rfl

/-- An 8-bit image of size `h` by `w`. -/
structure Img.Is (x : Img) (h w : Nat) : Prop where
  eq : x = img h w x.at'
  byte : ∀ i j, 0 ≤ x.at' i j ∧ x.at' i j ≤ 255

def clamp (v : Int) : Int := if v < 0 then 0 else if 255 < v then 255 else v

theorem clamp_byte (v : Int) : 0 ≤ clamp v ∧ clamp v ≤ 255 := by
  unfold clamp; split
  · omega
  · split <;> omega

/-! ### Reading outside the image -/

inductive Border
  | reflect101  -- `BORDER_REFLECT_101`, OpenCV's default: the edge pixel is not repeated
  | reflect     -- `BORDER_REFLECT`: it is
  | replicate   -- `BORDER_REPLICATE`
  | wrap        -- `BORDER_WRAP`
  | ffmpeg      -- `setup_3x3` and its siblings in ffmpeg 6.1.1: `FFABS(x)`, then `x >= w ? 2 * w - 1 - x : x`, so the
                -- edge pixel is repeated at the right and at the bottom, not at the left and at the top
  deriving DecidableEq, Repr

/-- The pixel read for position `i` of a line of `n`. -/
def Border.index (b : Border) (n : Nat) (i : Int) : Int :=
  let a : Int := if i < 0 then -i else i
  match b with
  | .reflect101 => if (n : Int) ≤ a then 2 * n - 2 - a else a
  | .ffmpeg => if (n : Int) ≤ a then 2 * n - 1 - a else a
  | .reflect => if i < 0 then -1 - i else if (n : Int) ≤ i then 2 * n - 1 - i else i
  | .replicate => if i < 0 then 0 else if (n : Int) ≤ i then n - 1 else i
  | .wrap => i % n

/-- Position `i - r` of a line of `n`. -/
def Border.read (b : Border) (n r i : Nat) : Nat := (b.index n ((i : Int) - r)).toNat

/-! ### Windows -/

def rowSum : List Int → (Nat → Int) → Int
  | [], _ => 0
  | w :: ws, f => w * f 0 + rowSum ws (fun b => f (b + 1))

/-- The sum of `k[a][b] * f a b`. -/
def kSum : List (List Int) → (Nat → Nat → Int) → Int
  | [], _ => 0
  | r :: rs, f => rowSum r (f 0) + kSum rs (fun a => f (a + 1))

/-- The greater or the lesser of two. -/
def pick (mx : Bool) (a b : Int) : Int := if (mx = true) = (a ≤ b) then b else a

/-- The greatest or the least of `f 0`, ..., `f n`. -/
def ext (mx : Bool) : Nat → (Nat → Int) → Int
  | 0, f => f 0
  | n + 1, f => pick mx (ext mx n f) (f (n + 1))

/-- `n / d` towards zero, as C converts a float to `int`. -/
def trunc (n : Int) (d : Nat) : Int := if n < 0 then -(-n / d) else n / d

theorem trunc_eq (n : Int) (d : Nat) : trunc n d = n.tdiv d := by
  unfold trunc
  split
  · next h => rw [← Int.tdiv_eq_ediv (show 0 ≤ -n by omega) (Int.ofNat_nonneg d), Int.neg_tdiv, Int.neg_neg]
  · next h => exact (Int.tdiv_eq_ediv (show 0 ≤ n by omega) (Int.ofNat_nonneg d)).symm

/-- How a sum of products becomes a pixel. -/
inductive Post
  /-- `av_clip_uint8((int)(sum * rdiv + bias + 0.5f))` in 32-bit floats, for `rdiv = m / 2^s` and `bias = b / 2^s`. -/
  | ffmpeg (m : Int) (s : Nat) (b : Int)
  /-- `(sum + d / 2) / d`, exactly: OpenCV's fixed-point smoothing. -/
  | halfUp (d : Nat)
  /-- `cvRound(sum / d)`, half to even. -/
  | halfEven (d : Nat)
  deriving Repr

/-- Floats are integers of units of `1 / 2^s`, as in `Arith/Requant.lean`. -/
def Post.eval : Post → Int → Int
  | .ffmpeg m s b, x => clamp (trunc (fl (fl (fl (fl x * m) + b) + 2 ^ s / 2)) (2 ^ s))
  | .halfUp d, x => clamp ((2 * x + d) / (2 * d))
  | .halfEven d, x => clamp (rnd x d)

theorem Post.byte (p : Post) (x : Int) : 0 ≤ p.eval x ∧ p.eval x ≤ 255 := by
  cases p <;> exact clamp_byte _

/-! ### The kinds of filters -/

inductive Op
  /-- Each pixel through a table of 256. -/
  | point (t : List Int)
  /-- Pixel `(i, j)` is pixel `(rows[i], cols[j])`: flips, crops, borders. -/
  | geom (rows cols : List Nat)
  | transpose
  /-- A window of `2r + 1` by `2r + 1` with weights `k`. -/
  | kernel (b : Border) (r : Nat) (k : List (List Int)) (p : Post)
  /-- The greatest (or least) pixel of such a window, with a border rule for rows and one for columns. -/
  | morph (mx : Bool) (bh bw : Border) (r : Nat)
  deriving Repr

def evalOp : Op → Img → Img
  | .point t, x => img x.h x.w fun i j => t.getD (x.at' i j).toNat 0
  | .geom rows cols, x => img rows.length cols.length fun i j => x.at' (rows.getD i 0) (cols.getD j 0)
  | .transpose, x => img x.w x.h fun i j => x.at' j i
  | .kernel bd r k p, x => img x.h x.w fun i j =>
      p.eval (kSum k fun a b => x.at' (bd.read x.h r (i + a)) (bd.read x.w r (j + b)))
  | .morph mx bh bw r, x => img x.h x.w fun i j =>
      ext mx (2 * r) fun b => ext mx (2 * r) fun a => x.at' (bh.read x.h r (i + a)) (bw.read x.w r (j + b))

def evalOps : List Op → Img → Img
  | [], x => x
  | o :: os, x => evalOps os (evalOp o x)

theorem evalOps_append : ∀ (a b : List Op) (x : Img), evalOps (a ++ b) x = evalOps b (evalOps a x)
  | [], _, _ => rfl
  | _ :: a, b, _ => evalOps_append a b _

def outH (h w : Nat) : Op → Nat
  | .geom rows _ => rows.length
  | .transpose => w
  | _ => h

def outW (h w : Nat) : Op → Nat
  | .geom _ cols => cols.length
  | .transpose => h
  | _ => w

/-- Every position a window of radius `r` reads is one of the line. -/
def Border.ok (b : Border) (n r : Nat) : Bool :=
  (List.range (n + 2 * r)).all fun i => decide (0 ≤ b.index n ((i : Int) - r)) && decide (b.index n ((i : Int) - r) < n)

/-- The filter applies to images of `h` by `w`: it reads inside them, and its table holds pixels. -/
def okOp (h w : Nat) : Op → Bool
  | .point t => t.length == 256 && t.all fun v => decide (0 ≤ v) && decide (v ≤ 255)
  | .geom rows cols => rows.all (fun i => decide (i < h)) && cols.all (fun j => decide (j < w))
  | .transpose => true
  | .kernel b r k _ => b.ok h r && b.ok w r && k.length == 2 * r + 1 && k.all fun l => l.length == 2 * r + 1
  | .morph _ bh bw r => bh.ok h r && bw.ok w r

def okOps : Nat → Nat → List Op → Bool
  | _, _, [] => true
  | h, w, o :: os => okOp h w o && okOps (outH h w o) (outW h w o) os

theorem getD_all {α : Type} {p : α → Bool} {l : List α} {d : α} (hp : l.all p = true) (hd : p d = true) (n : Nat) :
    p (l.getD n d) = true := by
  rw [List.getD_eq_getElem?_getD]
  cases e : l[n]? with
  | none => exact hd
  | some v => exact List.all_eq_true.mp hp v (List.getElem?_mem e)

theorem Img.Is.h_eq {x : Img} {h w : Nat} (hx : x.Is h w) : x.h = h := by rw [hx.eq]; rfl
theorem Img.Is.w_eq {x : Img} {h w : Nat} (hx : x.Is h w) : x.w = w := by rw [hx.eq]; rfl

theorem img_is {h w : Nat} {f : Nat → Nat → Int} (hf : ∀ i j, 0 ≤ f i j ∧ f i j ≤ 255) : (img h w f).Is h w := by
  constructor
  · exact img_congr fun i j hi hj => by simp [img, hi, hj]
  · intro i j; simp only [img]; split
    · exact hf i j
    · omega

theorem ext_byte (mx : Bool) (f : Nat → Int) (hf : ∀ i, 0 ≤ f i ∧ f i ≤ 255) : ∀ n, 0 ≤ ext mx n f ∧ ext mx n f ≤ 255
  | 0 => hf 0
  | n + 1 => by unfold ext pick; split; exact hf _; exact ext_byte mx f hf n

/-- A filter that applies gives an 8-bit image of the size `outH`, `outW` say. -/
theorem evalOp_is {o : Op} {x : Img} {h w : Nat} (hx : x.Is h w) (ok : okOp h w o = true) :
    (evalOp o x).Is (outH h w o) (outW h w o) := by
  cases o with
  | point t =>
    simp only [evalOp, outH, outW, hx.h_eq, hx.w_eq]
    simp only [okOp, Bool.and_eq_true] at ok
    refine img_is fun i j => ?_
    have := getD_all (d := (0 : Int)) ok.2 (by decide) (x.at' i j).toNat
    simpa using this
  | geom rows cols => exact img_is fun i j => hx.byte _ _
  | transpose => simp only [evalOp, outH, outW, hx.h_eq, hx.w_eq]; exact img_is fun i j => hx.byte _ _
  | kernel b r k p => simp only [evalOp, outH, outW, hx.h_eq, hx.w_eq]; exact img_is fun i j => p.byte _
  | morph mx bh bw r =>
    simp only [evalOp, outH, outW, hx.h_eq, hx.w_eq]
    exact img_is fun i j => ext_byte _ _ (fun b => ext_byte _ _ (fun a => hx.byte _ _) _) _

/-! ### The filters by name -/

namespace Ops

def tableOf (f : Int → Int) : List Int := (List.range 256).map fun (v : Nat) => f v

/-- ffmpeg `negate` on a gray, luma or RGB plane (`255 - src[x]`, vf_negate.c), and `cv2.bitwise_not`. -/
def negate : Op := .point (tableOf fun v => 255 - v)

/-- `cv2.threshold(x, t, m, kind)`. -/
def threshold (kind : String) (t m : Int) : Option Op :=
  if kind = "binary" then some (.point (tableOf fun v => if t < v then m else 0))
  else if kind = "binary_inv" then some (.point (tableOf fun v => if t < v then 0 else m))
  else if kind = "trunc" then some (.point (tableOf fun v => if t < v then t else v))
  else if kind = "tozero" then some (.point (tableOf fun v => if t < v then v else 0))
  else if kind = "tozero_inv" then some (.point (tableOf fun v => if t < v then 0 else v))
  else none

/-- ffmpeg `vflip`, `cv2.flip(x, 0)`. -/
def vflip (h w : Nat) : Op := .geom ((List.range h).map fun i => h - 1 - i) (List.range w)
/-- ffmpeg `hflip`, `cv2.flip(x, 1)`. -/
def hflip (h w : Nat) : Op := .geom (List.range h) ((List.range w).map fun j => w - 1 - j)
/-- ffmpeg `crop=cw:ch:x0:y0`, `x[y0:y0+ch, x0:x0+cw]`. -/
def crop (y0 x0 ch cw : Nat) : Op := .geom ((List.range ch).map (y0 + ·)) ((List.range cw).map (x0 + ·))
/-- `cv2.copyMakeBorder(x, top, bottom, left, right, b)`. -/
def border (b : Border) (h w top bottom left right : Nat) : Op :=
  .geom ((List.range (top + h + bottom)).map (b.read h top)) ((List.range (left + w + right)).map (b.read w left))

/-- ffmpeg `convolution` in its square mode, for `rdiv = m / 2^s` and `bias = b / 2^s`. The border is `.ffmpeg` by the
source of 6.1.1; there are builds that mirror all four edges alike, `.reflect101`. -/
def ffConvolution (bd : Border) (r : Nat) (k : List (List Int)) (m : Int) (s : Nat) (b : Int) : Op :=
  .kernel bd r k (.ffmpeg m s b)
/-- ffmpeg `erosion` and `dilation` with all eight neighbours and no threshold: `filter_slice` of vf_neighbor.c repeats
the first and the last row, and mirrors the columns. -/
def ffMorph (mx : Bool) : Op := .morph mx .replicate .reflect101 1

def outer (v : List Int) : List (List Int) := v.map fun a => v.map (a * ·)

/-- `cv2.GaussianBlur(x, (n, n), 0)`, `n` 3 or 5: the binomial weights, in fixed point. -/
def cvGaussian (n : Nat) : Option Op :=
  if n = 3 then some (.kernel .reflect101 1 (outer [1, 2, 1]) (.halfUp 16))
  else if n = 5 then some (.kernel .reflect101 2 (outer [1, 4, 6, 4, 1]) (.halfUp 256))
  else none
/-- `cv2.blur(x, (n, n))` for `n = 2r + 1`. -/
def cvBlur (r : Nat) : Op :=
  let n := 2 * r + 1
  .kernel .reflect101 r (List.replicate n (List.replicate n 1)) (.halfEven (n * n))
/-- `cv2.filter2D(x, -1, k / d)`, `d` a power of two: then its float sums are exact. -/
def cvFilter2D (r : Nat) (k : List (List Int)) (d : Nat) : Op := .kernel .reflect101 r k (.halfEven d)
/-- `cv2.dilate` and `cv2.erode` with a rectangle of `2r + 1` by `2r + 1`. OpenCV leaves the positions outside the image
out; reading the nearest edge pixel there adds none that the window does not hold already. -/
def cvMorph (mx : Bool) (r : Nat) : Op := .morph mx .replicate .replicate r

end Ops

end Nfcxx.Vision
