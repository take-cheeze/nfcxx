(* Partial application, over-application, closures over closures, mutual recursion, labels and optional args. *)
let add3 a b c = a + b + c
let p = add3 1
let q = p 2
let twice f x = f (f x)
let compose f g x = f (g x)
let rec even n = n = 0 || odd (n - 1)
and odd n = n <> 0 && even (n - 1)
let make_counter () = let c = ref 0 in fun () -> incr c; !c
let opt ?(x = 10) ?y z = x + z + (match y with Some v -> v | None -> 0)
let rec loop acc n = if n = 0 then acc else loop (acc + n) (n - 1)
let curry_many a b c d e f g = a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g
let ret_fun x = if x > 0 then (fun a b -> a * b + x) else (fun a b -> a - b - x)
let () =
  Printf.printf "%d %d %d\n" (q 3) (p 10 20) (add3 4 5 6);
  Printf.printf "%d\n" (twice (twice (fun x -> x * 3)) 1);
  Printf.printf "%d\n" ((compose (( + ) 1) (( * ) 2)) 10);
  Printf.printf "%b %b\n" (even 1000) (odd 777);
  let c1 = make_counter () and c2 = make_counter () in
  ignore (c1 ()); ignore (c1 ());
  Printf.printf "%d %d\n" (c1 ()) (c2 ());
  Printf.printf "%d %d %d\n" (opt 1) (opt ~x:2 3) (opt ~y:100 1);
  Printf.printf "%d\n" (loop 0 10_000_000);
  let pa = curry_many 1 2 3 in
  let pb = pa 4 5 in
  Printf.printf "%d %d\n" (pb 6 7) (curry_many 7 6 5 4 3 2 1);
  Printf.printf "%d %d\n" (ret_fun 3 4 5) (ret_fun (-1) 4 5);
  let fs = List.map (fun k -> fun x -> x + k) [1; 2; 3] in
  Printf.printf "%s\n" (String.concat " " (List.map (fun f -> string_of_int (f 100)) fs));
  let apply_all = List.fold_left (fun acc f -> f acc) 0 [ ( + ) 5; ( * ) 3; (fun x -> x - 1) ] in
  Printf.printf "%d\n" apply_all
