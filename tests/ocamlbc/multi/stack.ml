type 'a t = { items : 'a list; n : int }
let empty = { items = []; n = 0 }
let push x s = { items = x :: s.items; n = s.n + 1 }
let pop s = match s.items with [] -> None | x :: r -> Some (x, { items = r; n = s.n - 1 })
let size s = s.n
let hidden = "not exported"
