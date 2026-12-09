(* Deep non-tail recursion: the OCaml stack grows (caml_realloc_stack) while regions run. *)
let rec build n = if n = 0 then [] else n :: build (n - 1)
let rec sum = function [] -> 0 | x :: r -> x + sum r
let () =
  let l = build 500_000 in
  Printf.printf "%d %d\n" (List.length l) (sum l);
  let l2 = List.map (fun x -> x + 1) l in
  Printf.printf "%d\n" (List.fold_right ( + ) l2 0)
