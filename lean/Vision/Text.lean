import Vision.Fuse

/-!
The text interface: `Nfcxx.Vision.run`. This file is not proved. It reads the filters, calls `compile`, which is, and
prints the nodes it answers.

A request is `H W` and then a filter a line, in the order they are applied to an image of `H` rows and `W` columns:

    negate, hflip, vflip, transpose       crop Y X H W           border KIND TOP BOTTOM LEFT RIGHT
    table V0 ... V255                     threshold KIND T MAX   (KIND: binary, binary_inv, trunc, tozero, tozero_inv)
    ff.convolution KIND R M S B K...      vf_convolution, `(2R+1)^2` weights, `rdiv = M / 2^S`, `bias = B / 2^S`
    ff.erosion, ff.dilation               vf_neighbor, all neighbours, no threshold
    cv.gaussian N, cv.blur R              cv2.GaussianBlur((N, N), 0), cv2.blur((2R+1, 2R+1))
    cv.filter2d R D K...                  cv2.filter2D with the kernel `K / D`
    cv.erode R, cv.dilate R               with a rectangle of `2R + 1`

KIND of a border: `reflect101`, `reflect`, `replicate`, `wrap`, `ffmpeg`. ffmpeg's `convolution` has the last by its source
(6.1.1), but there are builds with `reflect101`: one pixel at the right edge tells (`tests/lean-pathb/vision/check.py`).

The answer is `error: REASON`, or `ok H W` with the size of
the result and lines in the order of the graph. The input is `v0`, a uint8 tensor of shape `[1, 1, H, W]`, and the result
the output of the last node (`v0` when there is none).

    i NAME TYPE DIM,DIM,... V V ...       an initializer; for `f32` the one value is `M S`, for `M / 2^S`
    n OP OUTPUT INPUT ... ; ATTR=V,V ...  a node
-/

namespace Nfcxx.Vision

def words (s : String) : List String := (s.splitOn " ").filter (fun w => w != "")

def readInts : List String → Array Int → Option (List Int)
  | [], out => some out.toList
  | w :: ws, out => match w.toInt? with
    | some v => readInts ws (out.push v)
    | none => none

def square (n : Nat) : Nat → List Int → List (List Int)
  | 0, _ => []
  | k + 1, l => l.take n :: square n k (l.drop n)

def readBorder (s : String) : Option Border :=
  if s = "reflect101" then some .reflect101 else if s = "reflect" then some .reflect
  else if s = "replicate" then some .replicate else if s = "wrap" then some .wrap
  else if s = "ffmpeg" then some .ffmpeg else none

/-- A filter that takes numbers only. -/
def readOp (h w : Nat) (name : String) (a : List Int) : Option Op :=
  if name = "table" then some (.point a)
  else match a with
  | [] =>
    if name = "negate" then some Ops.negate
    else if name = "hflip" then some (Ops.hflip h w)
    else if name = "vflip" then some (Ops.vflip h w)
    else if name = "transpose" then some .transpose
    else if name = "ff.erosion" then some (Ops.ffMorph false)
    else if name = "ff.dilation" then some (Ops.ffMorph true)
    else none
  | [n] =>
    if name = "cv.gaussian" then Ops.cvGaussian n.toNat
    else if name = "cv.blur" then some (Ops.cvBlur n.toNat)
    else if name = "cv.erode" then some (Ops.cvMorph false n.toNat)
    else if name = "cv.dilate" then some (Ops.cvMorph true n.toNat)
    else none
  | n :: d :: k =>
    let r := n.toNat
    if name = "cv.filter2d" then
      -- a power of two, or the float sums of OpenCV are not exact
      if 0 < d && d ≤ 65536 && 65536 % d = 0 then some (Ops.cvFilter2D r (square (2 * r + 1) (2 * r + 1) k) d.toNat) else none
    else match k with
    | s :: b :: k' =>
      match k' with
        | [] => if name = "crop" then some (Ops.crop n.toNat d.toNat s.toNat b.toNat) else none
        | _ => none
    | _ => none

