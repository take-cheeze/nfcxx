- mrbbc lowers bound Method objects (`method(:sym)`, `call`, `[]`, `&m`), stackful Fiber (`Fiber.new`, `resume`,
  `Fiber.yield` from any depth), `attr_*` of names known only at run time, and more core methods: `slice!`, `rotate!`,
  `tr`, `zip`, `transpose`, `unshift`, `File.extname`/`basename`, regex block forms with `$~` and `$1`..`$9`, Math,
  Struct#inspect, keyword `round(half:)`, and pack `a`/`A`/`Z`/`H`/`h`/`m`.
