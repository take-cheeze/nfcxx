(* Unbounded recursion: the OCaml stack reaches its limit and Stack_overflow is raised, as ocamlrun does. *)
let rec f n = 1 + f (n + 1)
let () = try ignore (f 0) with Stack_overflow -> print_endline "stack overflow caught"