/-- The numbers a filter is given must be as many as it uses: `readOp` would drop the rest of a kernel. -/
def kernelSize (name : String) (a : List Int) : Bool :=
  let r := (a.getD 0 0).toNat
  let n := (2 * r + 1) * (2 * r + 1)
  if name = "cv.filter2d" then a.length == n + 2
  else true

def readLine (h w : Nat) (line : String) : Option Op :=
  match words line with
  | [] => none
  | name :: args =>
    if name = "ff.convolution" then
      match args with
      | [] => none
      | kind :: rest => match readBorder kind, readInts rest #[] with
        | some bd, some (n :: m :: s :: b :: k) =>
          let r := n.toNat
          if k.length = (2 * r + 1) * (2 * r + 1) then
            some (Ops.ffConvolution bd r (square (2 * r + 1) (2 * r + 1) k) m s.toNat b)
          else none
        | _, _ => none
    else if name = "threshold" || name = "border" then
      match args with
      | [] => none
      | kind :: rest => match readInts rest #[] with
        | none => none
        | some a => match a with
          | [t, m] => if name = "threshold" then Ops.threshold kind t m else none
          | [t, b, l, r] => if name = "border" then
              match readBorder kind with
              | some k => some (Ops.border k h w t.toNat b.toNat l.toNat r.toNat)
              | none => none
            else none
          | _ => none
    else match readInts args #[] with
      | none => none
      | some a => if a.any (fun v => decide (v < 0)) && (name = "crop" || name = "cv.blur") then none
        else if kernelSize name a then readOp h w name a else none

def readOps : Nat → Nat → List String → List Op → Except String (List Op)
  | _, _, [], out => .ok out.reverse
  | h, w, l :: ls, out => match readLine h w l with
    | some o => if okOp h w o then readOps (outH h w o) (outW h w o) ls (o :: out)
        else .error ("does not apply to this size: " ++ (l.take 60).copy)
    | none => .error ("not a filter: " ++ (l.take 60).copy)

/-! ### Printing -/

def joined (sep : String) (l : List String) : String := sep.intercalate l

def ints (l : List Int) : String := joined " " (l.map toString)
def nats (l : List Nat) : String := joined " " (l.map toString)

def initLine (name type dims vals : String) : String := "i " ++ name ++ " " ++ type ++ " " ++ dims ++ " " ++ vals
def nodeLine (op out : String) (ins : List String) (attrs : String) : String :=
  "n " ++ op ++ " " ++ out ++ " " ++ joined " " ins ++ " ; " ++ attrs

/-- One value of rank 0. -/
def scalar (name type : String) (v : Int) : String := initLine name type "-" (toString v)
def list64 (name : String) (l : List Nat) : String := initLine name "i64" (toString l.length) (nats l)

