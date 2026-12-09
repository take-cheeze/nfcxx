(* Objects and classes: GETPUBMET, GETDYNMET, inheritance, self, virtual methods. *)
class virtual shape name = object (self)
  method virtual area : float
  method name : string = name
  method describe = Printf.sprintf "%s with area %.2f" self#name self#area
end
class square s = object
  inherit shape "square"
  method area = s *. s
end
class circle r = object
  inherit shape "circle"
  method area = 3.14159 *. r *. r
  method! name = "round " ^ "circle"
end
class counter = object
  val mutable n = 0
  method incr = n <- n + 1; n
end
let () =
  List.iter (fun s -> print_endline s#describe) [ (new square 2. :> shape); (new circle 1. :> shape) ];
  let c = new counter in
  ignore c#incr; ignore c#incr;
  Printf.printf "%d\n" c#incr;
  let o = object method x = 3 method y = "y" end in
  Printf.printf "%d %s\n" o#x o#y;
  let objs = [ object method v = 1 end; object method v = 2 end ] in
  Printf.printf "%d\n" (List.fold_left (fun a o -> a + o#v) 0 objs)
