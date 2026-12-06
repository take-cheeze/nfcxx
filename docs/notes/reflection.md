# C++26 static reflection (`-freflection`) and AngelScript bindings from it

EDG implements P2996 (static reflection: `^^`, splices `[: :]`, `std::meta` in `<meta>`), P3394 (annotations,
`[[=value]]`), the enumerating form of P1306 expansion statements, `define_static_string`/`define_static_array` and
`std::meta::substitute`. The front end keeps it behind a flag (`--set_flag=reflection`); `nfcxx -freflection`, GCC 16's
spelling, sets it. With it, `__cpp_impl_reflection` is 202603. `^^` and `<meta>` work from `-std=c++23` (the driver's
default) too; the expansion statements (`template for`) need `-std=c++26`.

```
./nfcxx -std=c++26 -freflection app.cpp -o app          # Path B (default) or --backend=gcc
```

`lib/asbind/nfcasbind.hpp` uses it to register C++ classes, enums and functions with AngelScript (a script engine whose
host API takes declaration strings, offsets and function pointers) with no hand-written registration.

## The option

`-freflection` adds `--set_flag=reflection` to the front-end options the driver already passes on every route (the list
that carries `-Wno-narrowing`'s `--diag_warning`): `scripts/nfcxx-loop.rb` (the main loop, and so the gcc route of the
body and the freestanding route), `scripts/nfcxx-gcc-plan.rb`, `scripts/nfcxx-pathb.rb` (the Path B plan), and through
`pathb-cc.rb` to `scripts/pathb-dump.rb`, which also takes `-freflection` itself. `-fno-reflection` removes it again; a
repeated `-freflection` is kept once. `tests/reflection/run.sh` checks the default, Path B and gcc routes: the program
builds and runs with it, `^^` is refused without it and after `-fno-reflection`, the macro follows the option, `-c` then
the link, and `-fsyntax-only`.

On macOS (libc++), EDG's `<meta>` needed two front end fixes: `std::string_view` is `std::__1::basic_string_view` there,
and its `std::vector` (the result of `members_of` and the other queries), `source_location` and `strong_ordering`
are `std::__1` classes: `types.c` `is_namespace_std_or_inline_in_it`, used by `is_std_class` and `il.c`
`check_consistent_string_view_type`, accepts an inline namespace of `std`; and `meta.stdh` no longer
names a member `__unused`, a macro of `<sys/cdefs.h>`.

Not covered: `-E` hands `-std=c++26` to the host compiler, which the host's g++ 13 refuses whether or not reflection is
on; `scripts/pathb-dump-wasm.cjs` (the browser front end) does not know the option, and the k1om and cosmo routes were not
tried with it.

## Path B: `std::meta::info` at run time

