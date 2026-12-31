# mrustc's monomorphised MIR, as nfcxx reads it

The interface between mrustc and nfcxx's Rust back ends is the text mrustc's `monomir` code generator writes
(`-C codegen-type=monomir`, `prog.mir`). `scripts/monomir-to-pathb.rb` reads it to compile or borrow-check, and
`scripts/mrustc-mir.rb` to translate to Lean ([mrustc-lean.md](mrustc-lean.md)). This note is what a reader may rely on.

## The facts for checking

mrustc adds them only when asked, and `scripts/mrustc-borrowck.rb` asks:

| Setting | What it adds |
|---|---|
| `MRUSTC_MMIR_SCOPE_END=1` | `SCOPEEND var..;` where locals' storage ends |
| `MRUSTC_MMIR_BORROW_FACTS=1` | `TWOPHASE varN;` on two-phase borrows, and what else the monomorphised MIR has lost ([mrustc-borrowck.md](mrustc-borrowck.md), "What the dump carries") |
| `-Z disable-mir-opt` | no inlining or optimisation after monomorphisation, which could delete a borrow |
| `-Z dump-hir`, `-Z dump-ast` | beside the dump: `impl Copy` items, field names, explicit `&mut` arguments |

## Layout

- `crate "PATH.mir";` names the dump of a library crate.
- `type SYM { SIZE n, ALIGN n; [COPY;] OFFSET = TYPE; ... }`: a struct or tuple, its fields in declaration order.
  Lines other than these mean an enum or a union.
- `/* PATH */`, then `SIG (...) -> T` for some, then `fn SYM(TYPES): T {`: a function. The program's own have paths
  starting `::"bin#"::`.
- In a body: `let varN: TYPE;`, drop flags `let dfN = 0;`, and blocks `N: { ... }`. Parameters are `argN`, the result
  `RETURN`.

## A block

Statements, then one terminator.

| Statement | Form |
|---|---|
| assignment | `ASSIGN PLACE = RVALUE;` |
| end of storage | `SCOPEEND var1 var2;` |
| two-phase mark | `TWOPHASE varN;` before the borrow |
| drop | `DROP PLACE;` |
| drop flags | `SETFLAG dfN = 0;`, `SAVEFLAG`, `LOADFLAG` |
| callee record | `CALLEE SYM(TYPES, ): T /* PATH */;` before a `CALL` |
| inline assembly | `ASM`, `ASM2` |

| Terminator | Form |
|---|---|
| jump | `GOTO n` |
| branch | `IF PLACE goto a else b` |
| call | `CALL PLACE = SYM(OPERANDS, ) goto ok else unwind` |
| match | `SWITCH PLACE { a, b }`, `SWITCHVALUE` for integers and strings |
| end | `RETURN`, `DIVERGE` (the unwind path), `PANIC`, `INCOMPLETE` |

- **Places**: `varN`, `argN`, `RETURN`, `(*PLACE)`, `PLACE.i` (field), `PLACE@i` (enum variant), `PLACE[varN]`.
- **Rvalues**: an operand (`=PLACE`, or a constant such as `+1 i32`, `1 usize`, `"a"`), `&PLACE`, `&mut PLACE`,
  `BINOP a OP b`, `UNIOP OP a`, `CAST PLACE as TYPE`, `ENUM SYM i { ... }`, `UNION`, `{ a, b, }: SYM` (struct),
  `( a, b, )`, `[ a, b, ]`, `MAKEDST`, `DSTPTR`, `DSTMETA`, `ADDROF SYM`.

`tests/mrustc-lean/loans.sh` reads the dumps of all the borrow-checking cases and fails on a line of a program's
function that starts with a word not listed here, so a change of the pinned mrustc that adds a statement is noticed.
