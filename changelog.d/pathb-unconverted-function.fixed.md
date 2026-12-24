- `scripts/pathb-ssa-build` reports a function that it could not convert as not emitted (status 3); it left the function out
  of the assembly with status 0, which showed only as an undefined symbol at the link.
