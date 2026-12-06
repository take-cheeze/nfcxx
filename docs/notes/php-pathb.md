# PHP to Path B IR (tools/phpfe)

Status: **first implementation.** A PHP 8.3 subset compiles to native executables through the Path B IR and QBE.
`tests/phpfe/run.sh` checks 14 programs whose stdout and exit status equal the `php` CLI's (8.3.6), 15 runtime errors
whose status and first error line equal php's, and 20 constructs that are refused by name.

```
./nfcxx prog.php -o prog                  # the driver's .php route (scripts/nfcxx-php.rb), by scripts/php-build.sh
./nfcxx --emit-ir prog.php                # print the IR
scripts/php-build.sh prog.php -o prog     # the same build without the driver (front end and runtime built into build/phpfe)
tests/phpfe/run.sh                        # the suite against php (skips, exit 77, without php)
```

## The driver

`./nfcxx` takes a `.php` input before any other route (`scripts/nfcxx.rb` calls `scripts/nfcxx-php.rb`, which runs
`scripts/php-build.sh`). Its options are `-o FILE` (default `a.out`), `--emit-ir`, `--keep-intermediates` (or
`NFCXX_KEEP_INTERMEDIATES=1`; the directory is named on stderr), and `-O0`..`-O3`, `-Os`, `-g`, `-w`, which are taken and
ignored. The program is linked with the PHP runtime as a whole, so a `.php` input is built alone: another input, `-c`,
`-S`, `-E`, `-shared` or any other option is refused with status 2. A construct outside the subset exits 3 with the
front end's `refused:` line.

## Pipeline

```
prog.php  --tools/phpfe/php_parse.cpp-->  syntax tree (php_ast.hpp)
          --tools/phpfe/php_lower.cpp-->  Path B IR, (producer "php")
          --scripts/pathb-qbe-emit.rb (run by scripts/mrb.rb)-->  QBE IL  --build/qbe/qbe-->  assembly
          --cc, with tools/phpfe/runtime/{phprt.c,driver.c}-->  prog
```

The front end is a producer in the sense of docs/notes/pathb-stage2.md section 1: it emits only forms the IR already
has, and PHP's value model lives in the runtime, reached through `(call ...)`. The emitter needs no change.

### Why a source front end and not PHP's bytecode

The other language producers (Lua 5.4, MicroPython, mruby, Squirrel, CPython) decode the reference compiler's
bytecode. PHP has no bytecode file; the only dump of its opcodes is opcache's debug output
(`php -d opcache.enable_cli=1 -d opcache.opt_debug_level=0x10000 -d opcache.file_update_protection=0`), which loses
information: a constant array literal prints as `array(...)` with no contents, and string literals are printed raw
(not escaped), so `"a\")"` cannot be told from the end of the operand. So the front end parses the source itself,
and the reference interpreter is the oracle.

## Lowering

Each PHP function is an IR function `php_fn_NAME(PV *ret, PV *args, int nargs)` (NAME lowercased, as PHP function
names are case-insensitive); the file's top-level code is `php_main(PV *ret)`, called by `runtime/driver.c`.

- **Values.** A `PV` is 16 bytes, the IR's `(abi-type "PV" 16 8 (memory))`: the tag at offset 0 (Zend's `IS_UNDEF`
  ... `IS_ARRAY` numbers), the payload at offset 8 (an integer, the bits of a double, or the address of a string or
  array object).
- **Frames.** A function's variables and temporaries are one stack slot, `frame`, an array of PV: the variables first
  (parameters, then every `$name` of the body in order of appearance), then the temporaries of the statement being
  lowered (reused from one statement to the next). `phprt_frame_init` marks them undefined.
- **Control flow** is IR: `if`, `while`, `do`-`while`, `for`, `foreach`, `switch` (loose `==` matching, fallthrough),
  `break N`/`continue N`, `&&`, `||`, `and`, `or`, `?:`, `??`, `??=` are labels and gotos. Calls between user
  functions are direct calls; the arguments are consecutive values of the caller's frame. Missing arguments raise
  ArgumentCountError (`phprt_check_args`); defaults are evaluated in the callee.
