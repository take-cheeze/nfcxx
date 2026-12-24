- The Rust borrow check (`scripts/mrustc-borrowck.rb`) covers much more of the standard library: `vec![..]`, subslices (`&v[1..]`,
  `split_at_mut`), mutable iterators, `Vec` and `Box` of structs, enums, `&mut T` and other containers, `impl Display` and derived
  Debug, `format!`, `clone`, and `?`. Containers are modelled with their elements inside, and a function's
  summary follows from a table of what it does with references.
