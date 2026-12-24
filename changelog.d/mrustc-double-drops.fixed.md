- Rust programs built through mrustc no longer drop a value twice when it is moved out of a `Box` (`let x = *b;`), nor when a
  function with conditional drops is inlined into a loop.
