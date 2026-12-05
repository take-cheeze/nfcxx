- mrbbc lowers `Fiber.current` (the root fiber on the root) and `Fiber#transfer` with mruby-fiber's semantics: values both
  ways, transfers to the root and back, the end of a transferred fiber returning to the root, and mruby's FiberErrors.
