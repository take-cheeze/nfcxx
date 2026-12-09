(* binary-trees (the benchmarks game): the minor and major GC under allocation pressure, deep recursion. *)
type tree = Empty | Node of tree * tree
let rec make d = if d = 0 then Node (Empty, Empty) else let d = d - 1 in Node (make d, make d)
let rec check = function Empty -> 0 | Node (l, r) -> 1 + check l + check r
let () =
  let n = 16 in
  let max_depth = max 6 n in
  let stretch = max_depth + 1 in
  Printf.printf "stretch tree of depth %d\t check: %d\n" stretch (check (make stretch));
  let long_lived = make max_depth in
  let d = ref 4 in
  while !d <= max_depth do
    let iters = 1 lsl (max_depth - !d + 4) in
    let c = ref 0 in
    for _ = 1 to iters do c := !c + check (make !d) done;
    Printf.printf "%d\t trees of depth %d\t check: %d\n" iters !d !c;
    d := !d + 2
  done;
  Printf.printf "long lived tree of depth %d\t check: %d\n" max_depth (check long_lived)
