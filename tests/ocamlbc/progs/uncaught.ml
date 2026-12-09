(* An uncaught exception: the message on stderr and exit status 2, as ocamlrun. *)
exception Oops of string
let () = print_endline "before"; flush stdout; raise (Oops "bad")
