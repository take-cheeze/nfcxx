# Reproducible builds and read-only installs

The same source gives the same object and program, whatever the directory, the user and the time, and an installed copy of
nfcxx that cannot be written works. This is what a Nix derivation needs of a compiler (`docs/notes/nix.md`).
Test: `tests/determinism/reproducible.sh` (and `tests/determinism/run.sh`: repeated compiles in one directory).

| Input | Effect |
| --- | --- |
| `SOURCE_DATE_EPOCH=N` | `__DATE__` and `__TIME__` are that time in UTC, as with gcc; a value that is no such number is an error |
| `-fmacro-prefix-map=OLD=NEW` | `__FILE__`, `__BASE_FILE__`, `__builtin_FILE()` and `std::source_location`: a name that starts with OLD starts with NEW instead |
| `-fdebug-prefix-map=OLD=NEW` | the same for the names and the compile directory in the debug information |
| `-ffile-prefix-map=OLD=NEW` | both |
| `NFCXX_PATHB_FALLBACK=none` | no silent change of tools: a program that the default Path B does not build is an error instead of a gcc build, and so is a missing `tools/qbe-as` (gas otherwise). `nfcc` has it too |

They hold for C and C++, for Path B and the gcc backend, and with `-flto`. As with gcc, the last map that matches is used.
(GCC 13 applies `-ffile-prefix-map` after every `-fmacro-prefix-map`, whatever their order; here the order is the command line's.)

**File names.** The driver gives the front end real paths, but `__FILE__` is the name as the command line gave it, as with
g++: `src/f.cpp`, `src/inc/h.h` for `#include "inc/h.h"` in it, `lib/l.h` for a header of `-Ilib`. A name that `#line` gave is kept.

**Headers.** libstdc++'s assertions put its headers' paths in the program (`_GLIBCXX_ASSERTIONS`, `std::regex`), so a Nix
closure of the program holds all of gcc. `-ffile-prefix-map=/nix/store/HASH-gcc-VERSION=/gcc` takes them out.

**What is not covered.** `__TIMESTAMP__` is the file's modification time in local time, as with gcc. The host's `cc`, `ld` and,
for headers, `g++` are inputs of the build: Nix pins them.

## How it is done

`be/nfcxx_repro.h` has the three lookups (the date, the given name, the maps). EDG is a submodule, so `scripts/edg-repro.rb`
patches copies of `fe_init.c`, `macro.c` and `interpret.c`: in `scripts/setup-pathb.sh`'s tree, on top of its other edits, and for
`scripts/setup-edg.sh` in `build/edg/repro-src`, which `scripts/edg-repro.cmake` compiles in place of the submodule's files.

- `NFCXX_PREFIX_MAP`: the options, one a line. A value from outside is for every command, before its own options (`nix/hook.sh`). `scripts/nfcxx.rb` and `scripts/nfcc.rb` export it; the front ends, `tools/qbe-as`
  (the compile directory), gas and `scripts/gcc-cc.rb` read it. It is in the compile cache's key, as is `SOURCE_DATE_EPOCH`.
- `NFCXX_FILE_SPELLING`: lines "real path, tab, name as given" (`HostSys.file_spelling`), set for each front end call.
- With `-g` on the gcc backend, `scripts/gcc-cc.rb` also maps the temporary directories of the generated C.

## A tree that cannot be written

What a setup made is used where it is. Files made on first use (`scripts/pathb-ldrt.rb`'s link scripts, which name their
archives by absolute path, and `scripts/ehshim.rb`'s object for another g++) go to a directory of the user's
(`scripts/state-dir.rb`): the first that can be written of `NFCXX_STATE_DIR`, `$XDG_CACHE_HOME/nfcxx`, `~/.cache/nfcxx` and
`$TMPDIR/nfcxx-UID`. A `HOME` that does not exist is not made (Nix's `/homeless-shelter`). The last one is in a directory that others may
write, so it is taken only when it is this user's own and nobody else can write it.

`PATHB_LDRT_OUT` and `NFCXX_EHSHIM_DIR` still name the directories one by one.
