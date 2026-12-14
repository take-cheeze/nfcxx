- mrbbc type facts gain an exact-instance kind: a `Class#new` result (while neither `new` nor `allocate` is the
  program's anywhere) proves its exact class, so a send on it binds the one method of the name on that class's chain
  (including its prepends and includes, in the runtime's lookup order) even when other classes define the name too.
  Binds refuse through reopened classes, unknown mixin lists, and names an accessor also defines. On the Wio game
  world no additional send binds yet (the exact receivers' sends are natives or accessors); the facts are the
  groundwork for allocation-site dispatch.