/-- Node number `i` with the newest values `env` (names), as lines. -/
def printNode (i : Nat) (env : List String) (channels : Nat) (nd : Node) : List String :=
  let out := "v" ++ toString i
  let c (s : String) : String := out ++ s
  let x := env.getD 0 ""
  match nd with
  | .point .not => [nodeLine "BitwiseNot" out [x] ""]
  | .point (.clip lo hi) => [scalar (c "lo") "u8" lo, scalar (c "hi") "u8" hi, nodeLine "Clip" out [x, c "lo", c "hi"] ""]
  | .point (.step t lo hi) => [scalar (c "t") "u8" t, scalar (c "lo") "u8" lo, scalar (c "hi") "u8" hi,
      nodeLine "Greater" (c "g") [x, c "t"] "", nodeLine "Where" out [c "g", c "hi", c "lo"] ""]
  | .point (.affine m s zx zy) => [initLine (c "m") "f32" "-" (toString m ++ " " ++ toString s), scalar (c "zx") "u8" zx,
      initLine (c "one") "f32" "-" "1 0", scalar (c "zy") "u8" zy,
      nodeLine "DequantizeLinear" (c "f") [x, c "m", c "zx"] "", nodeLine "QuantizeLinear" out [c "f", c "one", c "zy"] ""]
  | .point (.table t) => [initLine (c "t") "u8" (toString t.length) (ints t), nodeLine "Cast" (c "i") [x] "to=6",
      nodeLine "Gather" out [c "t", c "i"] "axis=0"]
  | .gather2 idx => [list64 (c "i") idx, nodeLine "Gather" out [x, c "i"] "axis=2"]
  | .gather3 idx => [list64 (c "i") idx, nodeLine "Gather" out [x, c "i"] "axis=3"]
  | .slice2 s n ref => [list64 (c "s") [s], list64 (c "e") [s + n], list64 (c "a") [2],
      nodeLine "Slice" out [env.getD ref "", c "s", c "e", c "a"] ""]
  | .slice3 s n ref => [list64 (c "s") [s], list64 (c "e") [s + n], list64 (c "a") [3],
      nodeLine "Slice" out [env.getD ref "", c "s", c "e", c "a"] ""]
  | .halo3 l r => [list64 (c "l") l, list64 (c "r") r, nodeLine "Gather" (c "x") [x, c "l"] "axis=3",
      nodeLine "Gather" (c "y") [x, c "r"] "axis=3", nodeLine "Concat" out [c "x", x, c "y"] "axis=3"]
  | .reshape a b d e => [list64 (c "s") [a, b, d, e], nodeLine "Reshape" out [x, c "s"] ""]
  | .transpose => [nodeLine "Transpose" out [x] "perm=0,1,3,2"]
  | .ext mx n => [nodeLine (if mx then "Max" else "Min") out (env.take (n + 1)) ""]
  | .qconv r q =>
    let n := toString (2 * r + 1)
    let k := joined " " (q.weights.map ints)
    [initLine (c "k") "i8" (joined "," [toString channels, "1", n, n]) (joined " " (List.replicate channels k)),
      initLine (c "b") "i32" (toString channels) (joined " " (List.replicate channels (toString q.bias))),
      initLine (c "one") "f32" "-" "1 0", scalar (c "z") "u8" 0, scalar (c "zk") "i8" 0,
      initLine (c "d") "f32" "-" (toString q.d ++ " " ++ toString q.t),
      nodeLine "QLinearConv" out [x, c "one", c "z", c "k", c "one", c "zk", c "d", c "z", c "b"]
        ("group=" ++ toString channels)]

def channelsOf (now : Nat) : Node → Nat
  | .reshape _ b _ _ => b
  | _ => now

def printNodes : List Node → Nat → List String → Nat → List String → List String
  | [], _, _, _, out => out.reverse
  | n :: ns, i, env, ch, out =>
    printNodes ns (i + 1) (("v" ++ toString i) :: env) (channelsOf ch n) ((printNode i env ch n).reverse ++ out)

def dims : Nat → Nat → List Op → Nat × Nat
  | h, w, [] => (h, w)
  | h, w, o :: os => dims (outH h w o) (outW h w o) os

/-- One request. -/
def answer (request : String) : String :=
  match (request.splitOn "\n").filter (fun l => l != "") with
  | [] => "error: empty request"
  | head :: lines => match words head with
    | [a, b] => match a.toNat?, b.toNat? with
      | some h, some w =>
        if h = 0 || w = 0 then "error: an empty image" else
        match readOps h w lines [] with
        | .error e => "error: " ++ e
        | .ok ops => match compile h w ops with
          | none => "error: a kernel has no exact QLinearConv"
          | some ns =>
            let d := dims h w ops
            joined "\n" (("ok " ++ toString d.1 ++ " " ++ toString d.2) :: printNodes ns 1 ["v0"] 1 [])
      | _, _ => "error: the first line is the size, H W"
    | _ => "error: the first line is the size, H W"

end Nfcxx.Vision
