(* The primitives lowered inline: array and string access with their bounds checks, float arithmetic, caml_modify. *)
let () =
  let a = Array.init 10 (fun i -> i * i) in
  Printf.printf "%d %d\n" a.(3) (Array.fold_left ( + ) 0 a);
  (try ignore a.(10) with Invalid_argument m -> print_endline m);
  (try a.(-1) <- 0 with Invalid_argument m -> print_endline m);
  let strs = Array.make 3 "" in
  strs.(1) <- String.make 3 'x';
  strs.(2) <- strs.(1) ^ "y";
  print_endline (String.concat "/" (Array.to_list strs));
  let poly arr i = arr.(i) in
  let fa = [| 1.5; 2.5 |] in
  Printf.printf "%.1f %s %d\n" (poly fa 1) (poly [| "p"; "q" |] 0) (poly [| 7 |] 0);
  let set arr i v = arr.(i) <- v in
  set fa 0 9.25; set strs 0 "zero";
  Printf.printf "%.2f %s\n" fa.(0) strs.(0);
  (try set fa 5 1. with Invalid_argument m -> print_endline ("float " ^ m));
  let s = "hello" in
  Printf.printf "%c %d\n" s.[4] (String.length s);
  (try ignore s.[5] with Invalid_argument m -> print_endline m);
  let b = Bytes.make 4 'a' in
  Bytes.set b 3 'z';
  (try Bytes.set b 4 'q' with Invalid_argument m -> print_endline m);
  print_endline (Bytes.to_string b);
  let x = ref 1.0 in
  for i = 1 to 20 do x := (!x *. 1.5) -. (float_of_int i /. 4.) +. (-. 0.125) done;
  Printf.printf "%.6f %b %b %b %b\n" !x (!x > 1.) (!x <= 1.) (nan = nan) (nan <> nan);
  Printf.printf "%b %b %b\n" (1. < nan) (nan >= 1.) (0. = -0.);
  let m = Array.make_matrix 3 3 0 in
  for i = 0 to 2 do for j = 0 to 2 do m.(i).(j) <- i * 3 + j done done;
  Printf.printf "%d\n" (Array.fold_left (fun acc r -> acc + Array.fold_left ( + ) 0 r) 0 m);
  let big = Array.make 1000 [] in
  for i = 0 to 999 do big.(i) <- [ i ] done;
  Gc.minor ();
  Printf.printf "%d\n" (List.hd big.(999))