A `std::meta::info` is consteval-only: a value of it means nothing at run time. EDG's lowering makes the type `void *`
and a reflection constant a null one (`lower_il.c` `lower_type`, `lower_init.c`), and the gcc backend's C has that.
Path B's IR printer did not know either (`(unsupported-type 15)`, `(unsupported const reflection)`), so a function with
a reflection kept in an object, such as a `constexpr std::meta::info` local or a local `std::meta::access_context`,
was refused (`pathb-ssa-build: not emitted: ... operator unsupported`) and the program did not build. `be/nfcxx_be.c`
now prints the type as `(ptr void)` and the constant as a null pointer, and `be/nfcxx_ir.c` lowers the constant to the
zero of its (pointer) type. `tests/cases/reflection_members.cpp` covers it, with member offsets against `offsetof`,
an overload's member pointer taken from a splice and called, enumerators, an annotation's value and a function made by
`substitute`; it runs in `tests/run.sh` on both backends. A reflection constant in a static object's initializer is
the same null pointer. `tests/pathb-ir/reflection_members.ir` (the case's IR golden; `tests/pathb-ir/run.sh` now passes a
case's `NFCXX-FLAGS`) keeps six `(unsupported init dynamic)` markers: the file-scope temporaries of `expand`'s
compile-time range, which nothing reads at run time, so the program is unaffected.

## nfcasbind (`lib/asbind`)

```cpp
#include "nfcasbind.hpp"           // -Ilib/asbind -Ibuild/angelscript/include
namespace game { enum Team { Red, Blue = 5 }; struct Vec2 { float x, y; Vec2 operator+(const Vec2 &) const; ... }; }
int failed = nfcasbind::bind_namespace<^^game>(engine);   // or bind_type<game::Vec2>(engine), bind_enum<game::Team>(engine)
```

What it registers, from reflection alone:

| AngelScript call | From |
| --- | --- |
| `RegisterEnum`, `RegisterEnumValue` | `enumerators_of`, the value by splicing the enumerator |
| `RegisterObjectType(name, sizeof, flags)` | `asOBJ_VALUE`; the `asOBJ_APP_CLASS_*` traits as `asGetTypeTraits<T>()` computes them (not constexpr in `angelscript.h`, so computed again); `asOBJ_POD` for a trivially copyable and destructible class; `asOBJ_APP_CLASS_ALLFLOATS` or `_ALLINTS` from the leaf members (bases and member classes flattened), which the x64 native calls need to pass and return a small class in registers as g++ does |
| `RegisterObjectProperty` | public non-static data members with a script type, at `offset_of` |
| `RegisterObjectMethod` | public member functions, each overload through `&[:m:]` (no casts), `const` kept; operators as `opAdd`, `opSub`, `opNeg`, `opMul`, `opDiv`, `opMod`, `opEquals`, `opAddAssign` ..., `opIndex`, `opCall` |
| `RegisterObjectBehaviour(asBEHAVE_CONSTRUCT)` | each public constructor but copy and move: a placement-new wrapper made by `substitute(^^construct, {T, parameter types...})` |
| copy constructor, destructor, `opAssign` | for a class that is not POD, from the type traits |
| `RegisterGlobalFunction` | static member functions (in a namespace named after the class: `Vec2::unit_x()`) and the namespace's free functions |

Types: `bool`, the integers by size (`int8` ... `uint64`), `float`, `double`, `std::string` as `string` (the
`scriptstdstring` add-on), and the enums and classes by name. `const T &` and `T &&` parameters are `&in`, `T &` is
`&out`; parameter names are not passed (a C++ name can be a script keyword such as `out`). A member whose type has no
script spelling (pointers, `char`, containers) is left out, as are private and protected members and anything annotated
`[[=nfcasbind::skip]]`; `[[=nfcasbind::rename{"dot"}]]` gives a script name. Each call returns the number of
registrations the engine refused; its message callback says why.

Not mapped: reference types (`asOBJ_REF`, handles `@`, reference counting), templates (only their instances could be
bound), default arguments (`has_default_argument` says there is one, not its value), `&inout` and pointer parameters,
global variables, conversion operators and `opCmp` from `<=>`.

`scripts/setup-angelscript.sh` builds AngelScript 2.38.0 (the upstream SDK as Debian and Ubuntu package it, from the
Ubuntu archive, SHA-256 pinned) with the host g++ into `build/angelscript`. `tests/angelscript/run.sh` builds
`tests/angelscript/game.cpp` with nfcxx on both backends against it and compares the output with `expected.txt`: two
enums' values, a POD all-floats class returned by value through the native calls (`opAdd`, `opNeg`, a static member),
an overload set, a renamed method, a non-POD class with a `std::string` member and a nested class member, a `&out`
parameter, free functions, the script's writes seen by the host, and the skipped class, skipped, private and pointer
members absent from the engine. It reports SKIP when the source cannot be downloaded.

## EDG gaps met on the way

Each was met writing `nfcasbind`; the header works around them, and the commit that added it did not change EDG.

1. **Only enumerating expansion statements.** `template for (constexpr auto x : {a, b, c})` works; iterating over a
   range (`template for (constexpr info m : std::define_static_array(members_of(...)))`, even over a `constexpr
   std::array`) is refused with `expected a "{"`. `<meta>` has the alternative the header uses:
   `[:std::meta::expand(range):] >> [&]<std::meta::info m> { ... };` (a lambda per element: no `break` or `return` out of
   the loop).
2. **`?:` on `std::string` prvalues at compile time.** `std::string d = b ? std::string("ab") : std::string("cd");`
   and then growing `d` past the small-string buffer fails in a constant evaluation with "attempt to access expired
   storage" (probably libstdc++'s small-string pointer left pointing into the temporary). Assigning in `if`/`else`
   works, as do a plain return and `+`.
3. **`^^T` of a type parameter set from a splice.** In `template <class T> void f()`, instantiated as
   `f<typename[:m:]>()` from inside an `expand` lambda, `^^T` used inside a lambda of `f` is an "invalid reflection";
   `dealias(^^T)` is valid (the header's `detail::self<T>()`). Separately, `has_identifier(^^T)` is false for a type
   parameter even where `identifier_of(^^T)` works.
4. **A function template found through a using-directive.** `substitute(^^construct, ...)` where `construct` is found
   by `using namespace detail;` gives an invalid reflection; `^^detail::construct` works.
5. **A consteval call as an argument inside an `expand` lambda.** `e->RegisterEnumValue(n, cstr(script_name(v)), ...)`
   inside the lambda made the whole `operator>>` an immediate function ("attempt to access run-time storage" for `e`);
   the same value in a `constexpr` local first works. Not reduced further.
6. **An unnamed class in `members_of` of a namespace.** Once, `members_of(^^game, ...)` listed a `struct game::<unnamed>`
   with no counterpart in the source (at the line of a class with a `std::string` member); `has_identifier` filters it.
   Not reproduced in isolation.

And one that is not about reflection, on the gcc backend: in a function template, a lambda that uses a
`static constexpr const char *n = "E";` of the enclosing function together with another string literal was emitted as C
with two local string objects of the same name (`redefinition of '_ZZZ1f...Es'`): EDG numbers a literal in the function
that scans it, and the folded `"E"` kept the enclosing function's number inside the lambda. EDG's lowering now gives such
a literal a number of its own (`lower_il.c` `get_variable_for_string_constant`);
`tests/cases/string_literal_folded_into_lambda.cpp` covers it.
