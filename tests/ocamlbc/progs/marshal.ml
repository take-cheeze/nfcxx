(* Marshal with closures: the code pointer is an offset into the code array, checked against its digest. *)
let f x = x * 2
let () =
  let s = Marshal.to_string (fun y -> f y + 1) [Marshal.Closures] in
  let g : int -> int = Marshal.from_string s 0 in
  print_int (g 20); print_newline ()
let () =
  let v = ([ 1; 2; 3 ], "s", 2.5, [| Some 'c'; None |]) in
  let (l, s, f, a) : int list * string * float * char option array = Marshal.from_string (Marshal.to_string v []) 0 in
  Printf.printf "%d %s %.1f %d\n" (List.length l) s f (Array.length a)
