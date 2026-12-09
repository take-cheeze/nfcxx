(* FLAGS: -alert -unsafe_effects *)
(* Effect handlers (OCaml 5 / OxCaml): PERFORM, CONTINUE, DISCONTINUE, REPERFORMTERM, fiber returns. *)
open Effect
open Effect.Deep

type _ Effect.t += Ask : int -> int Effect.t | Log : string -> unit Effect.t

(* Values flow back through continue; the handler's value case gets the body's result. *)
let sum_asks n =
  match_with
    (fun () -> let s = ref 0 in for i = 1 to n do s := !s + perform (Ask i) done; !s)
    ()
    { retc = (fun v -> v * 10);
      exnc = raise;
      effc = (fun (type a) (e : a Effect.t) ->
        match e with
        | Ask i -> Some (fun (k : (a, _) continuation) -> continue k (i * i))
        | _ -> None) }

(* Nested handlers: an inner handler forwards what it does not handle (REPERFORMTERM). *)
let nested () =
  let log = Buffer.create 16 in
  let r =
    try_with
      (fun () ->
        try_with
          (fun () -> perform (Log "a"); let x = perform (Ask 5) in perform (Log "b"); x + 1)
          ()
          { effc = (fun (type a) (e : a Effect.t) ->
              match e with
              | Ask i -> Some (fun (k : (a, _) continuation) -> continue k (i + 100))
              | _ -> None) })
      ()
      { effc = (fun (type a) (e : a Effect.t) ->
          match e with
          | Log s -> Some (fun (k : (a, _) continuation) -> Buffer.add_string log s; continue k ())
          | _ -> None) }
  in
  Printf.printf "nested %d %s\n" r (Buffer.contents log)

(* discontinue raises inside the fiber; the fiber's handler catches it. *)
exception Stop of int
let disc () =
  let r =
    try_with
      (fun () -> try perform (Ask 1) with Stop n -> n + 1000)
      ()
      { effc = (fun (type a) (e : a Effect.t) ->
          match e with
          | Ask _ -> Some (fun (k : (a, _) continuation) -> discontinue k (Stop 7))
          | _ -> None) }
  in
  Printf.printf "discontinue %d\n" r

(* An exception escaping the fiber reaches the handler's exnc. *)
let escape () =
  match_with (fun () -> if perform (Ask 0) = 0 then failwith "out" else 1) ()
    { retc = (fun v -> v);
      exnc = (fun e -> print_endline ("exnc " ^ Printexc.to_string e); -1);
      effc = (fun (type a) (e : a Effect.t) ->
        match e with Ask i -> Some (fun (k : (a, _) continuation) -> continue k i) | _ -> None) }

(* Generators: a continuation resumed later, from outside the handler that captured it. *)
type 'a step = Done | Yield of 'a * (unit -> 'a step)
type _ Effect.t += Yield_eff : int -> unit Effect.t
let gen f =
  match_with f ()
    { retc = (fun () -> Done);
      exnc = raise;
      effc = (fun (type a) (e : a Effect.t) ->
        match e with
        | Yield_eff v -> Some (fun (k : (a, _) continuation) -> Yield (v, fun () -> continue k ()))
        | _ -> None) }
let rec drain acc = function Done -> List.rev acc | Yield (v, k) -> drain (v :: acc) (k ())

(* An unhandled effect is Effect.Unhandled. *)
let unhandled () = try perform (Log "x") with Unhandled _ -> print_endline "unhandled"

(* Many fibers: each one's stack is allocated and freed. *)
let many () =
  let t = ref 0 in
  for i = 1 to 20000 do t := !t + sum_asks (i mod 7) done;
  Printf.printf "many %d\n" !t

let () =
  Printf.printf "sum %d\n" (sum_asks 10);
  nested ();
  disc ();
  Printf.printf "escape %d\n" (escape ());
  let l = drain [] (gen (fun () -> for i = 1 to 5 do perform (Yield_eff (i * 3)) done)) in
  print_endline (String.concat " " (List.map string_of_int l));
  unhandled ();
  many ();
  (* Deep recursion inside a fiber grows the fiber's stack. *)
  let rec deep n = if n = 0 then 0 else 1 + deep (n - 1) in
  Printf.printf "deep %d\n" (match_with (fun () -> deep 200000 + perform (Ask 1)) ()
    { retc = (fun v -> v); exnc = raise;
      effc = (fun (type a) (e : a Effect.t) ->
        match e with Ask i -> Some (fun (k : (a, _) continuation) -> continue k i) | _ -> None) })
