(* Allocation pressure: the minor and major GC run while lowered code holds values on the OCaml stack. *)
module M = Map.Make (Int)
let () =
  let m = ref M.empty in
  for i = 0 to 200_000 do m := M.add (i * 7919 mod 100_003) i !m done;
  Printf.printf "map %d %d\n" (M.cardinal !m) (M.find 5 !m);
  let h = Hashtbl.create 1 in
  for i = 0 to 100_000 do Hashtbl.replace h (string_of_int i) (Array.make (i mod 7) i) done;
  Printf.printf "tbl %d %d\n" (Hashtbl.length h) (Array.length (Hashtbl.find h "12345"));
  let l = List.init 300_000 (fun i -> (i, float_of_int i)) in
  let s = List.fold_left (fun acc (_, f) -> acc +. f) 0. l in
  Printf.printf "sum %.0f\n" s;
  let big = Array.init 1000 (fun i -> Array.make 1000 (float_of_int i)) in
  Printf.printf "big %.1f\n" big.(999).(999);
  let buf = Buffer.create 1 in
  for i = 0 to 50_000 do Buffer.add_string buf (string_of_int i) done;
  Printf.printf "buf %d\n" (Buffer.length buf);
  Gc.compact ();
  let sorted = List.sort compare (List.init 100_000 (fun i -> (i * 31337) mod 100_000)) in
  Printf.printf "sorted %d %d\n" (List.hd sorted) (List.nth sorted 99_999);
  let a = Array.init 100_000 (fun i -> -i) in
  Array.sort compare a;
  Printf.printf "arr %d %d\n" a.(0) a.(99_999);
  (* a block bigger than Max_young_wosize, built by MAKEBLOCK in the major heap *)
  let w = Weak.create 4 in
  Weak.set w 0 (Some (ref 1));
  Gc.full_major ();
  Printf.printf "done %b\n" (Weak.check w 1)
