(* Two compilation units with an interface, built by `nfcxx stack.ml main.ml`. *)
let () =
  let s = List.fold_left (fun s x -> Stack.push x s) Stack.empty [ 1; 2; 3 ] in
  match Stack.pop s with
  | Some (top, rest) -> Printf.printf "top %d, %d left\n" top (Stack.size rest)
  | None -> print_endline "empty"
