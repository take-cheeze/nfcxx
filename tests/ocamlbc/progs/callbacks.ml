(* Callbacks from C into lowered code: at_exit, finalisers, comparison functions passed to C-free sorts, Format. *)
let () =
  at_exit (fun () -> print_endline "at_exit ran");
  let r = ref 0 in
  for _ = 1 to 1000 do
    let v = ref (Array.make 10 0) in
    Gc.finalise (fun _ -> incr r) v
  done;
  Gc.full_major ();
  Gc.full_major ();
  Printf.printf "finalised %b\n" (!r > 0);
  let l = List.sort (fun a b -> compare b a) [ 3; 1; 2 ] in
  print_endline (String.concat " " (List.map string_of_int l));
  Printf.printf "%s\n" (Format.asprintf "@[<v>%a@]" (Format.pp_print_list Format.pp_print_int) [ 1; 2; 3 ])
