(* Unboxed floats in the lowering: floats kept in registers inside a block, boxed when stored, captured or raised past. *)
type r = { mutable a : float; b : int; mutable c : float }
type m = { name : string; mutable v : float; n : int }

let sum_sq n =
  let s = ref 0. in
  for i = 1 to n do let x = float_of_int i in s := !s +. (x *. x) -. (x /. 3.) done;
  !s

let make_pairs n = List.init n (fun i -> let f = float_of_int i *. 0.5 in (f, f +. 1., i))

let closures () =
  let fs = List.init 5 (fun i -> let x = sqrt (float_of_int i) in let y = x *. 2. in fun z -> x +. y +. z) in
  List.map (fun f -> f 1.5) fs

let bounds a i = try let x = a.(i) +. 1. in let y = a.(i + 1) *. x in y with Invalid_argument m -> -1. -. float_of_int (String.length m)

let handler x =
  let y = x *. 3. in
  let z = ref (y +. 1.) in
  (try z := !z +. (if x > 2. then raise Exit else x) with Exit -> z := !z -. y);
  !z

let libm x = [ sqrt x; exp (x /. 10.); log (x +. 1.); sin x; cos x; tan (x /. 7.); floor x; ceil x; abs_float (-.x);
               atan x; atan2 x 3.; x ** 1.5; Float.of_int (int_of_float (x *. 10.)) ]

let records () =
  let r = { a = 1.5; b = 7; c = 2.25 } in
  for _ = 1 to 1000 do r.a <- r.a +. r.c *. 0.001; r.c <- r.c -. r.a *. 0.0001 done;
  let m = { name = "m"; v = r.a; n = r.b } in
  m.v <- m.v +. float_of_int m.n;
  (r.a, r.c, m.v, m.name)

let alloc_heavy () =
  (* Many boxed floats in flight across minor collections. *)
  let acc = ref [] in
  for i = 0 to 20000 do
    let f = float_of_int i in
    let t = (f, f *. 2., [| f; f +. 1. |], Some (f -. 1.)) in
    if i mod 1000 = 0 then acc := t :: !acc
  done;
  List.fold_left (fun s (a, b, arr, o) -> s +. a +. b +. arr.(0) +. arr.(1) +. (match o with Some x -> x | None -> 0.)) 0. !acc

let cmp () = [ 1.5 < 2.5; 2. <= 2.; nan = nan; nan <> nan; 3. > 1.; 1. >= 2.; compare 1.5 1.5 = 0; Float.equal nan nan ]

let () =
  Printf.printf "%.6f\n" (sum_sq 1000);
  List.iter (fun (a, b, i) -> Printf.printf "%g %g %d; " a b i) (make_pairs 5); print_newline ();
  List.iter (Printf.printf "%.4f ") (closures ()); print_newline ();
  let a = [| 1.; 2.; 3. |] in
  Printf.printf "%g %g %g\n" (bounds a 0) (bounds a 2) (bounds a 5);
  Printf.printf "%g %g\n" (handler 1.) (handler 5.);
  List.iter (Printf.printf "%.6f ") (libm 2.75); print_newline ();
  let (x, y, z, n) = records () in Printf.printf "%.6f %.6f %.6f %s\n" x y z n;
  Printf.printf "%.1f\n" (alloc_heavy ());
  List.iter (fun b -> print_string (if b then "t" else "f")) (cmp ()); print_newline ();
  let fa = Array.make 10 0.5 in
  for i = 1 to 9 do fa.(i) <- fa.(i - 1) *. 1.5 +. Float.of_int i done;
  Printf.printf "%.4f %d\n" (Array.fold_left (+.) 0. fa) (Hashtbl.hash fa.(3));
  Printf.printf "%s\n" (string_of_float (-. (fa.(9) /. 0.)))
