- mrbbc takes less C stack: a constant lookup matches class names in place instead of in name buffers, a method's block
  records share one slot, and the rare paths of a yield, a raise and a constant read have frames of their own.
