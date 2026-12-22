# Path B link-time optimization (`-flto`)

`nfcxx -flto` and `nfcc -flto` on the Path B back end: the inliner and the other IR passes of `scripts/pathb-ir-opt.rb` run on
all the units of a link at once, not on each unit alone. x86-64 Linux (ELF). Test: `tests/lto/run.sh`. The gcc backend
(`--backend=gcc`) accepts the option and ignores it, as both backends did before.

    ./nfcxx -O2 -flto -c a.cpp -o a.o        # a.o: the object as without -flto, and the unit's IR in the section .nfcxx.lto
    ./nfcxx -O2 -flto -c b.cpp -o b.o
    ./nfcxx -flto a.o b.o -o prog            # a.o and b.o are compiled again as one module, then linked
    ./nfcxx -O2 -flto a.cpp b.cpp -o prog    # the same in one command
    NFCXX_LTO_VERBOSE=1 ./nfcxx -flto ...    # says on standard error which objects were merged and why another was not

`-flto=VALUE` is `-flto` (gcc's values choose its partitioning and its jobs; there is one partition here). `-fno-lto` undoes
it, and the last of the two wins. `NFCXX_LTO=1` is the option's environment fallback, for build systems that cannot change a
command line.

## What a compile does

`scripts/pathb-cc.rb --lto` (the drivers export `NFCXX_LTO=1`, which is the same) builds the object as always and then adds
one section to it with `objcopy`: `.nfcxx.lto`, flagged `SHF_EXCLUDE`, so the linker drops it from every program and
shared object. Its content is gzip of

    nfcxx-lto 1 OPTIONS      one line: the code options of this compile, separated by \x1f
    the IR text              as the front end wrote it, before the IR passes (after -funsigned-char's renaming)

The objects are "fat" in gcc's terms: each is a complete object. A link without `-flto`, a link by another driver, an archive
and `ld -r` all work on them as on any object, and every way the link-time step can fail ends in the ordinary link of the
same files.

OPTIONS are the options of `pathb-cc.rb` that change the code and that the compile of the merged module must repeat
(`LTO_SAME` in the script: `--pic`, `--no-pie`, `-g`, `--ir-opt=`, the vectorizer's, `-ffunction-sections`, ...). The front
end's options (`-I`, `-D`, `-std=`) are not part of it: they are already in the IR.

The IR is not stored, with a message, for a unit compiled with `--asan`, `--safe-pointers`, `--profile`, `--profile-ir`,
`-fsanitize=` (their checks and counters are per unit), for a `.cu` host unit, for a unit with GNU vector helpers (a native
object of that unit), and for the other targets (`--i386`, `--target=mingw64`, `--target=csky`, Mach-O).

## What a link does

The Path B link of both drivers hands its objects and libraries to `scripts/pathb-lto.rb` when `-flto` is on the link's
command line. That script

1. reads `.nfcxx.lto` from each `.o` argument (its own ELF section reader; archives and shared objects are not looked into,
   and an object that `ld -r` joined from several units is left alone);
2. groups the units by their OPTIONS line. A group of one is left alone;
3. merges each group with `scripts/pathb-lto-merge.rb` (below);
4. compiles the merged module with `scripts/pathb-cc.rb --lto-ir=FILE OPTIONS`: no front end, then the same passes and the same
   route as a unit;
5. prints the link's list with the first merged object replaced by the new one and the other merged ones removed.

Then the link runs as before on that list. When the merge refuses or the merged module does not compile, the list is the one
given and a message names the reason.

## The merge

`scripts/pathb-lto-merge.rb -o merged.ir a.ir b.ir ...` works on the text: a line that starts with `(` starts a top-level
form (the printer indents everything else and escapes newlines in strings), so it needs no parser for the function bodies.
The grammar is `docs/notes/pathb-stage2.md`, section 6. The units stay in the link's order, each form in its unit's order,
so static initializers run in the order of the ordinary link.

| In the units | In the merged module |
| --- | --- |
| a `(static)` function or object, or a `(data ...)` string, whose name another merged unit also spells (as a definition, `&"f"` or `@"x"`) | renamed `NAME.ltoK` in its unit (K: the unit's index), at the definition and at each reference. A name no other unit spells keeps its name |
| `(weak)` (COMDAT) definitions of one symbol in several units | the first unit's is kept, as the link keeps one |
| a strong definition and a `(weak)` or `(weak attr)` one | the strong one; `(weak attr)` over `(weak)` |
| two strong definitions | no merge at all (exit 3): the ordinary link reports the duplicate |
| `(global ... (extern))` of an object another unit defines | dropped |
| `(global ... (extern))` in several units, none defines it | one; `(weak) (extern)` only when every unit that declares it does so weak |
| `(declare "f" (weak))` | dropped when a unit defines `f` or refers to it without the declaration (the reference is then strong, as the link would resolve it); else one |
| `(abi-type ...)`, `(x87-thunk call ...)` | once |
| `(x87-thunk entry "f" ...)` | with the definition of `f` that is kept |

A unit is left out of the merge, and stays the object it was, when

- its `(layout ...)` differs from the first unit's;
- it has a top-level form the script does not know (a newer front end);
- one of its `(abi-type ...)` differs from a merged unit's of the same name (two C units with different `struct S`);
- it needs a rename of a function or object and has an inline asm block (the template may spell the name), or the name
  belongs to an `(alias ...)` or an x87 thunk.

Why the renaming rule is "another unit spells the name", not "another unit defines it": unit A's `static int f()` and unit
B's call of an external `f()` that a third object defines would otherwise meet in one module, and B's call would bind to
A's function. `tests/lto/src/c1.c` and `c2.c` have that case (`outside`).

## What is not done

- **Symbols are not internalized.** A strong definition stays an external symbol of the merged object even when only merged
  units use it, so the function is still emitted after every call of it was inlined. That needs the list of symbols the
  rest of the link refers to (the other objects, the archives, and the shared libraries, which may call into the program:
  a replaced `operator new`, for one). `-ffunction-sections -Wl,--gc-sections` drops the unused copies in the meantime.
- **Archives.** The members of a `.a` built from `-flto` objects are linked as they are.
- **Slim objects.** Every unit is compiled twice, once at `-c` and once in the merged module, and the merged module is one
  `pathb-cc.rb` run on one core. `-fno-fat-lto-objects` is accepted and changes nothing.
- **`-shared`.** A Path B link of a shared object merges its objects like a program's. A call of an exported function from
  another unit of the library may then be inlined, so a definition that interposes it at load time does not reach that
  call: what the inliner already does inside one unit.
- The inliner's caps (`--max-growth`, `docs/notes/pathb-ir-passes.md`) are per module, so a merged module shares one budget.

## Measurements (2026-12-22, x86-64 Linux, this container)

`tools/qbe-as` (five C++ units, libstdc++ heavy), `-O2`:

| | plain link | `-flto` |
| --- | ---: | ---: |
| compile of the five units | 43 s | 43 s (the IR section adds about 80 KB per object) |
| link | 0.3 s | 37.6 s |
| `.text` | 459,641 B | 389,281 B (-15.3%) |
| assembling a 480 KB file, mean of 5 | 8 to 9 ms | 8 to 9 ms |

Both programs write the same object for that input. The size drops because each COMDAT function is compiled once for the
whole program and the pruning sees every unit; the run time of this program does not change. No larger program was measured.

`tests/multi-tu` (`main.cpp a.cpp b.cpp c.cpp`): `.text` 74,529 B plain, 61,946 B with `-flto`; `tests/multi-tu/run.sh` passes
with `NFCXX_LTO=1` in the environment.
