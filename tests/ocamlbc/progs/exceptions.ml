(* try/with, exceptions raised by C primitives and the runtime, re-raise, finally, nesting. *)
exception Mine of int * string
let safe_div a b = try a / b with Division_by_zero -> -1
let () =
  Printf.printf "%d %d\n" (safe_div 10 2) (safe_div 1 0);
  (try ignore (List.assoc 3 [ (1, 2) ]) with Not_found -> print_endline "not found");
  (try ignore (Array.make 3 0).(5) with Invalid_argument m -> print_endline ("invalid: " ^ m));
  (try ignore (String.get "abc" 10) with Invalid_argument m -> print_endline ("invalid: " ^ m));
  (try failwith "boom" with Failure m -> print_endline ("failure: " ^ m));
  (try raise (Mine (7, "seven")) with Mine (n, s) -> Printf.printf "mine %d %s\n" n s);
  let r = ref [] in
  (try
     Fun.protect ~finally:(fun () -> r := "finally" :: !r) (fun () ->
       try raise Exit with Exit -> r := "inner" :: !r; raise (Mine (1, "x")))
   with Mine _ -> r := "outer" :: !r);
  print_endline (String.concat "," (List.rev !r));
  let rec deep n = if n = 0 then raise (Mine (n, "deep")) else 1 + deep (n - 1) in
  (try ignore (deep 10000) with Mine (n, s) -> Printf.printf "%s %d\n" s n);
  let h = Hashtbl.create 16 in
  Hashtbl.replace h "a" 1;
  Printf.printf "%d %s\n" (Hashtbl.find h "a") (match Hashtbl.find_opt h "b" with None -> "none" | Some _ -> "some");
  (try ignore (int_of_string "zz") with Failure m -> print_endline m);
  let count = ref 0 in
  for i = 1 to 100000 do
    try if i mod 3 = 0 then raise Exit else incr count with Exit -> ()
  done;
  Printf.printf "count %d\n" !count;
  print_endline (Printexc.to_string (Mine (3, "p")));
  match raise_notrace Not_found with
  | () -> ()
  | exception Not_found -> print_endline "notrace caught"
