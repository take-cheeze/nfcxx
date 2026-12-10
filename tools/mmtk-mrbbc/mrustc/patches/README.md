# Patches to the vendored crates for mrustc

`tools/mmtk-mrbbc/mrustc.sh` applies these (`patch -p1` in the vendor directory) after `cargo vendor`. Each works
around a form mrustc 1.90 (the pin of `scripts/setup-mrustc.rb`) does not take, without changing what the crate does
under rustc; each mrustc gap has a reproducer, to be fixed in the mrustc fork (take-cheeze/mrustc) so the patch can go.

| Patch | mrustc gap | Reproducer |
| --- | --- | --- |
| `sysinfo-trait-path.patch` | A `$t:ty` fragment is not accepted where a trait path is expected (`impl $t for X`, `<T as $t>`): "Unexpected token TOK_INTERPOLATED_TYPE ... expected TOK_IDENT". The patch matches the trait as `$t:path` | `macro_rules! m { ($t:ty) => { impl $t for S { fn from_str(_: &str) -> Result<Self, ()> { Ok(S) } type Err = (); } } } struct S; m!(std::str::FromStr);` |
| `proc-macro-error-panic-any.patch` | `panic!(value)` in an edition-2018 crate (a non-string payload, `begin_panic`) is expanded as edition 2021's format string: "Type mismatch between &str and AbortNow". The patch calls `std::panic::panic_any`, which is what the 2018 form does | `struct E; fn f() -> ! { panic!(E) }` in an edition-2018 crate |
| `bytemuck-checked-annotations.patch` | Inference: `let pod = crate::try_cast_slice(a)?;` followed by `<B as CheckedBitPattern>::is_valid_bit_pattern(pod)` infers `&[B]` instead of `&[B::Bits]`. The patch writes the types out | bytemuck 1.25 `checked.rs` |
| `mmtk-options-macro-braces.patch` | (1) `[ ]` as the delimiter of a `macro_rules!` transcriber (`=> [ ... ];`): "Unexpected token TOK_SQUARE_OPEN". (2) A rule whose transcriber uses a variable at too shallow a repetition depth is refused when the macro is defined; rustc refuses it only when that rule is used (mmtk never uses its trailing-comma rule). The patch uses `{ }` and fixes that rule | `macro_rules! m { ($($n:ident),*) => [ $(const $n: u8 = 0;)* ]; } m!(A, B);` |
| `mmtk-repr-after-derive.patch` | A derive macro is given only the attributes after the `#[derive]` (`get_attrs_after` in mrustc's `src/expand/mod.cpp`), so `#[repr(u8)] #[derive(NoUninit)]` reaches bytemuck's derive without its repr: "NoUninit requires the enum to be #[repr(C)] or #[repr(Int)]". The patch puts `#[repr]` after `#[derive]`, which rustc reads the same | a derive that prints its input (`compile_error!(input.to_string())`) on `#[repr(u8)] #[derive(Show)] enum P { A = 1 }` shows `pub enum P {A = 1 , }` |
| `mmtk-format-precision.patch` | `format_args!` with the precision taken from an argument (`{:.*}`): "Unknown formatting type specifier '*'". The patch writes the precision (2) in the string | `println!("{:.*}", 2, 1.5f64);` |

Not a patch: build scripts that parse `rustc --version` (version_check, rustversion) read the last line, or a
`commit-date:` line, which mrustc does not print; minicargo runs mrustc through `../bin/mrustc`, which answers
`--version` as rustc 1.90.0 does. mmtk's own build script (the `built` crate and git2) is replaced by
`../mmtk-build.rs`.

## The compiler

`../compiler/lifetime-warn.patch` is a change to mrustc itself, which `mrustc.sh` needs (it sets
`MRUSTC_LIFETIME_WARN=1`): with it, a lifetime bound that mrustc's "Expand HIR Lifetimes" pass cannot prove is a
warning, as it already is in a constant context, instead of an error. The pass gives an opaque type such as
`<T as Trace>::VM` the lifetime of a borrow among the function's arguments (`worker: &mut GCWorker<T::VM>` implies
`T::VM: 'M1`) rather than the `'static` its trait's supertraits give (`VMBinding: 'static`), and a trait object behind
a borrow takes the borrow's lifetime rather than the `'static` of its supertraits (`Allocator: Downcast: Any`), so
`Box::new(work) as Box<dyn GCWork<T::VM>>` and `get_allocator_mut(..).downcast_mut()` fail. rustc has checked these
crates, and the pass decides nothing about the code mrustc emits. mmtk 0.33 hits it twice. Apply it to the mrustc
build (`git -C build/mrustc/src apply`, then `make -C build/mrustc/src bin/mrustc` with the variables of
`scripts/setup-mrustc.rb`) until it is in the fork; the proper fix is to take an opaque type's lifetime from its trait
bounds. Reproducer:

```rust
trait Tr { type V: Sized + 'static; }
trait W<V> {}
struct R<V>(std::marker::PhantomData<V>);
impl<V> W<V> for R<V> {}
fn f<T: Tr>(_w: &mut Vec<T::V>) -> Box<dyn W<T::V>> { Box::new(R::<T::V>(std::marker::PhantomData)) }
struct S; impl Tr for S { type V = u8; }
fn main() { let mut v = Vec::new(); let _b = f::<S>(&mut v); println!("ok"); }
```

rustc prints `ok`; mrustc stops with "<null> error:0: Lifetime bound 'M0: 'static failed - ['M0]" (no span), and
with the patch and `MRUSTC_LIFETIME_WARN=1` prints `ok`.
