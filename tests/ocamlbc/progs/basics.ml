(* Integers, floats, strings, lists, Printf. *)
let rec fib n = if n < 2 then n else fib (n - 1) + fib (n - 2)
let () =
  Printf.printf "fib 27 = %d\n" (fib 27);
  Printf.printf "%d %d %d %d\n" (7 / 2) (-7 / 2) (7 mod -2) (-7 mod 2);
  Printf.printf "%d %d %d\n" (1 lsl 62) (-1 lsr 1) (-16 asr 2);
  Printf.printf "%d %d\n" (max_int + 1 = min_int |> Bool.to_int) (0x55 lxor 0xff);
  Printf.printf "%.6f %g %e %s\n" (sqrt 2.) (1. /. 3.) 12345.678 (string_of_float 0.1);
  Printf.printf "%b %c %S %x %o %08.3f|%-5d|%5s|\n" true 'z' "q\"t" 255 8 3.14159 42 "ab";
  let l = List.init 10 (fun i -> i * i) in
  Printf.printf "%s\n" (String.concat "," (List.map string_of_int l));
  Printf.printf "sum %d len %d rev-head %d\n" (List.fold_left ( + ) 0 l) (List.length l) (List.hd (List.rev l));
  let s = String.init 26 (fun i -> Char.chr (97 + i)) in
  Printf.printf "%s %s %d %s\n" (String.uppercase_ascii s) (String.sub s 3 5) (String.index s 'q')
    (String.concat "|" (String.split_on_char 'e' "aebecede"));
  Printf.printf "%s\n" (string_of_int (int_of_string "-12345") ^ " " ^ Int64.to_string (Int64.mul 3000000000L 7L));
  Printf.printf "%ld %nd %Lx\n" (Int32.add Int32.max_int 1l) (Nativeint.of_int 99) 0xdeadbeefcafeL;
  Printf.printf "%f %f %f\n" (floor (-2.5)) (Float.round 2.5) (float_of_int 7 /. 2.);
  Printf.printf "%B %B %B\n" (compare 1.0 nan = -1) (nan = nan) ("abc" < "abd")
