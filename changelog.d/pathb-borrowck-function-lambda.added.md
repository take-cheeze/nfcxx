- Path B borrow checker: a `std::function` built from, or assigned, a lambda or functor, and `std::make_shared`, are
  described when what they keep cannot hold a local's address. New `functor` template mode (`pathb-containers.effects`):
  the closure's `(borrow-layout ...)` must hold only scalars that are not data pointers, function pointers, strings,
  vectors or `std::function`s of such, and structs of those, so a lambda that captures by value (`[x]`, `[s]`) may be
  returned, while a `[&]`/`[&x]` capture, a captured pointer, `std::string_view` or `this` is still refused. `make_shared<T>`
  is described (`forward` mode) when `T` itself keeps no address and every argument is a scalar, a string literal or a plain
  value. The program's own code only the contract reaches (the lambda's `operator()`, `T`'s constructor) is now checked
  (`SYSTEM_ENTER`). Tests: `tests/pathb-borrow/function_lambda/`.
