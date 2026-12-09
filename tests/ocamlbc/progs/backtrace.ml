(* FLAGS: -g *)
(* Backtraces of ocamlc -g: the debug events are appended to the executable, and the pcs on the OCaml stack are the
   interpreter's, so Printexc and the uncaught-exception handler print the same locations as ocamlrun. *)
exception Oops of string
let f x = if x > 2 then raise (Oops "deep") else x
let rec g n = if n = 0 then f 5 else 1 + g (n - 1)
let () =
  Printexc.record_backtrace true;
  (try ignore (g 3) with e -> print_endline (Printexc.to_string e); Printexc.print_backtrace stdout);
  (try ignore (List.nth [1] 5) with e -> Printexc.print_backtrace stdout; ignore e);
  ignore (g 2)
