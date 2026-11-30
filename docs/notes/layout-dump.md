# Class layout dumps

The compilers' class layout dumps, served by nfcxx (`scripts/nfcxx-layout-dump.rb`, `be/nfcxx_layout.c`):

| Spelling | Compiler | What it prints |
| --- | --- | --- |
| `-fdump-record-layouts` | clang `-cc1` | the record layouts (offsets, bases, the vtable pointer, sizes) |
| `-fdump-vtable-layouts` | clang `-cc1` | the virtual functions each class declares |
| `-fdump-lang-class` / `-fdump-lang-class=FILE` | gcc | the class report, to `<stem>.class` or FILE (`stdout`, `stderr` name the streams) |
| `/d1reportAllClassLayout` | MSVC | the report for every class of the source |
| `/d1reportSingleClassLayout<C>` | MSVC | the report for class `C` |

```
./nfcxx -fdump-record-layouts x.cpp -o x       # the dump on stdout, then the program is built as usual
./nfcxx -fdump-lang-class=x.class x.cpp -o x   # gcc's spelling: the report in x.class
./nfcxx /d1reportSingleClassLayoutX x.cpp -o x # MSVC's spelling: only class X
tests/layout/run.sh                            # checks the dump against the host compiler's offsetof / sizeof
```

## How it works

The driver runs the dump first, for each C++ input, and removes the dump options before the compile goes on
(`scripts/nfcxx.rb`). The dump is the layout front end (`scripts/setup-layout-edg.sh`, a cpfe built like the
libclang-edg one: `3rd/edg` is not modified, and `be/nfcxx_layout.c` replaces the C++-generating back end). The
back end walks the primary file's classes and reads EDG's own layout: `field->offset` and bit offsets,
`base->offset`, `needs_virtual_function_table`, `type->size` and `type->alignment`. Build it once:
`scripts/setup-layout-edg.sh` (about 3 minutes).

## What is checked

`tests/layout/run.sh` builds `tests/layout/classes.cpp` with g++ (`-DLAYOUT_CHECK`, which prints every
`offsetof`, `sizeof` and `alignof`) and compares them with the dump's offsets and sizes: 30 values for the current
classes (a vptr, a base, bit-fields, a virtual base, an empty class, padding).

## Limits

- The text is nfcxx's own, shaped like clang's record layout. It is not the byte-for-byte output of gcc, clang or
  MSVC, and the output format of the article's sample was not verified (the article was not readable verbatim).
- Base-class members are not expanded (a base is one line, with its offset); clang expands them.
- The vtable report lists the virtual functions each class declares, in declaration order. It does not number the
  ABI's slots, and does not print the offset-to-top or RTTI entries clang prints.
- A virtual base has no offset in the object, so it is printed as `-`.
- Class templates are not printed (their patterns are not complete classes); C inputs are skipped.
- The MSVC spellings print nfcxx's report, not MSVC's. The layouts are the Itanium ABI's (x86-64 Linux).
