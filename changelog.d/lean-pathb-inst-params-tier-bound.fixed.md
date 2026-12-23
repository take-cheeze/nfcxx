- Lean frontend: a definition that keeps an instance parameter is compiled (`List.head!`, `getLast!`, `Array.back!`:
  `Inhabited` is never specialized away, and the exporter refused them); `panic` prints Lean's message and returns
  the default; and a tier-eligible function with index 256 or more no longer writes past the runtime's call-count
  arrays (memory corruption in any module that large). `tests/lean-pathb/selfhost/run.sh` passes again.
  docs/notes/lean-pathb.md.
