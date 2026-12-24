- Rust borrow checking checks functions that are passed a struct holding references, where it refused them: a `&mut W` that is
  handed on (methods that call other methods on `self`), a by-value `W`, a `&mut &mut T`, and functions that assign `w.r` or `*w`.
  A summary says which pointers of a written argument the callee leaves alone (`(intact K OFF)`, verified), so the caller still
  knows what they refer to (`docs/notes/pathb-borrowck.md`, "Members a callee leaves alone, and deep borrows").
- A borrow or move of a whole struct conflicts with a live borrow made through a `&mut` reference inside it, as in rustc.
- `scripts/mrustc-borrowck.rb` starts mrustc from its saved library image when there is one, which takes a check from about
  1.3 s to 0.4 s with the same output.
