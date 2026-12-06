# PHP to Path B IR (tools/phpfe)

Status: **first implementation.** A PHP 8.3 subset compiles to native executables through the Path B IR and QBE.
`tests/phpfe/run.sh` checks 23 programs whose stdout and exit status equal the `php` CLI's (8.3.6), 17 runtime errors
whose status and first error line (file and line included) equal php's, and 12 constructs that are refused by name.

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
prog.php  --php with php-ast, tools/phpfe/php_ast_dump.php-->  PHP's syntax tree, as text
          --tools/phpfe/php_tree.cpp, php_lower.cpp-->  Path B IR, (producer "php")
          --scripts/pathb-qbe-emit.rb (run by scripts/mrb.rb)-->  QBE IL  --build/qbe/qbe-->  assembly
          --cc, with tools/phpfe/runtime/{phprt.c,driver.c}-->  prog
```

The front end is a producer in the sense of docs/notes/pathb-stage2.md section 1: it emits only forms the IR already
has, and PHP's value model lives in the runtime, reached through `(call ...)`. The emitter needs no change.

### The parser: PHP's own, through php-ast

The front end does not parse PHP itself. `php_ast_dump.php` runs in the php CLI and parses the file with the engine's
parser through the [php-ast](https://github.com/nikic/php-ast) extension (AST version 90; `php8.3-ast` on Debian and
Ubuntu, `php-ast` from PECL), so the tree is the one php compiles: every syntax PHP 8.3 takes is read the same way,
and a file php does not parse is a `syntax error: ...` (status 1) with php's message. The tree is printed as text,
`(KIND FLAGS LINE KEY VALUE ...)` (the format is described at the top of `php_ast_dump.php`), and read by
`php_tree.cpp` into generic nodes, which `php_lower.cpp` lowers by kind and child name; a kind it does not take is
refused by name. `php_lower prog.php` runs the dumper itself (`$PHP`, default `php`); `php_lower --tree FILE prog.php`
reads a tree printed before. There is no other parser.

php-ast stores the magic constants (`__LINE__`, ...) with the engine's token number, and the `MAGIC_*` values of the
packaged php8.3-ast 1.1.0 do not match the engine's tokens, so the dumper names them from `token_name()` instead.

### Why not PHP's bytecode

The other language producers (Lua 5.4, MicroPython, mruby, Squirrel, CPython) decode the reference compiler's
bytecode. PHP has no bytecode file; the only dump of its opcodes is opcache's debug output
(`php -d opcache.enable_cli=1 -d opcache.opt_debug_level=0x10000 -d opcache.file_update_protection=0`), which loses
information: a constant array literal prints as `array(...)` with no contents, and string literals are printed raw
(not escaped), so `"a\")"` cannot be told from the end of the operand. The syntax tree keeps everything, and the
reference interpreter stays the oracle.

## Lowering

Every PHP function, method and closure body is an IR function with one signature,
`(PV *ret, PV *args, int nargs, PObj *self, PClass *called)`: `php_fn_NAME` for a function (NAME lowercased, as PHP
function names are case-insensitive), `php_m_CLASS_NAME` for a method (`self` is `$this`, `called` the class
`static::` names), `php_cl_N` for a closure (`self` is the Closure object, which holds the bound variables, `$this` and
the scope), and `php_main` for the top-level code, called by `runtime/driver.c`.

- **Values.** A `PV` is 16 bytes, the IR's `(abi-type "PV" 16 8 (memory))`: the tag at offset 0 (Zend's `IS_UNDEF`
  ... `IS_OBJECT` numbers, and `IS_REFERENCE` for a value shared by `&`), the payload at offset 8 (an integer, the bits
  of a double, or the address of a string, array, object or reference box).
- **Frames.** A function's variables and temporaries are one stack slot, `frame`, an array of PV: the variables first
  (`$this`, the parameters, a closure's bound variables, then every `$name` of the body in order of appearance), then
  the temporaries of the statement being lowered (reused from one statement to the next). `phprt_frame_init` marks them
  undefined; `phprt_frame_release` lets go of the references a frame holds before it returns.
- **Declarations.** `php_main` starts by registering the functions (for calls by name: callables, `call_user_func`)
  and the classes, parents and interfaces first: `phprt_class_begin`, the constants, properties (promoted constructor
  parameters included) and methods, `phprt_class_end` (which links the inherited members and checks abstract methods,
  final and visibility rules), then the constant expressions (class constants, property defaults, enum case values).
  A trait's members are copied into each class that uses it.
- **Control flow** is IR: `if`, the loops, `switch`, `match` (strict `===` arms, UnhandledMatchError), `break N` and
  `continue N`, `&&`, `||`, `?:`, `??`, `?->` (a null ends the chain) are labels and gotos. Calls between user functions
  are direct calls; the arguments are consecutive values of the caller's frame. Method calls, static calls, `new`, calls
  of a callable value and `...` unpacking resolve the target at run time (`phprt_resolve_*`, into three frame values)
  and call through it; whether an argument goes by reference is the target's, read at run time for those.
- **Exceptions.** `try` pushes a handler (`phprt_try_push`) and calls `_setjmp` on it; `throw` and every runtime
  error longjmp to the innermost handler, whose code dispatches on the catch clauses (`phprt_exc_is`). `return`,
  `break` and `continue` out of a `try` pop its handler and run its `finally` block on the way.
- **References.** `=&`, by-reference parameters, `foreach (... as &$v)`, `[&$x]`, `use (&$x)`, `global` and `static`
  make the two places share one reference box (`phprt_assign_ref`); reads see through it, writes go to it.
- **Operations** on values are runtime calls (`phprt_binop`, `phprt_unop`, `phprt_incdec`, `phprt_dim_r`,
  `phprt_prop_r`, ...). `phprt_line` follows the statement being run, for the file and line errors and new exceptions
  name.
- **Evaluation order** follows the Zend compiler where it shows: a variable operand is read when the operator runs (in
  `$i + $i++` the left operand sees the increment, as in php), the offsets of an assignment target are evaluated
  before the value, and the element is fetched for writing after it.

## Runtime (tools/phpfe/runtime)

`phprt.c` holds the values, operators, arrays and builtins; `phprt_obj.c` the references, classes, objects, closures
and exceptions; `phprt_int.h` what the two share.

- PHP 8 semantics: loose comparison with numeric strings (`"abc" == 0` is false, `"10" == "1e1"` is true), `>` as a
  swapped `<`, `===`, `<=>` including arrays and objects; integer overflow of `+ - * ** ++ --` to float; `/` giving an
  integer when exact; `%` on integers; non-numeric strings and arrays in arithmetic raise TypeError, leading-numeric
  strings warn.
- Floats print as php does: `echo` and string conversion with precision 14 (`1.0E+25`, `0.33333333333333`),
  `var_dump` with serialize_precision -1 (the shortest round-trip digits, `float(0.30000000000000004)`).
- Arrays are ordered hash tables with PHP's key normalization (`"7"` is 7, `true` is 1, `2.7` is 2, `null` is `""`)
  and the 8.3 rule for the next index after a negative key. Value semantics are copy-on-write through a reference
  count that is incremented on every copy and decremented only when a holder separates: a shared array is copied
  before a write, which is correct and can copy more often than php. A copied array keeps the references that are
  shared (Zend's rule). Nothing is freed.
- Objects: properties by visibility (a subclass's private property of the same name as an ancestor's is a second
  one), typed and readonly properties, dynamic properties (deprecated except on stdClass), magic methods (`__get`,
  `__set`, `__isset`, `__unset`, `__call`, `__callStatic`, `__invoke`, `__toString`, `__clone`), `ArrayAccess`,
  `Countable`, `Iterator` and `IteratorAggregate` in `foreach`, enums (cases, `from`, `tryFrom`, `cases()`), Closure
  (`bind`, `bindTo`, `call`, `fromCallable`), and the Exception and Error classes with php's messages.
- Errors are exceptions: an uncaught one prints `PHP Fatal error:  Uncaught ...` with php's text, file and line on
  stderr and exits 255. Warnings go to stderr and the program goes on, as with the CLI's default settings.
- Builtins: the functions of `tools/phpfe/php_builtins.inc` (strings, math, arrays, sorting by value, key and callback,
  `array_map`/`array_filter`/`array_reduce`/`array_walk`, `call_user_func`, `printf`/`sprintf`, `var_dump`, `print_r`,
  the class and object functions, `define`/`constant`, ...). The test suite checks that php has each of them.

## The subset

Every syntax of PHP 8.3 is parsed (by PHP); the lowering takes the following and refuses the rest by name.

Taken: functions (called before or after their declaration) with defaults, by-reference and variadic parameters, and
any declared type (scalar, class, nullable, union, `self`, `static`, `callable`, `iterable`; coerced as weak mode does,
or strict with `declare(strict_types=1)`); closures and arrow functions (`use` by value and by reference, `static`,
bound `$this`), first-class callables (`f(...)`, `$o->m(...)`), callable strings and arrays, calls of a callable value,
argument unpacking; classes, abstract and final classes, interfaces, traits, enums (pure and backed, with methods,
constants and interfaces), constructor promotion, static properties and methods, class constants, `self`, `parent`,
`static`, `X::class`, `instanceof`, `clone`, `new` with a class name in a variable, `?->`; `try`/`catch` (several and
union types)/`finally`, `throw` as a statement and an expression; `match`; references (`=&`, `&` parameters,
`foreach` by reference, `[&$x]`), `global`, `static` variables; `const` and `define`; integers, floats, strings with
every escape and interpolation, heredoc and nowdoc; arrays (literals with keys and `...` spreads, nested reads and
writes, `[]` appends, `unset`, destructuring, also in `foreach`); every arithmetic, string, bitwise, comparison and
logical operator, compound assignments, casts (`(object)` included), `isset`, `empty`, `print`, `exit`/`die`, the
magic constants; the alternative control syntax; inline HTML around `<?php ... ?>` and `<?= ... ?>`.

Refused (exit 3, `refused: WHAT (line N)`): anonymous classes, destructors (`__destruct`: objects are never freed),
dynamic property and method names (`$o->$name`), variable variables, named arguments, generators, namespaces,
`include`/`require`, `goto`, string offsets as write targets, functions and classes declared inside blocks or other
functions, the superglobals and `$argv`, and unknown functions.

## Known differences

- Objects are never freed, so php's reuse of a freed object's id (`#3` in `var_dump`) is not reproduced: a program
  that drops objects and dumps later ones shows higher ids. `spl_object_id` differs in the same way.
- Only the first line of an uncaught error is php's: the `Stack trace:` lines name `{main}` only.
- `var_dump` of a first-class callable of a builtin (`strlen(...)`) omits the parameter list php shows.
- Writing through an element of an `ArrayAccess` object (`$o['a']['b'] = 1`, `$o['a'] .= 'x'`) changes a copy, as php
  does with its "Indirect modification" notice, but the notice is not printed.
- `sprintf("%.2f")` and `round` follow php (round's pre-rounding is PHP 8.3's `_php_math_round`), but `%g` and `%G`
  stop the program with a ValueError.
- Reading an undefined variable gives null without php's warning. The other warnings (undefined key, array to string
  conversion, non-numeric value) are printed with php's text but without the file and line; the suite does not compare
  stderr for programs that run to the end.
