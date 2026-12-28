- Path B: a constant initializer of a class whose vtable pointer lies ahead of a non-polymorphic base (`struct D : B`
  with a `virtual` in `D` only, value-initialized or static) was refused (`unsupported init aggregate-constant`), which
  stopped OpenFOAM's `List` run-time selection tables from compiling.
