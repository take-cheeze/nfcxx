- mrbbc runtime: a computed send through a splat (`send(*args)`) of a rebinder's name (`define_method`, `instance_eval`,
  `send` itself, ...) is refused as the send without a splat is (`send_splat_rest` did not make `static_dyn_check`'s
  test).
