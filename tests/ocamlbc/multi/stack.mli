(* An interface: the abstract type and the functions the program sees. *)
type 'a t
val empty : 'a t
val push : 'a -> 'a t -> 'a t
val pop : 'a t -> ('a * 'a t) option
val size : 'a t -> int
