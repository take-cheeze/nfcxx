(* FLAGS: -I +stdlib_upstream_compatible stdlib_upstream_compatible.cma *)
(* OxCaml language extensions in bytecode: mixed blocks (MAKE_FAUX_MIXEDBLOCK), unboxed floats and ints, local
   (stack) allocation, which bytecode allocates on the heap. *)
type mixed = { name : string; x : float#; n : int64_u; tag : int }

let make i = { name = "p" ^ string_of_int i; x = Stdlib_upstream_compatible.Float_u.of_float (float_of_int i *. 0.5);
               n = Stdlib_upstream_compatible.Int64_u.of_int64 (Int64.of_int (i * 1000)); tag = i }

let show m =
  Printf.printf "%s %.2f %Ld %d\n" m.name (Stdlib_upstream_compatible.Float_u.to_float m.x)
    (Stdlib_upstream_compatible.Int64_u.to_int64 m.n) m.tag

let sum_local n =
  let local_ acc = ref 0 in
  for i = 1 to n do
    let local_ p = (i, i * 2) in
    acc := !acc + fst p + snd p
  done;
  !acc

let () =
  let ms = Array.init 5 make in
  Array.iter show ms;
  Stdlib.Gc.full_major ();
  show { (ms.(3)) with name = "copy" };
  Printf.printf "local %d\n" (sum_local 1000);
  let total = Array.fold_left (fun a m -> a +. Stdlib_upstream_compatible.Float_u.to_float m.x) 0. ms in
  Printf.printf "total %.1f\n" total
