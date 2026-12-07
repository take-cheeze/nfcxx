# C++26 static reflection (`-freflection`) and AngelScript bindings from it

EDG implements P2996 (static reflection: `^^`, splices `[: :]`, `std::meta` in `<meta>`), P3394 (annotations,
`[[=value]]`), P1306 expansion statements (enumerating, and iterating over a constant range; not destructuring),
`define_static_string`/`define_static_array` and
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

On macOS (libc++), EDG's `<meta>` needed front end fixes: `std::string_view` is `std::__1::basic_string_view` there,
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
| `RegisterEnum`, `RegisterEnumValue` | `enumerators_of`, the value by splicing the enumerator; an enum declared in a class is registered in the class's namespace (`Door::Open`). AngelScript 2.38's enum values are `int` (`RegisterEnumValue(type, name, int)`; no underlying type): an enum of an unsigned type of `int`'s size is registered with each value as the `int` of the same bits (`0x80000000u` is `-2147483648` to the script and the same value again to C++); one of a type wider than `int` is not registered (one refusal counted, and an error given to the message callback: "enum 'Wide' not registered: its type is wider than int") and has no script type, so what uses it is left out, rather than its values truncated and its objects read and written as 4 bytes |
| a class declared in a class | registered, with its members, in the outer class's namespace (`Inventory::Slot`) when it is public |
| `RegisterObjectType(name, sizeof, flags)` | a value type: `asOBJ_VALUE`; the `asOBJ_APP_CLASS_*` traits as `asGetTypeTraits<T>()` computes them (not constexpr in `angelscript.h`, so computed again); `asOBJ_POD` for a trivially copyable and destructible class; `asOBJ_APP_CLASS_ALLFLOATS` or `_ALLINTS` from the leaf members (bases, member classes and unions flattened: `std::optional<int>`'s payload is all integral), which the x64 native calls need to pass and return a small class in registers as g++ does. A class annotated `[[=nfcasbind::ref]]`: `asOBJ_REF`; `[[=nfcasbind::nocount]]`: `asOBJ_REF \| asOBJ_NOCOUNT`; `[[=nfcasbind::scoped]]`: `asOBJ_REF \| asOBJ_SCOPED`; `[[=nfcasbind::nohandle]]`: `asOBJ_REF \| asOBJ_NOHANDLE` |
| `asBEHAVE_ADDREF`, `asBEHAVE_RELEASE` | a `ref` class's `add_ref()`/`release()` (or `AddRef()`/`Release()`, its own or a base's), registered with the type name so that any declaration can take `T &inout` |
| scoped reference types | a class annotated `[[=nfcasbind::scoped]]` (`asOBJ_SCOPED`): the script owns each object it makes (its constructors are factories, `Buffer b("a", 1);`, a list factory too) and the engine deletes it at the end of its scope or with the script object holding it, through `asBEHAVE_RELEASE` (`delete`; no `asBEHAVE_ADDREF`). There are no handles: a pointer to it is not mapped, a `const T &` parameter is `const T &in` and a `T &` one `T &out` (as for a value type: the engine may pass a copy, or an object it made and assigns back after the call; AngelScript takes no `&inout` without handles), a parameter by value is `const T &in` copied into the C++ parameter (`arg_conv`), a result by value a new object the script owns, `T@` (the one handle a scoped type has: `ret_conv`, `new T(std::move(r))`), a `T &` result `T &`. Its copy assignment is `opAssign(const T &in)` (`a = b;`). A callback or interface method with a scoped type by value is not mapped |
| nohandle reference types | a class annotated `[[=nfcasbind::nohandle]]` (`asOBJ_NOHANDLE`): objects the host owns and the script reaches only as global properties (a namespace variable of it: `Clock clock;` the script's `clock.tick()`) or a `T &` result; no factories, no counting, no handles, and no parameters of it (the engine takes neither `&inout` nor, workably, `&in`/`&out`: it would make or free an object) |
| `asBEHAVE_GET_WEAKREF_FLAG` | a counted reference type with a `weakref_flag()` (or `GetWeakRefFlag()`) member returning the `asILockableSharedBool *` it owns: `int &f()`, so that scripts can hold `weakref<T>` and `const_weakref<T>` (the weakref add-on, `RegisterScriptWeakRef`), which give `null` once the object is gone. `nfcasbind::weakref_counted` is a base with `add_ref`/`release` and the flag (made on first use with `asCreateLockableSharedBool`, set when the last reference is released, before the delete, released by the destructor); `nfcasbind::gc_counted` has the same flag, so a garbage collected type takes weak references too (set when the collector frees it) |
| `RegisterObjectProperty` | public non-static data members with a script type, at `offset_of`, those of public non-virtual bases too (at the base's offset plus the member's); a pointer to a `nocount` class is a handle property. A member of a virtual base has no fixed offset: it is a pair of property accessors (`int get_id() const property`, `void set_id(int) property`, by value, no setter for a `const` one) through a wrapper (`field_access`) |
| `RegisterObjectMethod` | public member functions, a base's too unless the class declares one of the same name (as C++ hides it), each overload through `&[:m:]` converted to a member pointer of the class (the conversion adds a base's offset; a virtual function still dispatches), or, for a member of a virtual base (which has no such conversion), through a wrapper called with the object first (`prefix_method`), the counting behaviours too; a virtual base shared by several bases (a diamond) gives its members once; `const` kept; `get_x()`/`set_x()` as the accessors of the property `x`; operators as `opAdd`, `opSub`, `opNeg`, `opMul`, `opDiv`, `opMod`, `opAnd`, `opOr`, `opXor`, `opShl`, `opShr`, `opCom`, `opPreInc`, `opPreDec`, `opEquals`, the compound assignments (`opAddAssign` ... `opShrAssign`), `opIndex`, `opCall`; postfix `++`/`--` as `opPostInc`/`opPostDec` (through a wrapper passing the `int`, a virtual base's too); conversion functions as `opImplConv` (`opConv` when `explicit`), to a pointer as `opImplCast`/`opCast` |
| `opCmp` | a value type for which `std::three_way_comparable<T>` holds: `a <=> b` as -1, 0 or 1 (the script's `<`, `<=`, `>`, `>=`); else one with `<`: from `a < b` and `b < a` |
| free operators | an operator function of the namespace whose first operand is a bound value type: a method of it called with the object first (`asCALL_CDECL_OBJFIRST`, through a wrapper, so the function can take it by value); otherwise, whose last is: the reversed method (`opMul_r`, `asCALL_CDECL_OBJLAST`). The other operand and the result convert as `conv_call` converts them (`Path operator/(const Path &, std::string_view)` is `Path opDiv(const string &in) const`, `operator+(std::string_view, const Path &)` `opAdd_r`, a `std::vector<int>` operand `const array<int> &in`, a `std::function` one the funcdef's handle, registered with it) |
| `RegisterObjectBehaviour(asBEHAVE_CONSTRUCT)` | a value type's public constructors but copy and move: a placement-new wrapper made by `substitute(^^construct, {T, parameter types...})` |
| `asOBJ_GC` and the collector's behaviours | a class annotated `[[=nfcasbind::gc]]` (a counted reference type): `asBEHAVE_GETREFCOUNT`, `_SETGCFLAG`, `_GETGCFLAG` from its `ref_count()`, `set_gc_flag()` and `gc_flag()` (`nfcasbind::gc_counted` is a base with them and `add_ref`/`release`; any `add_ref`/`release` clears the flag); `asBEHAVE_ENUMREFS` and `_RELEASEREFS` generated from its fields (private too, a base's too) that are pointers to counted types or `std::vector`s of them, each given to `GCEnumCallback` or released and cleared, then the class's own `enum_refs(asIScriptEngine *)` / `release_refs(asIScriptEngine *)` for references held otherwise. Its factories tell the collector of each new object (`NotifyGarbageCollectorOfNewObject`, with the type info of the calling script's engine); an object the host makes is not tracked unless the host does that |
| `asBEHAVE_FACTORY` | a `ref` class's public constructors but copy and move: `new T(...)` (made by `substitute(^^make, ...)`), counted once by the constructor; a `nocount` class has none |
| `asBEHAVE_LIST_CONSTRUCT`, `asBEHAVE_LIST_FACTORY` | list initialization (`Poly p = {1, 2, 3};`, `Bag@ b = {1.5, 2.5};`, `{repeat E}`) from a public constructor whose first parameter (the others defaulted) is a `std::initializer_list<E>`, a `std::span<const E>` (dynamic extent) or a `std::vector<E>` (by value, `const &` or `&&`; also the `array<E>` constructor it is anyway), in that order of preference when a class has several (the engine takes one): a value type's list constructor (`list_construct`, with the object first), a counted reference type's list factory (`list_make`, which tells the collector of a garbage collected one, as `make` does). `E` is a script value type (a primitive, an enum, `string`, a bound value class, which the engine default-constructs and assigns in its buffer, so it needs a default constructor unless POD) or a pointer to a reference type (`Bag@`, not counted for the C++ side). The wrapper copies the elements out of the engine's buffer (an `asUINT` count, then the elements at multiples of 4 bytes when they are 4 bytes or more and packed when smaller, so an 8-byte one is 4 bytes off its alignment: read with `memcpy`, or copy-constructed in place for a non-trivial class) into the parameter. A `std::initializer_list` cannot be made with a length known at run time: one is made for each length up to `NFCASBIND_LIST_MAX` (16 unless defined before the include; `std::initializer_list<E>{at(0), ..., at(n - 1)}`), and a longer list raises a script exception without constructing (null from a factory); `std::span` and `std::vector` take any length. A list of lists is the inner type's own list constructor (`Shape s = {{1, 2}, {3}};`) |
| copy constructor, destructor, `opAssign` | for a value type that is not POD, from the type traits. A reference type's own copy assignment (user-provided, public) is its `opAssign` (`T &opAssign(const T &in)`, the script's value assignment through handles `a = b;`, where `@a = b;` assigns the handle); an implicit or defaulted one is not, as it would copy the reference count too |
| `opImplCast`, `opCast` | between a reference type and a public base (virtual too) of the same kind: the handle converts to the base's implicitly, and back with `cast<Monster>(e)` (a `dynamic_cast`) when the base is polymorphic |
| `RegisterGlobalFunction` | static member functions (in a namespace named after the class: `Vec2::unit_x()`) and the namespace's free functions |
| nested namespaces | `bind_namespace<^^game>` binds the namespaces declared in `game` too, each into the script namespace of its name under the engine's default namespace (`game::geo::Point` is `geo::Point`, or `app::geo::Point` when bound with `app` as the default namespace); an unnamed namespace's members with those of the namespace around it; one annotated `[[=nfcasbind::skip]]` is left out. All names are registered before any member, across the namespaces. A declaration names a class or enum of a namespace under the bound one by its script namespace in full (`type_name` marks the C++ namespace, and `qualify` rewrites it at registration time, when the default namespace is known: AngelScript resolves a qualified name from the global namespace, not from the current one, and takes no leading `::`), and other ones by their plain name. In `array<T>` the name stays plain (AngelScript takes no qualified subtype there), so an array of a type of another namespace is found only from that namespace or one inside it |
| `RegisterGlobalProperty` | the namespace's variables with a script type (`const` kept), and objects of a `nocount` class. A variable of a smart pointer type to a counted type (a `std::shared_ptr`, `nfcasbind::ref_ptr`, user intrusive pointer or a `std::optional` of one; not a `unique_ptr`) is a pair of global property accessors instead (`RegisterGlobalFunction`, `Node@ get_current() property` and, not for a `const` one, `void set_current(Node@) property`, through `variable_accessor`), converting as a result and a parameter do (the engine cannot store a handle into the C++ object): the script reads `current.name` and assigns `@current = Node("c")`; a `shared_ptr` not backed by its object's count is refused when read (a script exception), and the setter leaves the variable unchanged when the conversion raised one |
| conversion wrappers | a function, method, free operator, constructor or factory with a `const char *`, `std::string_view`, `std::vector<T>` (another sequence container), `std::array`, `std::span`, map, `std::optional`, `std::pair`, `std::function` or value-type pointer parameter (or such a result) is registered through `conv_call` (`obj_first`/`obj_last` for an operator, `construct`/`make` for a constructor or factory, whose handles, `T@+`, pass as they are), which converts each argument and the result between the script's and the C++ type; the others are registered directly. All the arguments are converted first (`call_converted`, each into a temporary living for the call); when a conversion raised a script exception (a `std::array` of the wrong length, a dictionary value of another type) the C++ function is not called and nothing is written back (an `&inout` vector, `std::array`, span or dictionary keeps what the script had), and the wrapper returns a result the engine never reads, as the script stops at the exception (or its `catch` runs): a value-initialized one (0, `null`, an empty string, a default-constructed value class, which the engine destroys as it destroys any object a function returns with an exception set; the generic call's `gen_result` does the same), a reference to storage nothing reads; a constructor constructs nothing (the engine frees the memory without destroying it), a factory returns `null`. A function whose result's script type cannot be value-initialized (a value class without a default constructor) is still called: there is no way to return without a value |
| pointers to value types | a `T *` parameter where `T` is a value type with a script type (a primitive, an enum, `string`, a bound value class; not `void` or `char`) is `T &inout`, and a `const T *` one `const T &in`, on functions, methods, static member functions, free operators, constructors and factories: the address of the object the script's reference refers to is the pointer (`arg_conv`, so natively and generically alike). A C++ null cannot be passed (a script reference is never null). `&inout` of a value type needs the engine property `asEP_ALLOW_UNSAFE_REFERENCES` (AngelScript refuses the declaration otherwise): set it before binding, else a function with a `T *` parameter (its default-argument overloads too) is left out, as an unmapped one is; a `const T *` one is bound either way. A `T *` result to a value type is not mapped (nothing would say who owns the object or how long it lives), nor a pointer data member or a pointer to a pointer. A callback's (`std::function`'s) `T *` parameter is the script function's `T &inout` (`const T &in` for a `const T *`; the funcdef named `_inout` after it, `T &out` being another signature), the host's object passed by address (`SetArgAddress`): the script function changes it in place. It needs `asEP_ALLOW_UNSAFE_REFERENCES` as a function's does (else the function taking or returning such a callback, or the data member holding one, is left out); a C++ null is refused: the script function is not run, the calling script gets a script exception (`null pointer for a callback's reference parameter`) and the callback returns a value-initialized result |
| `RegisterFuncdef` | a `std::function<R(A...)>` parameter (by value or `const` reference): the funcdef `R fn_R_A...(A...)` (named after its types, `fn_int_int`; a vector (another sequence container too), `std::array` or `std::span` is `array_T`, a map with `std::string` keys `dictionary`, a `std::pair<A, B>` `pair_A_B`, another map `map_K_V`, a handle (a `std::optional<T *>` and a smart pointer to a counted type too) `T_h`, a `std::optional<T>` `optional_T`, a reference parameter `_in` or `_out` after its script type (`_inout` for a pointer to a value type, `T &inout`), so one script signature has one name; registered once per namespace), and the parameter is its handle; the script passes a function or a lambda (`apply(function(v) { return v + 1; }, 1)`). The C++ side gets a `std::function` that keeps the script function (counted) and runs it in a context from the engine's pool (`RequestContext`), nested when a script is running, with `const char *`/`std::string_view` arguments as strings, vectors, `std::array`s and `std::span`s as arrays, maps as dictionaries and a `std::optional<T *>` as its handle (`set_cb_arg`; an `array<T> &inout` or `dictionary &inout` copied back into the vector, `std::array` or map after the call, a `std::span<T>`'s elements into what it views, its length kept), and a vector, `std::array`, map or `std::optional<T *>` result converted from the array, dictionary or handle the script returned (`get_ret`; by value only). A `std::array` the script resized or returned at another length, or a dictionary value of another type, is not copied back (a value-initialized result) and raises a script exception in the calling script, when one runs; a script exception is passed on to the calling script. A callback kept by the host and called with no script running converts the same way (the engine is the script function's) |
| `std::function` result | a function or method returning a `std::function` (by value or `const` reference) returns the funcdef's handle, `fn_int_int @` (not an auto handle: one reference goes to the script). A `std::function` holding a script function (one the script gave) returns that function, counted once more (`echo(f) is f`); one holding a native callable returns a new delegate (`CreateDelegate`) of an object of the hidden reference type `nfcasbind_native` (no factory; registered in each script namespace with such a funcdef, with a method per C++ signature having the funcdef's signature) holding a copy of the `std::function`, whose method calls it through `conv_call`. The delegate counts the object, which is deleted with the last delegate. Such a delegate given back to C++ (a parameter, a setter) is unwrapped to the `std::function` it holds (no context in between). An empty `std::function` is `null` |
| `std::function` data member | a public non-reference data member: property accessors `fn_int_int @get_x() const property` and `void set_x(fn_int_int @) property` (none for a `const` one), through `callback_field`, the getter converting as a result does and the setter as a parameter does; the script sets it with `@obj.x = f;` (a lambda too) and calls what it reads back |
| container data members | a public non-reference data member that is a `std::vector`, `std::array`, map, `std::optional<T *>`, smart pointer to a counted type or `std::optional` of one (below) with a script type: property accessors `array<int>@ get_x() const property` and `void set_x(const array<int> &in) property` (`dictionary@` / `const dictionary &in` for a map, `T@+` for an optional handle) through `container_field`, the getter converting the field as a result does (a new array or dictionary: a copy, so `obj.x.insertLast(1)` or `obj.x[0] = 1` changes the copy, not the field; assign the whole property instead) and the setter as a parameter does, leaving the field unchanged when the conversion raised a script exception (a `std::array` of the wrong length, a dictionary value of another type). No setter for a `const` field, nor for one holding pointers to a counted type (`std::vector<Item *>`, `std::optional<Item *>`: the field would keep handles the C++ side does not count; the class adds them through its methods). On a value type, a reference type, and a member of a virtual base alike |
| `std::array<T, N>` | `array<T>` as `std::vector<T>` is (`T` default-constructible; handles too): `const array<T> &in` for a parameter by value or `const` reference, `array<T> &inout` for a non-`const` reference (written back, the script's array then N long), `array<T>@` for a result, accessors for a data member. An array of another length raises a script exception (`std::array of 3 elements given an array of 2`), and the function is not called (above, conversion wrappers; an `array<T> &inout` keeps its length and elements) |
| `std::span` parameters | a `std::span<const T>` parameter, by value or `const` reference, is `const array<T> &in`, a `std::span<T>` one `array<T> &inout`: the span views a copy of the script's array (a `bool[]` for `bool`) that the wrapper's temporary keeps for the call, written back element by element after it for a span of non-`const` `T` (the length stays). `T` as for `std::vector` (`std::span<Item *const>` is `array<Item@>`). A span of fixed extent (`std::span<const int, 3>`) is the same, its length checked as a `std::array`'s: an array of another length raises a script exception (`std::span of 3 elements given an array of 2`) and the function is not called (an `&inout` array keeps its elements). Not as a result (what a span views belongs to the function) or a data member |
| more sequence containers | `std::deque<T>`, `std::list<T>`, `std::set<T>`, `std::multiset<T>`, `std::unordered_set<T>` and `std::unordered_multiset<T>` (any comparator, hash or allocator; `seq_element`, `seq_of`) are `array<T>` exactly as `std::vector<T>` is: `const array<T> &in` for a parameter by value, `const` or rvalue reference, `array<T> &inout` for a non-`const` reference (copied back), `array<T>@` for a result, property accessors for a data member, callbacks' parameters and results both ways, `T` as for a vector (handles, shared_ptrs and ref_ptrs too). A set's array is in the set's order (sorted for `std::set`, unspecified for an unordered one); an array given for a set is inserted element by element, so `std::set` and `std::unordered_set` collapse its duplicates (`{4, 4, 5}` is two elements) and the multisets keep them. The garbage collector follows handles in all of them (a garbage collected class's `std::list<Node *>` field), as in a vector |
| containers of containers | the element conversion is recursive (`elem_from`, `elem_set`): a sequence container or `std::array` of sequence containers or `std::array`s is an array of the inner arrays' handles (`std::vector<std::vector<int>>` is `array<array<int>@>`, `std::deque<std::vector<std::string>>` `array<array<string>@>`, `std::vector<std::array<int, 2>>` `array<array<int>@>` with each inner length checked), one of maps with `std::string` keys `array<dictionary@>`; a dictionary's value may be a container too (`std::map<std::string, std::vector<int>>` is a dictionary holding `array<int>@`, a map of maps a dictionary of `dictionary@`; an array or dictionary the script stores by value or by handle, one of another type raising the script exception of a dictionary value of another type). Into the script each inner container is a new array (of the outer array's subtype) or dictionary; from it a `null` inner handle is an empty container. An array type a dictionary value needs is found by declaration from the engine's default namespace, else from the script namespace of the innermost element's type (`array<Spot>` from `geo`) |
| `dictionary` | `std::map<std::string, V>` and `std::unordered_map<std::string, V>` (any comparator, hash, allocator) are the dictionary add-on's `dictionary` (`RegisterScriptDictionary`; `<scriptdictionary.h>` on the include path): `const dictionary &in` for a parameter by value, `const` reference or `&&`, `dictionary &inout` for a non-`const` reference (cleared and refilled from the map after the call), `dictionary@` for a result (a new one, its references counted once: the engine takes it over), accessors for a data member. `V`: `bool`; an integer or enum (stored as the dictionary's `int64`, read back as the dictionary's `get` converts: a `double` truncated, a `bool` 0 or 1); `float` or `double` (its `double`); `std::string`; a bound value class that can be default-constructed and assigned (by its type id, kept in `type_infos` per engine by `bind_class_name`; the dictionary keeps a copy); a pointer to a reference type (a handle: the C++ side does not count it, as in an array of handles, valid while the dictionary keeps it for the call; storing one into a dictionary counts it); a container (an array's or a dictionary's handle, below: containers of containers). A value of another type raises a script exception (`dictionary value 's' is not of the map's value type`), and the function is not called (as for `std::array`; a `dictionary &inout` keeps its values) |
| `std::optional<T *>` | of a reference type: T's handle (`T@+`, `T@` for a `nocount` one), as a parameter by value or `const` reference and as a result; `std::nullopt` and a null pointer in it are `null`, and `null` is `std::nullopt` |
| `std::optional<T>` of a value type | of a primitive, an enum, `std::string`, a bound value class or a script template's instance (T copyable): the value type `optional<T>`, an explicit specialization (`RegisterObjectType("optional<int>", sizeof, asOBJ_VALUE \| asOBJ_APP_CLASS_CDAK)`) of the script template `optional<class T>` (registered as a class template's is, with the same template callback, in the global namespace as `array<T>` is; the engine registers a specialization only in its template's namespace, so the subtype is named there in full, `optional<geo::Point>`, while declarations spell it as `array<T>`'s, `optional<Point>` from `geo`). Each `std::optional<T>` that a declaration `bind_namespace` or `bind_type` registers uses (a parameter, result, data member, variable, funcdef parameter or result, array element, an instance's subtype; found by walking those declarations' types at compile time, `namespace_optionals`, `class_optionals`) is registered once per engine and subtype script type (the engine's user data keeps the list: a class bound into two script namespaces is two subtypes), before the declarations (an instance's after the instances). Its members: constructors `()`, `(const T &in)` (a `T` converts implicitly: `f(5)`, `optional<int> o = 5;`) and copy, `opAssign` from `optional<T>` and from `T`, `bool has_value() const`, `T &value()` and `const T &value() const` (a script exception, "empty optional", on an empty one, which the script can catch), `T value_or(const T &in) const`, `void reset()`, and `opEquals` with `optional<T>` and with `T` when `T` has `==`. Its objects are the `std::optional<T>` itself: a data member is a property at its offset (`p.age.value() += 1` changes the field), a `const std::optional<T> &` parameter `const optional<T> &in`, a `std::optional<T> &` one `optional<T> &inout` (the function may read and write it; it needs `asEP_ALLOW_UNSAFE_REFERENCES`, as a pointer to a value type does, else the function is left out), a reference result `optional<T> &`. By value (a parameter or result, a virtual base's field accessors) it goes through the converting wrappers as a `boxed<std::optional<T>>`, the optional in a class that is not trivially copyable, so it is passed and returned in memory as the type's flags say: a trivially copyable `std::optional<double>` would be returned in an SSE and an integer register, which AngelScript's native calls cannot describe. Callbacks take and return it (`fn_optional_int_optional_int`, `_inout` for a reference), and `std::vector<std::optional<int>>` is `array<optional<int>>` |
| `std::pair<A, B>` | the value type `pair<A, B>`, an explicit specialization of the script template `pair<class T1, class T2>` registered as `optional<T>` is (once per engine and subtypes, for each `std::pair` a bound declaration uses, discovered with the optionals; `A` and `B` as an optional's subtype: a primitive, an enum, `string`, a bound value class, a script template's instance or another value template, copyable), whose objects are the `std::pair` itself: `first` and `second` are properties at their offsets (`p.first = 4;`, a data member's `bag.tag.second = "nine"` writes the field), constructors `()` (both default-constructible), `(const A &in, const B &in)` and copy, `opAssign`, `opEquals` when `A` and `B` have `==` and `opCmp` when both have `<=>`. Parameters by value through the converting wrappers (`boxed<O>`, as an optional: `std::pair<int, int>` is trivially copyable, so g++ would pass it in registers), `const &` as `const pair<A, B> &in`, `&` as `pair<A, B> &inout` (with `asEP_ALLOW_UNSAFE_REFERENCES`), results by value and reference, callbacks (`fn_string_pair_int_string`), `std::vector<std::pair<std::string, int>>` as `array<pair<string, int>>`, a pair of a pair, an optional of a pair. `std::tuple` is not mapped |
| maps with other keys | `std::map<K, V>` and `std::unordered_map<K, V>` (the default comparator, hash and allocator) whose `K` is not `std::string` (those are dictionaries) are the value types `map<K, V>` and `unordered_map<K, V>`, explicit specializations of the script templates `map<class K, class V>` and `unordered_map<class K, class V>` registered as `optional<T>` is (`K` and `V` as an optional's subtype, `V` default-constructible too), whose objects are the C++ map: `V &opIndex(const K &in)` (a new key gets a value-initialized `V`, as C++'s `m[k]`), `const V &opIndex(const K &in) const` (a missing key a script exception, `key not in map`), `bool exists(const K &in) const`, `bool delete(const K &in)`, `uint size() const`, `bool isEmpty() const`, `void clear()`, `array<K>@ keys() const` and `array<V>@ values() const` (in the map's order: iteration is over `keys()`), copy and assignment, `opEquals` when `V` has `==`. Passed as `pair<A, B>` is (by value through `boxed`, `&` as `&inout`), a data member a property written in place (`bag.names[7] = "seven"`), in arrays, callbacks (`fn_void_map_int_string_inout`) and a native `std::function` returning one. A map whose `V` is a container (`std::map<int, std::vector<int>>`) is not mapped |
| smart pointers | to a counted reference type T (`[[=nfcasbind::ref]]` or `gc`): `std::shared_ptr<T>`, `nfcasbind::ref_ptr<T>`, a user's intrusive pointer type (below) and, as a result only, `std::unique_ptr<T>` (its default deleter) are T's plain handle `T@` (`const T@` for one to `const T`; not an auto handle, so the reference goes with the handle), through the converting wrappers (`smart_kind`, container kind 5). The object's own count (its `add_ref()`/`release()`, the type's `asBEHAVE_ADDREF`/`_RELEASE`) is what keeps it alive for every holder: a `shared_ptr` made of a script handle takes over the handle's reference in its control block (deleter `nfcasbind::counted_deleter`, which releases it when the last copy goes), so the host may keep it after the script dropped its handles, and the script's handles keep the object after the host dropped its `shared_ptr`s; a `shared_ptr` given to the script counts the object once more for the handle. That needs the `shared_ptr` to be count-backed (`nfcasbind::count_backed(p)`: its deleter is `counted_deleter`, as for one made of a script handle, by `nfcasbind::share(p)` (counting the object once more; `share(p, nfcasbind::adopt)` taking over a reference the caller holds) or by `nfcasbind::make_shared<T>(args...)`): one made by `std::make_shared` or with a default or another deleter would delete the object when the host's last copy goes whatever handles the script still holds, so it is refused (a script exception, "std::shared_ptr not backed by its object's count", and a null handle; as a data member's value, an element of a returned array (no array), or a callback's argument (the callback is not run, the exception in the calling script)). `nfcasbind::ref_ptr<T>` is an intrusive pointer (`add_ref()` on copy, `release()` on destruction; `ref_ptr<T>(p)` counts once more, `ref_ptr<T>(p, nfcasbind::adopt)` takes over, `nfcasbind::make_ref<T>(args...)` makes one, `detach()` gives its reference away): safe both ways. A `std::unique_ptr<T>` result gives the script the reference it owned (a new `T` starts counted once); `make_shared` and `make_ref` tell the collector of a new garbage collected object as a factory does. Parameters by value, `const` or rvalue reference (`null` an empty pointer), results by value or `const` reference, data members as property accessors (`Node@ get_x() const property`, `void set_x(Node@) property`), `std::function` parameters and results both ways (named as a handle's, `fn_string_Node_h`, the funcdef shared with a `T *` callback of the same script signature), a factory's or constructor's parameters, `std::vector` of `shared_ptr`s or `ref_ptr`s as `array<T@>` (each handle counted; in, out, a callback's), native and generic alike. The garbage collector follows `ref_ptr` and user intrusive pointer fields (and vectors of them) as it does pointers; not `shared_ptr` ones (below). A user's intrusive pointer is a specialization of a class template annotated `[[=nfcasbind::intrusive_ptr]]` (`template <class T> class [[=nfcasbind::intrusive_ptr]] counted`; EDG shows a class template's annotations on its specializations once they are instantiated, gap 11, which `instantiated` does first) that keeps the protocol (`intrusive_protocol`): its first template argument is the counted type it points to, `P()` is null, `P(T *)` counts the object once more, `get()` gives the `T *` without counting, copies (construction and assignment) count once more and destruction releases one, all through the object's own count (the `add_ref()`/`release()` or `AddRef()`/`Release()` the bound type registers), and an optional `P(T *, nfcasbind::adopt_t)` takes over a reference the caller holds. It maps as `ref_ptr` does (`smart_kind` 4): a handle becomes one by `P(h, adopt)`, or by `P(h)` and then releasing the handle's reference; a `P` given to the script counts once more. One without the protocol (no `get()`, say) is no smart pointer, and what uses it is left out. `std::optional<P>` of a `shared_ptr`, `ref_ptr` or intrusive pointer P (container kind 6) is the same nullable handle `T@`: `std::nullopt` and an optional holding an empty pointer are both `null` to the script, and `null` from the script is `std::nullopt` (not an optional holding an empty pointer); a parameter by value, `const` or rvalue reference, a result by value or `const` reference, a data member's property accessors, a namespace variable's, callbacks and interface methods alike |
| arrays of handles | `std::vector<T *>` of a reference type (counted or `nocount`, not a pointer to `const`) is `array<T@>`: `const array<T@> &in` for a parameter or `const` reference, `array<T@> &inout` for a non-`const` reference (copied back), `array<T@>@` for a result, a callback's parameter and result too. The C++ side does not count the handles (like `T@+`): a vector made from an array holds the array's handles uncounted, valid while the array keeps them for the call; storing the vector's pointers into an array (`SetValue`) counts each one, and replacing or removing an element releases it. A function keeping a pointer counts it itself. The new array's type is the called function's result type (`GetSystemFunction`), else found by declaration |
| `RegisterInterface`, `RegisterInterfaceMethod` | a class annotated `[[=nfcasbind::script_interface]]` (abstract, with a virtual destructor): a script interface, registered with the names, whose methods are its public pure virtual functions (a base's too) whose types pass as they are (no converted type but a smart pointer to a counted type or a `std::optional` of one, by value or `const` reference, and as a result by value, `T@` as in the table's "smart pointers" row; no reference or pointer result; a handle parameter is a plain `T@`, as an interface method takes no auto handle); script classes implement it (`class Wander : Behavior { ... }`). Its proxy is a class of the same namespace (or class) deriving from `nfcasbind::script_proxy<T>` (found by reflection, not registered itself), which the user writes, since C++26 cannot declare overrides from reflection (no member injection): each pure virtual function overridden by `return call<^^T::f>(args...);`. `call<M>` runs the interface method M was registered as (its function kept per engine) on the script object in a context from the engine's pool, which finds the script class's method; a script exception is passed on to the script running (the method returning a value-initialized result), or thrown as `nfcasbind::script_error` when the host called with no script running. With a proxy, a `T *` parameter is the handle `T@` (null as `nullptr`), a `T &` one `T &inout` (the engine checks for null), each seen through a proxy made for the call and destroyed after it (the function must not keep the pointer); a `std::shared_ptr<T>` or `std::unique_ptr<T>` parameter is `T@` too, a new proxy the host keeps as long as it likes, until before the engine is shut down. A proxy holds a reference to the script object (`AddRef` when made, `Release` when destroyed) |
| default arguments | a function, method, static member function, constructor or factory with defaulted parameters: one more registration for each, without it and the ones after it (`volume(w, h = 2, d = 3)` is also `volume(int)` and `volume(int, int)`), through a wrapper (`prefix_call`, `prefix_method`, or `construct`/`make` over the first parameter types) in which C++ supplies the default (reflection does not give its value) |
| class templates as template types | a class template annotated `[[=nfcasbind::script_template]]` is a script template type (`RegisterObjectType("Stack<class T>", 0, asOBJ_REF \| asOBJ_NOCOUNT \| asOBJ_TEMPLATE)`, `Pair<class T1, class T2>` for two type parameters, in the script namespace of its namespace) whose instances are the C++ specializations a type alias of the template's namespace names (`using IntStack = Stack<int>;`; several aliases of one instance register it once): each is registered, after every other name of the bound namespaces (a subtype may be any of their classes) and in the order of the first aliases (`Stack<Box<int>>` after `Box<int>`), as an explicit template specialization (`RegisterObjectType("Stack<int>", sizeof, flags)`, AngelScript 2.38 `as_scriptengine.cpp`: a name that parses as an instance of a registered template replaces the instance the engine generated for it), a type of its own with the C++ instance's flags, kind and members as any class has them (a template annotated `[[=nfcasbind::ref]]` makes every instance a counted reference type: the annotations are the template's, instantiated with each instance), so value and reference templates both work, natively and generically. The script template itself has no members and no instance of its own; its template callback (`asBEHAVE_TEMPLATE_CALLBACK`, `bool f(int &in, bool &out)`) accepts a subtype only while nfcasbind registers a specialization (the engine generates the instance it replaces, asking the callback), so a script naming another instance (`Stack<double>`) does not build ("Attempting to instantiate invalid template type 'Stack<double>'"; a registered specialization is found before the callback is asked). Subtypes are spelled as in `array<T>` (unqualified: a primitive, an enum, `string`, a bound value class, another instance, a `const` one (`Fixed<const int>`), or a handle: a pointer to a reference type with handles (`Stack<Node *>` is `Stack<Node@>`, `const Node *` `const Node@`; the instance's members count as a `T *`'s do, `Node@+`), or a `shared_ptr`, `ref_ptr` or user intrusive pointer to a counted type (`Slot<nfcasbind::ref_ptr<Node>>` is `Slot<Node@>`); AngelScript takes a specialization with a handle or `const` subtype as any other (`as_scriptengine.cpp` parses the name as a data type). Two instances spelled the same (`Stack<Node *>` and `Stack<nfcasbind::ref_ptr<Node>>`) would be one script type of two C++ layouts: only the one whose alias comes first is bound, the other left out (`spelling_taken`)), and a declaration names an instance by its template's script namespace in full (`util::Pair<int, string>`), as a parameter, result, data member, funcdef parameter, array element (`array<Box<int>>`) or list element type. An instance no alias names has no script type: what uses it is left out (`Box<float> boxed()` of `Stack<float>`). An instance's static member functions are global functions in the script namespace named after its first alias (`IntBox::make(5)`; there is no namespace `Box<int>`) |
| function templates, member function templates | a specialization is bound when a variable of type `nfcasbind::instances` in the template's own scope lists it: `inline constexpr nfcasbind::instances twice_of{^^twice<int>, ^^twice<std::string>, ^^twice<Box<int>>};` in a namespace, `static constexpr nfcasbind::instances get_of{^^get<int>, ^^get<float>};` in a class (a class template's too, `^^as<int>` then naming each instance's specialization). AngelScript has no script-visible function templates of the application's, so each listed specialization is registered as the function it is, as any function, method, static member function, free operator or member operator of its scope is (`RegisterGlobalFunction("int twice(const int &in)")`, `Vec2 opDiv(int) const`), natively and generically, with converted parameters, funcdefs and default-argument overloads; its script name is the template's (the instantiations are overloads by parameter types), or the template's `[[=nfcasbind::rename]]`, or the listing variable's (`[[=nfcasbind::rename{"to_double"}]] inline constexpr nfcasbind::instances to_double_of{^^convert<double, float>};`), needed where two would differ in their result or template arguments only (else the engine refuses the second, one failure counted). A specialization listed twice is registered once; one of a skipped template, or listed by a skipped variable, is not; a listed specialization of a base's member template is inherited as a base's method is, and a derived class's member template of the same name hides it. The variable is not a script property; an `nfcasbind::instances` naming what is not a function template specialization, or a function of another scope, does not compile. P3394 gives a template no annotations (and EDG's `annotations_of` of a template is empty), so the list cannot be an annotation on the template; EDG's `members_of` lists instantiated specializations (gap 12), which `bind_namespace` and `all_members` leave out, so a specialization the host happens to instantiate (`twice<double>`) is not bound unless listed |

Types: `bool`, the integers by size (`int8` ... `uint64`), `float`, `double`, `std::string` as `string` (the
`scriptstdstring` add-on; `const char *` and `std::string_view` too, as parameters (`const string &in`) and results),
`std::vector<T>` of a script value type as the array add-on's `array<T>` (when `<scriptarray.h>` is on the include path
and the engine has `RegisterScriptArray`): `const array<T> &in` for a vector parameter or `const` reference, `array<T>
&inout` for a non-`const` reference (the vector the function changed is copied back into the script's array),
`array<T>@` for a result (a new array the engine takes over); `std::deque`, `std::list` and the sets as a vector,
containers of containers, `std::array`, `std::span` parameters, maps with `std::string`
keys (the dictionary add-on, when `<scriptdictionary.h>` is on the include path and the engine has
`RegisterScriptDictionary`), `std::optional<T *>`, `std::optional<T>` of a value type (`optional<T>`), `std::pair<A, B>`
(`pair<A, B>`), maps with other keys (`map<K, V>`, `unordered_map<K, V>`) and smart pointers to
counted types (and `std::optional`s of them) as in the table; and the enums and classes by name (not the standard
library's). For a value type, `const T &` and `T &&` parameters are
`&in` and `T &` is `&out`; a reference to a reference type is `&inout`. A pointer to a reference type is a handle: `T@+`
for a counted one (the engine counts on the way in and out, so the C++ function does not), `T@` for a `nocount` one. A
pointer parameter to a value type is a reference: `T &inout` (with `asEP_ALLOW_UNSAFE_REFERENCES`), `const T &in` for a
pointer to `const`, a callback's too. A reference type is never passed or returned by value but a scoped one (above). Parameter names are not passed (a C++ name can be a script keyword
such as `out`). A member whose type has no script spelling (other pointers, `char`, unmapped containers) is left out, as are
private and protected members, a class in a class, and anything annotated `[[=nfcasbind::skip]]`;
`[[=nfcasbind::rename{"dot"}]]` gives a script name. Each call returns the number of registrations the engine refused;
its message callback says why.

Not mapped: templates but class templates annotated `[[=nfcasbind::script_template]]` and the function template
specializations an `nfcasbind::instances` variable lists (above; variable templates and alias templates are not, nor a
specialization of a constructor template or of a conversion function template (no `^^` names one), nor function templates
as script templates (an application function cannot be one), and of a script template: an instance no type alias of the
template's namespace names, one with a non-type template argument (AngelScript's templates have type parameters only) or a
subtype with no subtype spelling (a pointer to a value type, a `const` pointer or smart pointer, a `std::unique_ptr`, a
reference type by value, a container), one spelled as an instance bound before it (`Stack<Node *>` after
`Stack<nfcasbind::ref_ptr<Node>>`, both `Stack<Node@>`), an instance's nested
types (no script namespace `Stack<int>` to put them in; its static member functions go in the namespace of its alias), a subtype qualified by another
namespace (`Stack<geo::Point>` is spelled `Stack<Point>`, found only from that namespace or one inside it, as for
`array<T>`), a template declared in a class, and instances the script makes of subtypes the C++ side has not); containers but the sequence containers (`std::vector`,
`std::deque`, `std::list`, the sets), `std::array`, `std::span` (a parameter, or a list constructor's; of dynamic extent only
for a list constructor), maps, `std::optional` and `std::pair` (`std::forward_list`, the container adaptors `std::stack`,
`std::queue` and `std::priority_queue`, `std::tuple` (no script template takes a variable number of subtypes, and a
`tuple<T1, T2, T3>` per arity was left out as not clean), `std::variant`, `std::bitset`, a span result or field, a map with
other keys than `std::string` whose key or value is a container or has no subtype spelling (`std::map<int,
std::vector<int>>`: a value template's subtypes are value types; a dictionary's values may be containers), one with another
comparator, hash or allocator, a `std::pair` of a container; `std::initializer_list` only as a list constructor's
parameter); of the sequence containers: the duplicates of an array given for a `std::set` or `std::unordered_set` (collapsed,
as C++ inserting them does), the order of an unordered set's array, a `null` inner handle of a container of containers
(an empty container, not an error), an array a dictionary value needs whose element type is in a script namespace other
than its innermost element's (`array<pair<a::X, b::Y>>`); of the maps with other keys: iteration other than over `keys()`,
reading a missing key through a non-`const` map (it adds one, as in C++); a
container (a vector too) as a reference result of a callback (`std::function<const std::vector<int> &()>`: the callback's
result is a C++ object made of the script's), a `std::span` result of one; a function with a result whose script type
cannot be value-initialized (a value class without a default constructor) kept from being called by an argument that does
not convert (it runs, and the script stops after it); of `std::optional<T>`: one of a subtype with no subtype spelling
(a reference type by value, a `const` type, a pointer to a value type, a container: `std::optional<std::vector<int>>`), a
subtype from a namespace a declaration cannot name it from unqualified (as for `array<T>`), an interface method or a
`std::optional<T> &&` result, optionals of optionals bound into two script namespaces (registered for the first), and a
value class holding a trivially copyable `std::optional` of a floating type returned by value natively (a double and a
flag: AngelScript refuses the mixed registers, as for any such small class); of smart pointers: a `std::unique_ptr`
parameter, a callback's `unique_ptr` argument or result and a `unique_ptr` data member or reference result (a handle is not
the only reference: the `unique_ptr` would delete the object under the script's other handles), one with another deleter,
a non-`const` reference to a smart pointer (or to an optional of one), `std::weak_ptr` (a `weak_ptr` watches the control
block, which a count-backed `shared_ptr` keeps with one reference of the object, while the weakref add-on's `weakref<T>`
watches the object's own flag: a `weakref<T>` cannot be made into a `weak_ptr`, whose control block made for it would expire
at once, and a `weakref<T>` made of a `weak_ptr` would outlive its expiry, so neither direction keeps the meaning), a smart pointer to a value type, a `nocount`, scoped or nohandle type (no count to share), a `shared_ptr` that
is not count-backed given to the script (refused, above: keeping it alive alongside the handle would need the engine to say
when the script's last handle goes), an aliasing `shared_ptr` (its control block's deleter is checked, not what it points
to), a `std::unique_ptr` namespace variable, a `std::optional` of a `unique_ptr`, a `std::array` or map of smart pointers or a
vector of optionals of them, a `unique_ptr` in a script interface's method, a class template annotated
`[[=nfcasbind::intrusive_ptr]]` without its protocol (left out, as any other class template specialization that is no
script template's instance); the garbage collector does not follow handles in a `std::array`, a map, a `std::optional` or a
`std::shared_ptr` field (only pointers, `nfcasbind::ref_ptr`s, user intrusive pointers and sequence containers of them: the copies
of a `shared_ptr` share one reference, which the collector cannot tell from as many; reporting a field only while it is its
control block's one copy (`use_count() == 1`) would not be sound either, since copying a `shared_ptr` does not touch the
object's count, so the collector's flag (cleared by `AddRef`) would not see the host take a copy between the steps of an
incremental cycle, and the object could be freed under it; a cycle through one is not collected); a
vector of reference type objects (not pointers) or of pointers to `const`, list patterns other than `{repeat E}` (a fixed
tuple such as `{repeat {string, int}}`, or `?` elements), a `std::initializer_list` constructor given more than
`NFCASBIND_LIST_MAX` values, pointer results to value types and pointer parameters to anything but a value type with a
script type, a reference type, a script interface and `const char` (`void *`, `char *`, a pointer to a pointer), a `T *`
parameter to a value type without `asEP_ALLOW_UNSAFE_REFERENCES` or given a C++ null, enum values beyond `int` (an enum of a
type wider than `int`), function pointers (a script function has no C function pointer; `std::function` is
mapped), a `std::function` non-`const` reference parameter or result, a `std::function` of `std::function`s, a callback
returning `const char *` or `std::string_view` (nothing would own the string), and
references the collector would have to find in other containers or in a `std::function` (a script delegate, or a native
callable holding handles: a cycle through one is not collected). The types in the declaration of `nfcasbind_native`'s
method are found from its namespace: a type outside the bound namespace that only another namespace has makes that
registration fail. Its methods are kept per engine and C++ signature (the last one registered): a delegate made for one
namespace's funcdef can be returned where the same C++ signature has another namespace's funcdef (the same types bound
twice). Of script interfaces: a script object given back to a script (a `T *` or smart pointer result: the proxy
would have to be unwrapped), a C++ implementation of the interface given to a script, a `T *` parameter of a callback or
of an interface method, overloaded interface methods in `call<^^T::f>` (the reflection must name one), methods with
converted types, a non-pure virtual function (not a method of the script interface; a proxy may override it in C++), a
data member of the interface, interfaces deriving from interfaces in the script (a base's pure virtual functions are
flattened into the derived interface instead), and the same script object's identity across calls (each conversion
makes a new proxy). Of the other kinds: a pointer to a scoped or nohandle type, a scoped type by value in a callback or
an interface method, a `T &&` parameter of a scoped type (the engine's object would be moved from), any parameter of a
nohandle type, a value property of a scoped type, weak references to a `nocount` type, and `asOBJ_ASHANDLE` value types. An
`asOBJ_ASHANDLE` type is a value type the script uses as a handle (`@h = obj`): the engine calls its `opHndlAssign`, and
`opEquals`, `opCast` and `opImplCast` for handle comparisons and casts, with the variable type `?&` (the object and its
type id) for the handles of any type, as the `ref` add-on does; the weakref add-on is the other, a template over one
reference type. A C++ smart pointer (`std::shared_ptr<T>`) is not one: its count is not the engine's (an object counted
by both would be freed by whichever reached zero), and the members that make a type such a handle have no C++ counterpart
reflection could find (`?&` parameters take a type id, a C++ function a typed pointer). An annotated class whose methods
a user wrote in those terms would be bound by name only, adding nothing over registering it by hand, so it is left out.
Smart pointers to counted types are mapped instead as plain handles through the converting wrappers, the object's own
count shared by the handles and the smart pointers (the table's "smart pointers" row). An inline namespace is a script namespace like any other (P2996 has no query for
it).

The generic calling convention: with `NFCASBIND_GENERIC` defined, or AngelScript's `AS_MAX_PORTABILITY` (a target its
native calls do not support), every registration, the wrappers' too, is `asCALL_GENERIC` through `gen<F, K>`
(`gen_method<T, F>` for a member function), which reads each argument from the `asIScriptGeneric` (in place, by the
address a reference or handle argument holds, or the object the engine made for one passed by value), calls the same
function a native registration would, and stores the result (a reference or handle by address, so an auto handle `T@+`
is counted as for a native call; a value constructed in the return location, and destroyed again when the function set a
script exception, as the engine does after a native call). `NFCASBIND_FN(cdecl_, (&f))` gives the
same pair of arguments (function pointer, calling convention) for a registration of one's own
(`RegisterGlobalFunction("void print(const string &in)", NFCASBIND_FN(cdecl_, (&print)))`).

`scripts/setup-angelscript.sh` builds AngelScript 2.38.0 (the upstream SDK as Debian and Ubuntu package it, from the
Ubuntu archive, SHA-256 pinned) with the host g++ into `build/angelscript`, and again with `AS_MAX_PORTABILITY` as
`libangelscript-portable.a` (no native calls). `tests/angelscript/run.sh` builds eighteen programs with nfcxx on both
backends, natively against the first and with `-DAS_MAX_PORTABILITY` against the second (so a registration that is not
generic is refused), and compares their output, the same for both. `tests/angelscript/game.cpp`
(`expected.txt`): two enums' values, a POD all-floats class returned by value through the native calls (`opAdd`, `opNeg`,
a static member), an overload set, a renamed method, a non-POD class with a `std::string` member and a nested class
member, a `&out` parameter, free functions, the script's writes seen by the host, and the skipped class, skipped,
private and pointer members absent from the engine. `tests/angelscript/world.cpp` (`world.expected.txt`): a counted
reference type and a derived one made by their factories, a virtual call through the base's handle, the implicit
upcast and `cast<>` back, handles in and out of free functions and `&inout`, every object deleted once the engine is
released; a `nocount` object as a global property; `get_`/`set_` accessors; namespace variables; `opCmp` and `opEquals`
from a defaulted `<=>`; bitwise, shift and prefix `++` operators; a free operator and its reversed form; an enum in a
class; a value type with two bases, the second at a non-zero offset, copied by the script.
`tests/angelscript/extras.cpp` (`extras.expected.txt`): `const char *` and `std::string_view` parameters and results,
`std::vector<std::string>` and `std::vector<int>` in, out through a non-`const` reference and returned, `opCmp` from
`<` on a class declared in a class, postfix `++`/`--`, an implicit and an `explicit` conversion operator.
`tests/angelscript/calls.cpp` (`calls.expected.txt`): `std::function` parameters given script functions and lambdas
(`int(int)`, a `std::string` and a value class in and out), one kept by the host and called later, a funcdef shared by
two functions; default arguments on a free function, a method, a static member function, a value type's constructor and
a reference type's factory. `tests/angelscript/spaces.cpp` (`spaces.expected.txt`): nested namespaces bound twice (into
the global namespace and into `app`), types of a sibling, child and parent namespace in fields, methods, constructors, a
free operator, a funcdef and a base class, an unnamed namespace; a diamond of virtual bases with the shared base's field
as accessors, its methods and counting through wrappers, and handle casts to and from it.
`tests/angelscript/cycles.cpp` (`cycles.expected.txt`): garbage collected types (`gc_counted`, a derived one, one with its
own counting and `enum_refs`) in cycles the script drops (two nodes, a node and itself, a parent and its children through a
private `std::vector<Node *>`), alive until a full collection frees all but what a global handle keeps.
`tests/angelscript/handles.cpp` (`handles.expected.txt`): `std::vector<Item *>` of a counted type in, changed through a
non-`const` reference, returned and kept counted by a class, and of a `nocount` type returned, with the script's reference
counts printed; `std::function` results the script calls (a native callable, a script function returned as itself, a
native one given back and returned again, a composition of both), callbacks with an array of handles as parameter and
result; `std::function` members set by the script (a lambda, a function, `null`) and by the host and read back; every object
and every copy of the native callable freed when the engine is released. `tests/angelscript/lists.cpp` (`lists.expected.txt`):
list initialization of value types and reference types (a counted one, a garbage collected one from a list of its own
handles in a cycle) from `std::initializer_list`, `std::span` and `std::vector` constructors, of `int`, `int8`, `double`,
an enum, `string` and a registered value class, empty lists, a list of lists, a global initialized from a list, sixteen
values and seventeen (a script exception).
`tests/angelscript/behaviors.cpp` (`behaviors.expected.txt`): a script interface of four methods (`int`, `std::string`
from a `const` one, a value class in and out, `void`) implemented by three script classes, passed to host functions as
`Behavior *` (and null), `const Behavior &`, `Behavior &`, `std::unique_ptr<Behavior>` and `std::shared_ptr<Behavior>`, three
of them kept and called by the host after the script returned; a script exception in a method caught by the calling
script's `try`/`catch`, and thrown to the host as `nfcasbind::script_error`; an interface in a nested namespace; no proxy
alive at the end and every script object released. `tests/angelscript/pointers.cpp` (`pointers.expected.txt`): `int *`,
`Vec *`, `Color *` and `std::string *` parameters as `&inout` written by the host, `const Vec *` and `const double *` as
`&in`, on free functions, a method, a static member function with a default argument, a value type's constructor, a
reference type's factory and a virtual base's method, all left out (but the `const` ones) by an engine without unsafe
references; a pointer result and an enum wider than `int` absent (one refusal), an unsigned enum's high bit round-tripped;
free operators with `std::string_view`, `const char *`, `std::vector<int>` and `std::function` operands (one reversed);
constructors and factories from `const char *`, `std::string_view` and a vector, a vector of handles, a handle and a
`std::function`; postfix `++`/`--` of a virtual base; a reference type's copy assignment as `opAssign`; every object freed.
`tests/angelscript/kinds.cpp` (`kinds.expected.txt`, linked with the
`weakref` add-on): a scoped type made by its factories and a list, in nested scopes and in a script class's field,
by value into and out of free functions and `opAdd`, by `const &` and `&out`, assigned, a method returning `*this`, its
pointer method left out, the live count back to its start at each scope's end; weak references (`weakref<T>`,
`const_weakref<T>`) to a `weakref_counted` type, to one with its own counting and flag, and to a garbage collected cycle,
`null` once the last handle is dropped or the collector has run; a nohandle object as a global property and through a
`T &` result.
`tests/angelscript/templates.cpp` (`templates.expected.txt`): a value class template (`Box<int>`, `Box<string>`,
`Box<Vec2>`) and a counted reference class template (`Stack<int>`, `Stack<float>`, `Stack<string>`, `Stack<Vec2>`,
`Stack<Box<int>>`) registered as script templates with their instances as specializations, made by constructors,
factories and a list factory, their methods taking and returning the subtype and their own instance; instances as
data members, parameters (by `const &` and as handles), results, a funcdef's parameter (a script function and a lambda),
an array's element type; a two-parameter template in a nested namespace named `util::Pair<int, string>` from the outer
one; members using an instance with no alias (`Box<float>`) left out; a script naming `Stack<double>` refused by the
template callback (its build fails, the message callback says why); every object freed.
`tests/angelscript/optionals.cpp` (`optionals.expected.txt`): `std::optional<T>` of `int`, `double`, `bool`, `int64`,
`string`, an enum, value classes and a script template's instance as `optional<T>`: made, copied, assigned from a value
and an optional, compared, reset, `value()` changed in place and `value()` of an empty one caught by the script's
`try`/`catch` (in a function, an array element and a property); parameters by value (a value converting implicitly), by
`const &` and as `optional<int> &inout`, results by value and by reference, data members as properties written by the
script and read by the host (a value type's, a counted type's), a virtual base's through accessors, a namespace variable,
a constructor with a default argument and a factory; callbacks taking and returning optionals (a script function, a
lambda, one changing an `optional<int> &inout`), a `std::function` member, a native `std::function` the script calls;
`array<optional<int>>` in and out; a nested namespace bound into the global namespace and into `app` (`optional<Point>` of
each); a second engine without unsafe references leaving out the `&inout` functions; an optional of a skipped class left
out, `optional<float>` refused by the template callback; an instance's static member function (`IntBox::make`) and an
instance of an optional (`Box<optional<int>>`); every object freed.
`tests/angelscript/smartptrs.cpp` (`smartptrs.expected.txt`): `std::shared_ptr`, `nfcasbind::ref_ptr` and `std::unique_ptr`
of a counted type as `Node@`, each object's count printed (`a#3`) and its deletion said by its destructor: a script-made
object held only by the host's `shared_ptr` (and `ref_ptr`) after the script dropped its handles, a host-made one
(`nfcasbind::make_shared`, `make_ref`, `share` of a raw pointer the host keeps) held only by the script's handles after the
host dropped its pointers, each deleted when its last holder goes; parameters by value, `const &` and to `const`, `null` as
an empty pointer, results by value and `const &`, a `unique_ptr` result (and a null one) whose reference the script takes
over; a `std::make_shared` result, data member value, array element and callback argument refused (caught by the script;
the callback not run); a counted type's factory, methods and `shared_ptr`, `ref_ptr` and vector data members (a `unique_ptr`
member, a `unique_ptr` and `weak_ptr` parameter, a `shared_ptr &`, an `optional` of a `unique_ptr` and a `std::array` of
`shared_ptr`s left out), a value type's constructor taking a `ref_ptr`; callbacks taking and returning `shared_ptr`s and `ref_ptr`s (script
functions, lambdas), a native `std::function` the script calls, a `Node *` callback sharing the funcdef; `array<Node@>` of
`shared_ptr`s and `ref_ptr`s in and out; a garbage collected type's cycle through `ref_ptr` fields collected; objects the
host keeps outliving the engine; every count 0 in the end.
`tests/angelscript/fntemplates.cpp` (`fntemplates.expected.txt`): free function templates listed by `nfcasbind::instances`
variables, instantiated with `int`, `float`, `std::string`, an enum, a value class and a script template's instance
(`twice(Box<int>)`), as overloads of one name; two specializations differing in their result only, one renamed by its
variable (`to_double`); a template's own rename (`biggest`); a default argument's overload; `std::string_view`,
`std::vector` (`array<T>`) and `std::function` (a funcdef: a script function and a lambda) parameters; a free operator
template (`Vec2 * int`, `Vec2 * float`); a template in a nested namespace (`util::clamp_to`); member function templates of
a value class (methods, a static member function `Vec2::splat`, a member operator template as `opDiv`), of a counted
reference class (renamed instantiations differing in their template argument only), of a base (inherited by a derived
value class), and of a script template (`Box<int>::as_int()`, `Box<float>::as_int()`, each instance's own
specialization); a specialization listed twice registered once; none bound for `twice<double>` (instantiated by the host,
so in EDG's `members_of`, but listed by no variable), a skipped template's or a skipped variable's; the variables not
global properties; every object freed.
`tests/angelscript/smartptrs2.cpp` (`smartptrs2.expected.txt`): two user intrusive pointer class templates annotated
`[[=nfcasbind::intrusive_ptr]]` (`counted<T>`, counting through the object's `AddRef()`/`Release()`, with no adopting
constructor; `owned<T>`, with one) as `Node@`: parameters (`null` an empty pointer), results, arrays in and out, callbacks
both ways, a value type's data members, a garbage collected type's fields (and a vector of them) the collector follows, a
cycle collected; one annotated without the protocol left out; namespace variables of a `shared_ptr`, a `ref_ptr`, an
intrusive pointer and an optional `shared_ptr` as property accessors (`@current = Node("cur")`, `current.name`), a `const`
one without a setter, a `unique_ptr` one left out, a variable holding a `std::make_shared` pointer refused when read, one the
script set outliving the engine; `std::optional`s of a `shared_ptr`, `ref_ptr` and intrusive pointer (`nullopt`, an empty
pointer and a pointer; `null` in), a `std::make_shared` one refused, a callback taking and returning them, a value type's
optional member copied with it; a script interface whose methods take and return smart pointers and optionals of them,
implemented by a script class and called by the host through its proxy (a `std::make_shared` argument refused: the method
not run, the exception caught by the script); script template instances `Slot<Node@>` (of `Slot<nfcasbind::ref_ptr<Node>>`),
`Slot<const Node@>` (of `Slot<const Node *>`) and `Fixed<const int>`, an instance spelled as one bound before it left out
with what uses it; each object's count printed and its deletion said by its destructor, every count 0 in the end.
`tests/angelscript/containers.cpp` (`containers.expected.txt`): container data members as property accessors (a value type's
`std::vector<int>`, `std::array<float, 3>`, `std::map<std::string, int>` and a `const` vector; a counted type's vector of
strings, `std::array`, a vector of handles and a `std::optional<Item *>`, both getter only; a virtual base's vector), a copy
changed without changing the field, a wrong-length `std::array` set and left unchanged; `std::array` parameters (by value,
`const &` of strings, written back through `&`), results (of `double`s and of a value class) and two wrong lengths caught by
the script; `std::span<const int>`, `std::span<int>` written back, empty, of strings, of `bool`s (read and written back) and of
handles; maps as dictionaries (lengths returned and summed, a mixed dictionary of `int64`, `double` and `bool` read as `int`
and as `double` from a `std::unordered_map`, an empty one, one written back, string values, `bool`s, a value class out and
in, handles in and out with the script's reference counts, a value of another type caught); `std::optional<Item *>` returned
(set and `nullopt`) and given (a handle and `null`); every object freed.
`tests/angelscript/conversions.cpp` (`conversions.expected.txt`): arguments that do not convert (`std::array`s of the wrong
length, dictionary values of another type) keeping functions from being called, by a call counter the script reads: free
functions (an `int`, a `std::string`, a value class and an `int &` result; a default-argument overload), a method and its
overload, a static member function and its overload, free operators on either operand, a value type's constructor, a
counted type's factory and a native `std::function` the script got; an `&inout` vector next to a failing argument, a failing
`&inout` `std::array` and dictionary not written back; callbacks with a `std::array` parameter, one written back (and
resized by the script: an exception) and one returned (at a wrong length: an exception), a `std::span<const int>`, a
`std::span<int>` written back, a span of handles, a map in, written back (a value of another type: an exception) and
returned (the same), a `std::optional<Item *>` in (a handle and `nullopt`) and returned, an `int *` as `int &inout` and a
null one refused, a `const Point *` as `const Point &in`; `std::function` members with containers kept by the host and
called after the script returned (no script running); no value object, factory object or handle left behind.
`tests/angelscript/containers2.cpp` (`containers2.expected.txt`): `std::deque` (in, out through `&`, returned), `std::list`
(by value, written back, of handles in and out with the script's reference counts), `std::set` (returned sorted, given an
array with duplicates, written back), `std::unordered_set` and `std::multiset` as `array<T>`; a fixed-extent `std::span`
of `const int` and one written back, each given a wrong length (caught, the function not called by a call counter);
`std::vector<const Item *>` as `array<const Item@>` in and out; `std::vector<std::vector<int>>` returned, given with a
`null` inner array and transposed through `&`, a deque of vectors of strings, a vector of `std::array`s (a wrong inner
length caught), a vector of maps as `array<dictionary@>`, `std::map<std::string, std::vector<int>>` returned, given a
dictionary of arrays stored by value and by handle, written back, and given a string value and an array of strings
(caught), a map of maps; `std::pair` as `pair<A, B>` made, written through `first`/`second`, by value, `const &` and
`&inout`, compared (`==`, `<`), of an enum and a value class, of a pair, in an optional and in an array; `std::map<int,
std::string>` as `map<int, string>` (indexed, added to, `exists`, `delete`, `keys`, `values`, `clear`, compared, a missing
key read through a `const` one caught, written back through `&`), `std::unordered_map<Color, int>` by value, a map of a
value class, an array of maps; data members of all of these on a value type (accessors converting a copy, a `const` set
with a getter only, the pair and the maps written in place and seen by the host); callbacks taking a vector of vectors, a
set by value and returned, a pair by value, a map and a deque written back, a native `std::function` returning a map, and
returning a map of vectors; a nested namespace's arrays in a dictionary and a map keyed by its enum holding pairs of its
class; a garbage collected class's `std::list` of handles in a cycle collected; every object freed. It reports SKIP when the source cannot be
downloaded. `scripts/setup-angelscript.sh` builds the `scriptarray`, `scriptdictionary` and `weakref` add-ons with the rest
(one build of each serves both libraries: an add-on chooses its generic registrations at run time), and `run.sh` links the
array and dictionary add-ons into every program and `weakref` into `kinds`.

## EDG gaps met on the way

Each was met writing `nfcasbind` (whose header still has the workarounds it was written with). All but 6, 9 to 14 and 20 are
fixed in EDG now; `tests/cases/reflection_expansion_and_lookup.cpp` covers them (9 to 14 and 20 are worked around in the header). `nfcasbind` itself uses `template for` over ranges
(`bind_funcdefs`, the default-argument overloads) since the first fix.

1. **Fixed: iterating expansion statements.** `template for` took only a brace list; over a range
   (`template for (constexpr info m : std::define_static_array(members_of(...)))`, a `constexpr std::array`) it said
   `expected a "{"`. `statements.c` `check_expansion_statement` now evaluates the range once at compile time
   (`interpret.c` `interpret_expansion_range`: an array, or a class with `begin`/`end` members traversed with the same
   iteration plan `reflect_constant_array` uses) and expands over its elements as constants. So every element must be a
   constant (`template for (auto x : v)` over a run-time `std::vector` is refused as not constant), and a reference
   declaration binds a copy of the element, not the element in the range. The destructuring form (a `std::tuple`, an
   aggregate, an array of run-time values) is still refused with `expected a "{"`. `std::meta::expand` keeps working.
2. **Fixed: `?:` on class prvalues in a constant evaluation.** `std::string d = b ? std::string("ab") :
   std::string("cd");` and then growing `d` failed with "attempt to access expired storage" (as did `std::string pt = c ?
   "" : f();`). The interpreter builds the chosen operand (an `enk_temp_init` whose consumer wants a prvalue) directly in
   `d`, but gave the addresses made during that construction the current full-expression's allocation number, so the
   small-string pointer `std::string` stores into itself expired with the full-expression. `interpret.c` now gives them
   the destination's.
3. **Fixed: `^^T` of a type argument written as a splice.** `f<typename[:m:]>()` bound `T` to the splice's typeref,
   which `identifier_of` and its kin took for an invalid reflection (`dealias(^^T)` was valid). `strip_template_arg`
   (`il.h`) now sees through a non-dependent splice typeref; `has_identifier(^^T)` is true where `identifier_of` works.
4. **Fixed: names found through a using-directive or using-declaration.** `^^f` reflected the namespace projection
   symbol rather than `f` (an invalid reflection; `substitute(^^f, ...)` failed). `scan_reflection_operator` (`expr.c`)
   reflects the projected entity, so `^^f == ^^ns::f`, and `^^Derived::m == ^^Base::m` for `using Base::m;`.
5. **Fixed: a consteval call as the argument of another consteval call in a lambda.** `e->reg(cstr(name_of(v)))`
   (with `name_of` returning a `std::string`, so not a constant on its own) made the lambda an immediate function ("attempt
   to access run-time storage" for `e`): `consteval_failure` (`exprutil.c`) escalated before it asked whether the call was
   an argument of an enclosing call. Such a call is now left pending, as in a function that cannot escalate; it does not
   escalate when the enclosing immediate invocation folds (P2564R3), and still does when it is left unfolded. Not in a
   consteval function, though: there no call is an immediate invocation, the enclosing call is not folded, and the
   pending failure was left for the next elided copy constructor (`Holder(P q) : p(q)` reported "call to consteval
   function `return_type_of` did not produce a valid constant expression" for an unrelated `return_type_of(f)` in a
   consteval function earlier in the file). Nor after the arguments of an outermost call: the pending failure is kept
   only for an enclosing constructor call that may be elided (`scan_ctor_arguments`), and nothing else consumed it, so
   `template for (... : std::define_static_array(parameters_of(F)))` in one function template and `new (p) R(f())` in
   another gave the same error; `scan_call_arguments` (`expr.c`) drops it there
   (`tests/cases/reflection_pending_consteval_failure.cpp`).
6. **Open: an unnamed class in `members_of` of a namespace.** Once, `members_of(^^game, ...)` listed a `struct
   game::<unnamed>` with no counterpart in the source (at the line of a class with a `std::string` member);
   `has_identifier` filters it. Not reproduced in isolation.
7. **Fixed: `has_parent` of a namespace.** `parent_of_reflection` (`interpret.c`) handled no namespaces, so
   `has_parent(^^std)` (and of any namespace) was false. A namespace's parent is now its enclosing namespace, and a
   namespace alias's the namespace it is declared in; the global namespace has none.
8. **Fixed: `template_of` of an instance of a partial specialization.** Once `std::function<int(int)>` (an instance
   of the partial specialization `function<R(A...)>`) was instantiated, `template_of` returned the partial
   specialization, not `^^std::function` (before instantiation it returned the primary template). P2996 gives the primary
   template; `template_instance_for_reflection` (`interpret.c`) now maps a partial specialization to it (the argument list
   was already the primary template's).

9. **Open: a type alias as a reflection template argument mangles as the type it names.** `f<^^A>()` and `f<^^B>()`
   with `using B = A;` are two specializations (`is_type_alias` tells them apart) but get one mangled name
   (`_Z1fI__REFL__1A__ENDREFL__Evv`): the gcc backend refuses the C ("redefinition"), and the pathb backend keeps one
   body for both (the program prints the alias's answer twice). `members_of` of a namespace lists type aliases with the
   types they name, so an `expand` lambda over it had one symbol for both; `bind_namespace` expands its own list without
   type and namespace aliases and class template specializations (`namespace_members`), and the instances of script
   templates (named by type aliases) from their types (`bound_instances`).
10. **Open: `members_of` of a namespace lists class template specializations.** The specializations instantiated so far
   (`Box<int>`, `Stack<float>`) and some of the template's own (`Box<T>`, from the template's definition) are members of
   the namespace, as P2996 has them not; `namespace_members` drops them (`has_template_arguments`).
11. **Open: `annotations_of` of a class template specialization not instantiated yet is empty.** The annotations on a
   class template's definition appear on a specialization only once it is instantiated (a type alias naming it does not
   instantiate it); `instantiated` instantiates it first, through a variable template (`requires { sizeof(T); }`, so a
   template declared but not defined is left as it is). `annotations_of` of the template itself is empty (P3394 gives a
   template none), which is why
   a script template's instances are named by type aliases rather than listed in an annotation the template carries.
12. **Open: `members_of` lists function template specializations.** Of a namespace and of a class, the function template
   specializations instantiated so far (`int twice(int)`, `int Bag::get<int>() const`) and each template's own pattern
   (`T twice(T)`) are members, `is_function` and not `is_template` (`has_template_arguments` is true of both), as P2996
   has them not. Left in, `bind_namespace` registered whatever specializations the program happened to instantiate (and
   would have tried the pattern); `namespace_members` and `scope_members` (under `all_members`) drop them
   (`fn_specialization`), and add only those an `nfcasbind::instances` variable lists. `annotations_of` of such a
   specialization does give the template's annotations (`[[=nfcasbind::rename]]` and `skip` on the template apply to it),
   while that of the template is empty, as for class templates (11).
13. **Open: a reflection of an operator function template mangles with the operator's spelling.** `f<^^n::operator*>()`
   (the template `template <class T> V operator*(const V &, T)`) is `_Z1fI__REFL__L_ZN1n9operator*E__ENDREFL__Evv`: the
   gcc backend's C refuses the `*` ("expected '=', ',', ';', 'asm' or '__attribute__' before '*' token"); the pathb backend
   takes it. A specialization (`^^n::operator*<int>`) mangles properly. `bind_namespace` expanded every member of a
   namespace, templates too (they bound nothing), so a free operator template in a bound namespace broke the build on gcc;
   `namespace_members` and `scope_members` leave templates out.
14. **Open: a temporary in a for-range-initializer is not kept to the end of the loop (C++23 P2718).** Not about reflection,
   but met with it: `for (info f : extract<instances>(m).functions)` in a constant evaluation reads the destroyed
   temporary ("attempt to access expired storage"), as does any constexpr `for (int x : make().s)`; `scope_instances` and
   `instance_rename` keep the extracted value in a variable first.

20. **Open: `decltype` of a member access through a dependent splice.** `decltype(s->[:M:])` with `M` a template parameter
   (or an expansion statement's `constexpr` reflection) is an internal error, "assertion failed at: "expr.c", line 18450 in
   decltype_from_operand" (with a non-dependent splice, `decltype(s->[:^^S::n:])`, it works):

   ```cpp
   struct S { int n; };
   template <std::meta::info M> int f(S *s) { using D = decltype(s->[:M:]); return sizeof(D); }
   int main() { S s{2}; return f<^^S::n>(&s) == sizeof(int) ? 0 : 1; }
   ```

   `gc_release` (clearing an intrusive pointer field) splices the field's type instead, `typename[:remove_cv(type_of(m)):]`.

And one that is not about reflection, on the gcc backend: in a function template, a lambda that uses a
`static constexpr const char *n = "E";` of the enclosing function together with another string literal was emitted as C
with two local string objects of the same name (`redefinition of '_ZZZ1f...Es'`): EDG numbers a literal in the function
that scans it, and the folded `"E"` kept the enclosing function's number inside the lambda. EDG's lowering now gives such
a literal a number of its own (`lower_il.c` `get_variable_for_string_constant`);
`tests/cases/string_literal_folded_into_lambda.cpp` covers it.
