- Proved autograd: slices, zero pads, `Concat`, `Gather` of constant places and `Split` along or before an axis whose
  size is only known at run time (`logits[:, :-1]`, `x[:, -3:]`), by two new proved instructions (`drop`, `pad`) and
  sizes written `L-1`. docs/notes/lean-pathb.md, "Parts of an axis whose size is not known".
