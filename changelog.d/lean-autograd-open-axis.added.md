- Proved autograd: slices, zero pads and single places along an axis whose size is only known at run time
  (`logits[:, :-1]`, `x[:, -1]`), by two new proved instructions (`drop`, `pad`) and sizes written `L-1`.
  docs/notes/lean-pathb.md, "The ends of an axis whose size is not known".
