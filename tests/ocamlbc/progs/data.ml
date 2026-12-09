(* Records, variants, polymorphic variants, float records and arrays, mutable fields, pattern matching, lazy. *)
type shape = Circle of float | Rect of float * float | Tri of { a : float; b : float; c : float } | Dot
type pt = { x : float; y : float }
type 'a tree = Leaf | Node of 'a tree * 'a * 'a tree
type acct = { name : string; mutable bal : int }
let area = function
  | Circle r -> 3.14159 *. r *. r
  | Rect (w, h) -> w *. h
  | Tri { a; b; c } -> let s = (a +. b +. c) /. 2. in sqrt (s *. (s -. a) *. (s -. b) *. (s -. c))
  | Dot -> 0.
let rec insert x = function
  | Leaf -> Node (Leaf, x, Leaf)
  | Node (l, v, r) as n -> if x < v then Node (insert x l, v, r) else if x > v then Node (l, v, insert x r) else n
let rec to_list = function Leaf -> [] | Node (l, v, r) -> to_list l @ (v :: to_list r)
let color = function `Red -> "red" | `Green -> "green" | `Rgb (r, g, b) -> Printf.sprintf "#%02x%02x%02x" r g b
let () =
  List.iter (fun s -> Printf.printf "%.3f\n" (area s)) [ Circle 1.; Rect (2., 3.); Tri { a = 3.; b = 4.; c = 5. }; Dot ];
  let p = { x = 1.5; y = -2. } in
  let q = { p with y = 4. } in
  Printf.printf "%.1f %.1f %.1f\n" q.x q.y (p.x +. p.y);
  let fa = Array.make 5 1.5 in
  fa.(2) <- 10.;
  Printf.printf "%.1f %d\n" (Array.fold_left ( +. ) 0. fa) (Array.length fa);
  let t = List.fold_left (fun t x -> insert x t) Leaf [ 5; 3; 8; 1; 4; 7; 9; 2; 6 ] in
  print_endline (String.concat " " (List.map string_of_int (to_list t)));
  let a = { name = "ann"; bal = 10 } in
  a.bal <- a.bal + 32;
  Printf.printf "%s %d\n" a.name a.bal;
  print_endline (String.concat "," (List.map color [ `Red; `Rgb (255, 128, 0); `Green ]));
  let z = lazy (print_endline "forced"; 42) in
  Printf.printf "%d %d\n" (Lazy.force z) (Lazy.force z);
  let arr = [| "c"; "a"; "b" |] in
  Array.sort compare arr;
  print_endline (String.concat "" (Array.to_list arr));
  let by = Bytes.of_string "hello" in
  Bytes.set by 0 'J';
  print_endline (Bytes.to_string by);
  let m = [| [| 1; 2 |]; [| 3; 4 |] |] in
  Printf.printf "%d\n" (m.(0).(1) + m.(1).(0));
  match Some (3, "x") with Some (n, s) when n > 2 -> Printf.printf "%s%d\n" s n | _ -> ()
