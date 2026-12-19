# mrbbc: from name strings to ids

Goal: stop carrying the symbol name strings on flash-limited targets (the Wio Terminal build of rpg-maker-clone).

## Inventory (Wio world, `--sym-ids`)

The symbol table holds 6,302 names: 86,553 bytes of strings and 25,208 bytes of pointers.

| the name is | names | string bytes |
|---|---|---|
| a string literal or `MRB_SYM` of the C sources (runtime, natives, app) | 477 | 3,802 |
| else a Symbol literal, constant, global or keyword of the program | 2,201 | 27,547 |
| else also a String literal of the program | 21 | 195 |
| else an instance variable only | 796 | 9,967 |
| else a method name only | 2,610 | 41,369 |
| else no use found in the bytecode | 197 | 3,673 |

In the runtime, a name travels as `const char *`. Method tables, instance variable lists and constants are matched by
`strcmp` (or by pointer first), and about 300 places read a name's bytes (messages, `inspect`, prefix and suffix tests,
names derived from other names such as `x=` and `@x`).

## Rewriting the dispatcher comparisons does not pay

A source rewriter turned the long dispatchers' `strcmp(name, "x") == 0` chains into `name_id == BSYM_x`, with one id
lookup on entry. The Wio firmware grew, so it is not used. Where a dispatcher's name is a constant at the call, the
compiler folds the `strcmp` chain and drops the arms the program cannot reach (Base64 and SecureRandom code came back
when it could not), and the id table costs about 1 KB.

| Wio, internal + QSPI | change |
|---|---|
| 19 dispatchers rewritten | +5,112 bytes |
| the two whose arms fold away left alone (17 rewritten) | +1,720 bytes |

It also would not let a name go: the literals a dispatcher compares are still strings, 3.8 KB of the table.

## Why `--no-sym-names` does not run

- It passes no sorted index to `mrbbc_symtab_init`, so `intern` cannot find even the names the table keeps, and gives
  them new run-time ids.
- Every dropped name is the one placeholder `<sym>`, so a method defined under a dropped name cannot be matched with a
  call of it.
- It uses the `--strip-symtab` layout, which turns off ROM constants.

So it stays off.

## What dropping names needs

1. Names matched by id, not by bytes. The dependable way is a distinct C type for a name in place of `const char *`, so
   the compiler finds each of the places that reads bytes; `--sym-ids` keeps its table layout, searched part first.
2. A decision on what Ruby can observe. Choices:

| choice | flash saved (estimate) | behaviour |
|---|---|---|
| store the table as one byte string with 16-bit offsets | about 12 KB | unchanged; needs neither step above |
| compress the names, decode one when its text is asked for | about 58 KB (byte-pair coding of all names: 112 KB to 53 KB) | unchanged; RAM for each name decoded |
| drop instance-variable-only, method-only and unused names | about 69 KB | `NoMethodError` and `ArgumentError` messages, `inspect` of an object's instance variables, `instance_variables` and `methods` no longer show those names |
