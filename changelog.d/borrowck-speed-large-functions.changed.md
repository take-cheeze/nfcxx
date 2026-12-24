- The Path B borrow checker's time on a large function grows with its size and no longer much faster: states share the entries of
  the locals that did not change. A Rust `main` of 48 statements that build containers, structs and enums takes 2.6 s of CPU
  instead of 289 s, and one of 400 takes 33 s. The diagnostics are the same.
