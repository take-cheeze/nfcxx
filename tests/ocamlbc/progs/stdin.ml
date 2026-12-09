(* Standard input and Sys.argv. *)
let () =
  let n = ref 0 and total = ref 0 in
  (try
     while true do
       let l = input_line stdin in
       incr n;
       total := !total + String.length l
     done
   with End_of_file -> ());
  Printf.printf "%d lines %d bytes; %d args\n" !n !total (Array.length Sys.argv)