- **Operations** on values are runtime calls (`phprt_binop`, `phprt_unop`, `phprt_incdec`, `phprt_dim_r`, ...).
- **Evaluation order** follows the Zend compiler where it shows: a variable operand is read when the operator runs (in
  `$i + $i++` the left operand sees the increment, as in php), the offsets of an assignment target are evaluated
  before the value, and the element is fetched for writing after it.

## Runtime (tools/phpfe/runtime/phprt.c)

- PHP 8 semantics: loose comparison with numeric strings (`"abc" == 0` is false, `"10" == "1e1"` is true), `>` as a
  swapped `<`, `===`, `<=>` including arrays; integer overflow of `+ - * ** ++ --` to float; `/` giving an integer
  when exact; `%` on integers; non-numeric strings and arrays in arithmetic raise TypeError, leading-numeric strings
  warn.
- Floats print as php does: `echo` and string conversion with precision 14 (`1.0E+25`, `0.33333333333333`),
  `var_dump` with serialize_precision -1 (the shortest round-trip digits, `float(0.30000000000000004)`).
- Arrays are ordered hash tables with PHP's key normalization (`"7"` is 7, `true` is 1, `2.7` is 2, `null` is `""`)
  and the 8.3 rule for the next index after a negative key. Value semantics are copy-on-write through a reference
  count that is incremented on every copy and decremented only when a holder separates: a shared array is copied
  before a write, which is correct and can copy more often than php. Nothing is freed.
- Runtime errors print `PHP Fatal error:  Uncaught KIND: MESSAGE` on stderr (php's first line without the file and
  line) and exit 255; warnings go to stderr and the program goes on, as with the CLI's default settings.
- Builtins: the functions of `tools/phpfe/php_builtins.inc` (strings, math, arrays, `printf`/`sprintf`, `var_dump`,
  `print_r`, `sort`/`rsort`, `array_push`/`array_pop`/`array_shift` by reference, ...). The test suite checks that php
  has each of them.

## The subset

Taken: functions at the top level (called before or after their declaration), parameters with defaults and scalar or
array types (`int`, `float`, `string`, `bool`, `array`, `mixed`, nullable `?T`; coerced as weak mode does, or strict
with `declare(strict_types=1)`), return types; integers (decimal, hex, octal, binary, `_` separators), floats, strings
(single- and double-quoted with all escapes, interpolation of `$x`, `$x[k]`, `{$expr}`), heredoc and nowdoc;
constants `true false null PHP_EOL PHP_INT_MAX PHP_INT_MIN PHP_INT_SIZE PHP_FLOAT_EPSILON M_PI INF NAN STR_PAD_*`;
arrays (literals with keys, nested reads and writes, `[]` appends, `unset`, destructuring `[$a, 'k' => $b] = ...`,
also in `foreach`); every arithmetic, string, bitwise, comparison and logical operator, compound assignments, casts,
`isset`, `empty`, `print`, `exit`/`die`; inline HTML around `<?php ... ?>`.

Refused (exit 3, `refused: WHAT (line N)`): classes and objects, closures and arrow functions, references (`&`),
`global` and `static` variables, variable variables, `try`/`throw`, `match`, namespaces, `include`/`require`,
generators, union types, variadics and named arguments, string offsets as write targets, functions declared inside
blocks, the superglobals and `$argv`, unknown functions and constants, and a builtin called with a wrong number of
arguments.

## Known differences

- A runtime error names no file or line, and the `Stack trace:` lines php prints after the first line are not printed.
- `sprintf("%.2f")` and `round` follow php (round's pre-rounding is PHP 8.3's `_php_math_round`), but `%g` and `%G`
  stop the program with a ValueError.
- Reading an undefined variable gives null without php's warning. The other warnings (undefined key, array to string
  conversion, non-numeric value) are printed with php's text but without the file and line; the suite does not compare
  stderr for programs that run to the end.
