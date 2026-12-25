# PHP to Path B IR (tools/phpfe)

Status: **first implementation.** A PHP 8.3 subset compiles to native executables through the Path B IR and QBE.
`tests/phpfe/run.sh` checks 31 programs (one of several files) whose stdout and exit status equal the `php` CLI's
(8.3.6), 18 runtime errors whose status and first error line (file and line included) equal php's, and 4 constructs
that are refused by name.

```
./nfcxx prog.php -o prog                  # the driver's .php route (scripts/nfcxx-php.rb), by scripts/php-build.sh
./nfcxx --emit-ir prog.php                # print the IR
scripts/php-build.sh prog.php -o prog     # the same build without the driver (front end and runtime built into build/phpfe)
scripts/php-build.sh main.php --root DIR -o prog   # a program of many files: every *.php under DIR compiled in
scripts/php-build.sh --composer DIR -o prog        # a Composer project (installed), from its composer.json "bin"
./nfcxx DIR/composer.json [entry.php] -o prog      # the same by the driver
tests/phpfe/run.sh                        # the suite against php (skips, exit 77, without php)
```

## The driver

`./nfcxx` takes a `.php` input before any other route (`scripts/nfcxx.rb` calls `scripts/nfcxx-php.rb`, which runs
`scripts/php-build.sh`). Its options are `-o FILE` (default `a.out`), `--emit-ir`, `--keep-intermediates` (or
`NFCXX_KEEP_INTERMEDIATES=1`; the directory is named on stderr), `--php-strict-types` (see "Strict types"), and `-O0`..`-O3`, `-Os`, `-g`, `-w`, which are taken and
ignored. The program is linked with the PHP runtime as a whole, so a `.php` input is built alone: another input, `-c`,
`-S`, `-E`, `-shared` or any other option is refused with status 2. A construct outside the subset exits 3 with the
front end's `refused:` line.

## Pipeline

```
prog.php  --php with php-ast, tools/phpfe/php_ast_dump.php-->  PHP's syntax tree, as text
          --tools/phpfe/php_tree.cpp, php_lower.cpp-->  Path B IR, (producer "php")
          --scripts/pathb-qbe-emit.rb --string-data (its native build, or CRuby)-->  QBE IL  --build/pathb-cg/pathb-cg-->  assembly
          --cc -c-->  an object a file (build/phpfe/cache)  --cc -no-pie (lld or gold when installed), with
          tools/phpfe/runtime/{phprt.c,driver.c}-->  prog
```

### Build cost

Each file is compiled on its own, `-j N` at a time (all cores by default), and its object is kept in a cache,
`build/phpfe/cache` (`PHPFE_CACHE=DIR` moves it, `PHPFE_CACHE=` turns it off; `--keep` does not use it). The key is a
hash of the file's path and contents and of the tools (php_lower, the emitter, mruby, QBE, php-build.sh, the lowering
flags, and php's and php-ast's versions), so a build compiles only the files that changed, and a change to a tool
compiles everything again. A module's symbols are prefixed by a hash of its path (`php_lower --id h...`), the same in
every build, so a cached object links as it is. Nothing removes old objects: `rm -rf build/phpfe/cache` does.

What a file costs (a sample of a Laravel application's): php_lower about 30 ms (most of it php starting and parsing),
the emitter about 90 ms (about 1.2 microseconds a byte of code IR, a fifth of that for string data), QBE 20 ms, the
assembler 8 ms. The emitter runs on mruby itself (through `scripts/mrb.rb` it started CRuby first, 65 ms a file), and
string data goes through it as text: php_lower writes printable bytes as themselves, and `--string-data` makes them
`b "..."` items, the assembler's `.ascii` (a `.byte` line a byte before: two thirds of the assembly). The program is
linked as a position-dependent executable (QBE's code is not position-independent; GNU ld spent 20 seconds on the
text relocations of a PIE over 10000 objects) and by lld (half a second) or gold when the system has one.

For the Laravel application below, on 4 cores: 12.5 minutes before these changes, 6.6 minutes from an empty cache, and
5.3 since `--composer` leaves out hidden directories (10500 files to 8700); 4.4 seconds when nothing changed and 4.7 seconds after an edit of one file. What remains of a cold build is the
emitter's work, in proportion to the IR's size: a native emitter, or less IR per PHP construct, is what would cut it.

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

Each PHP file is one IR module (`php_lower --id ID file.php`). Every PHP function, method and closure body is an IR
function with one signature, `(PV *ret, PV *args, int nargs, PObj *self, PClass *called)`: `pID_fn_N_NAME` for a
function, `pID_m_CLASS_NAME` for a method (`self` is `$this`, `called` the class `static::` names), `pID_cl_N` for a
closure (`self` is the Closure object, which holds the bound variables, `$this` and the scope); these are local to the
module. The file's top-level code is `php_file_ID`, the one exported name, run when the file is included (or by
`runtime/driver.c` for the entry file).

- **Values.** A `PV` is 16 bytes, the IR's `(abi-type "PV" 16 8 (memory))`: the tag at offset 0 (Zend's `IS_UNDEF`
  ... `IS_OBJECT` numbers, and `IS_REFERENCE` for a value shared by `&`), the payload at offset 8 (an integer, the bits
  of a double, or the address of a string, array, object or reference box).
- **Frames.** A function's variables and temporaries are one stack slot, `frame`, an array of PV: the variables first
  (`$this`, the parameters, a closure's bound variables, then every `$name` of the body in order of appearance), then
  the temporaries of the statement being lowered (reused from one statement to the next). `phprt_frame_init` marks them
  undefined; `phprt_frame_release` lets go of the references a frame holds before it returns.
- **Declarations.** A file's code starts by declaring its top-level functions and the top-level classes whose
  parent, interfaces and traits are the runtime's or other such classes of the file (PHP's early binding), parents
  first: `phprt_class_begin`, the traits and interfaces, constants, properties (promoted constructor parameters
  included) and methods, `phprt_class_end` (which copies the traits' members, with `insteadof` and `as`, links the
  inherited members and checks abstract methods, final and visibility rules), then the constant expressions: at once
  when they are all literals, else in an initializer of the class (`phprt_class_init`) that runs on its first use (a
  constant, a static property, `new`, Reflection), parents and interfaces first, as php evaluates them lazily (a
  constant may name a class declared later; an enum's case values are set at once). The other
  functions and classes (in blocks, in functions, or extending a class of another file) are declared when their
  statement runs, as in PHP. A trait's methods are compiled once; their code finds the class it runs as with
  `phprt_method_scope`.
- **Control flow** is IR: `if`, the loops, `switch`, `match` (strict `===` arms, UnhandledMatchError), `break N` and
  `continue N`, `&&`, `||`, `?:`, `??`, `?->` (a null ends the chain) are labels and gotos. Calls between user functions
  are direct calls; the arguments are consecutive values of the caller's frame. Method calls, static calls, `new`, calls
  of a callable value and `...` unpacking resolve the target at run time (`phprt_resolve_*`, into three frame values)
  and call through it; whether an argument goes by reference is the target's, read at run time for those.
- **Exceptions.** `try` pushes a handler (`phprt_try_push`) and calls `_setjmp` on it; `throw` and every runtime
  error longjmp to the innermost handler, whose code dispatches on the catch clauses (`phprt_exc_is`). `return`,
  `break` and `continue` out of a `try` pop its handler and run its `finally` block on the way.
- **goto** jumps to a label of the same function; a label inside try or catch blocks is reached only from inside them
  (php refuses the rest), and a jump out of try blocks pops their handlers and runs their finally blocks, as `break`.
- **Reflection.** For each function, method, closure and class the front end writes an array in serialize()'s format
  (`reflect_fn`, `reflect_class`: parameters with their types, by-reference and variadic flags and default values,
  the return type, doc comment, attributes, file and lines), which the runtime keeps (`phprt_fn_reflect`,
  `phprt_method_reflect`, `phprt_class_reflect`). The Reflection classes are PHP code (`runtime/reflection.php`) over
  three builtins of the runtime's own (`__phprt_class_info`, `__phprt_fn_info`, `__phprt_new_without_ctor`). A default
  value is the literal, or the constant it names (looked up when asked); another expression's value is not available.
- **SPL.** The SPL classes are PHP code (`runtime/spl.php`): `scripts/php-build.sh` compiles it (and
  `runtime/reflection.php` and `runtime/date.php`) once as the module `php_file_spl`, links it into every program, and the driver runs it
  (`phprt_run_prelude`) before the entry.
- **References.** `=&`, by-reference parameters, `foreach (... as &$v)`, `[&$x]`, `use (&$x)`, `global` and `static`
  make the two places share one reference box (`phprt_assign_ref`); reads see through it, writes go to it.
  A function declared `function &f()` returns a reference when its caller binds the call with `=&` (or passes it
  by reference): the caller sets `phprt_keep_ref` just before the call, and `return $place` then hands back the box.
- **Operations** on values are runtime calls (`phprt_binop`, `phprt_unop`, `phprt_incdec`, `phprt_dim_r`,
  `phprt_prop_r`, ...). `phprt_line` follows the statement being run, for the file and line errors and new exceptions
  name.
- **Inline paths.** The common scalar cases of some of those calls are spelled in IR, in front of the call, which
  stays for every other case, so the results (overflow to float, `% 0`, NAN, references, strings) are still the
  runtime's: `+ - *` and the comparisons of two integers (`*` only for factors in [-2^31, 2^31), `+ -` with the
  overflow test of the result), and an ordering of two integers as the condition of `if`, `while`, `for` and `?:`
  branches on the comparison itself. In loops, and in every function declared with an `int` or `float` parameter or
  return type, also `/`, `%`, `& | ^`, `== != === !==`, float and mixed int/float arithmetic and comparisons, `++`/`--`
  of an integer below its limit, truthiness of booleans and integers, copies and assignments of scalars, setting an
  integer, and a parameter or return value checked against `int`, `float`, `string` or `array` that already has that
  type. The inline code costs size, so code run once (most of a framework) keeps the calls; the IR of a Laravel
  class grows by about 6%.
- **Evaluation order** follows the Zend compiler where it shows: a variable operand is read when the operator runs (in
  `$i + $i++` the left operand sees the increment, as in php), the offsets of an assignment target are evaluated
  before the value, and the element is fetched for writing after it.

## Whole programs

`scripts/php-build.sh` compiles the entry file and every other file it is given (or that is under a `--root`
directory) into one executable, a module each, and writes `files.c`: `phprt_files_init` registers each file's
`php_file_ID` under its real path, and `phprt_entry` names the entry. `include`, `require` and their `_once` forms
resolve the path as PHP does (relative to the working directory, then the including file's directory unless it starts
with `./` or `../`) and run the compiled file; a file that was not compiled in is php's "Failed to open stream"
warning (`include`) or error (`require`), except a file with no PHP code in it (no `<?`), whose text is printed as php
prints it. `--skip-refused` leaves out the files the front end refuses. A program that writes PHP files and includes
them (Blade's compiled views) needs them written before the build and compiled in: for Laravel,
`php tools/phpfe/laravel_views.php DIR`, then the files of `storage/framework/views` given to the build (`--composer`
takes them as the project's).

- **Variables.** The top-level code binds its variables by name to the current symbol table (`phprt_global_var`), the
  globals or, for a file included in a function, that function's table: a function that includes files, or uses `$$`,
  `extract`, `compact` or `get_defined_vars`, builds one of its variables (`phprt_symtab_add`). `$GLOBALS['x']` reads
  and writes the global `x`; the superglobals (`$_SERVER`, `$_ENV`, `$argv`, `$argc`, ...) are bound in every scope.
- **Names.** Calls of a function declared at the top of the same file are direct; the others go by name at run time
  (`phprt_resolve_fn`, with PHP's fallback from `ns\f` to the global `f`). A class name goes through a per-module
  cache (`phprt_class_cached`), which runs the `spl_autoload_register` loaders the first time a class is missing.
- **Namespaces.** `namespace` (both forms), `use` (classes, `function`, `const`, group use) and `namespace\` resolve
  names in the front end, as PHP's compiler does; `__NAMESPACE__`, `::class` and `__FUNCTION__` give qualified names.

Two real programs are the yardstick, built with `--skip-refused --defer-missing --root` over their whole tree: a
Laravel 13 application (about 11000 files; vendor included) whose artisan commands print what php prints (`--version`,
`list`, `about`, `env`, `route:list`, `config:show`, `event:list`, `schedule:list`, `migrate:status`, `help`;
`inspire` and `optimize:clear` differ only in their random quote and timings), and WordPress 6.9. With mysqli on
MariaDB 11.4 and MySQL 8.4, installed sites under `prog --serve` serve the block-theme homepage, a post,
search, RSS, and the posts REST endpoint. After login, the dashboard, posts list, new-post editor,
general settings, and site health load on both databases. With the SQLite Database Integration plugin
(its `db.php` drop-in in `wp-content`), WordPress under `prog --serve` answers as `php -S` does (with
`PHP_CLI_SERVER_WORKERS`): the installer, the front pages (home, post, page, category, search, feed, 404), the log
in and the admin screens (dashboard, posts, the block editor's preloaded REST responses, pages, media, comments,
themes, plugins, users, profile, settings, tools, site health), wp-cron spawned over `fsockopen` and the site health
loopback requests. Remaining differences include TLS stream wrappers, opcache and random values
(generated passwords and email obfuscation). Laravel's `public/index.php` under
`prog --serve` (APP_KEY set, `APP_DEBUG=false`, SQLite) answers as `php -S` does: the welcome page byte for byte
(cookie values aside), `/up`, 404 and 405 pages, the 419 of a POST without a CSRF token, and a route keeping a counter
in the database session over encrypted cookies that either server reads. Each failure on the way pointed at a missing
piece: the language features (goto, lazy class constants, `instanceof $name`, string offsets), the preludes (SPL,
Reflection, DateTime, DOM, Random), processes (proc_open), and builtins whose optional parameters were missing.

A fresh Laravel 13.45.0 application also matches native PHP for `artisan --version`, `route:list --json`,
and `migrate:status` with SQLite. Its welcome page, missing route, and a route using Laravel's Fileinfo-backed
MIME detection have matching HTTP status codes and bodies. The `/up` HTML differs in the rendered timing.
The build includes the Composer dependencies and precompiled Blade views. The only skipped source file in this
fixture is Symfony's UUID polyfill bootstrap for PHP 8.5.

## Composer projects

`scripts/php-build.sh --composer DIR` (or `./nfcxx DIR/composer.json`) builds a Composer project that `composer install`
has installed: the program runs `vendor/autoload.php` as php does, so Composer's generated autoloader (`ClassLoader`
with its PSR-4, PSR-0 and classmap lookups, the authoritative classmap, `autoload_files`, `platform_check.php`
and `InstalledVersions`) loads the compiled-in files by their paths. `tools/phpfe/composer_files.php` chooses the files
from `composer.json` and `vendor/composer/installed.json`:

- **Required** (a refusal fails the build): every `*.php` of the project outside its vendor directory (`config.vendor-dir`;
  `.git` and `node_modules` are passed over, and so is a package's directory inside the project, such as a path
  repository's), `vendor/autoload.php`, `vendor/composer/*.php`, and the files of every
  installed package's autoload paths (`psr-4`, `psr-0`, `classmap`, `files`) less its `exclude-from-classmap`. A file
  of a package's `psr-4`, `psr-0` or `classmap` paths that php cannot parse is skipped instead: it is in a newer PHP's
  syntax, which the package includes only behind a `PHP_VERSION_ID` test (symfony/polyfill-uuid's `bootstrap85.php`).
- **Optional** (left out, named on stderr, when the front end refuses them): the packages' other `*.php` files, which
  their code includes by path (translation tables, Carbon's `lazy/`, resources), except those under a directory of
  tests, fixtures, docs, examples or benchmarks, which are not compiled at all.

No file under a hidden directory is compiled: `.git`, and the development tools packages keep with their own
dependencies (phpunit's `tools/.php-scoper/vendor`, the sebastian/* packages' `tools/.phpstan/vendor`: about 4000 files
in a Laravel 13 application, which no code includes).

The entry is the file named on the command line, else the first `bin` of `composer.json` (a script without the `.php`
extension is fine). `--composer` implies `--defer-missing`, since packages call the functions of extensions they test
for with `function_exists`; it combines with `--root`, `--skip-refused` and `--php-strict-types` (a package's files
under `vendor/` give their declarations and are not checked). A project that is not installed (no
`vendor/autoload.php`) is refused with status 1. `__DIR__` and `__FILE__` keep the build's paths, so the program runs
against the project where it was built (data files, `installed.php`), or, with `PHPFE_ROOT=DIR`, against the project
moved to DIR: the program still sees the build's paths (`__DIR__`, Composer's class maps, `realpath`, `getcwd`,
`glob` give them), and the runtime's file system calls take them with the build's root, the directory the compiled
files have in common, replaced by DIR. A program whose entry is gone from its build path, run without `PHPFE_ROOT`,
says so on stderr with that root. Files are compiled in by their real paths, and an
`include` of a path through a symbolic link (a path repository with `symlink`, Composer's default, links the package
into the vendor directory) finds the file by its real path, as php's `__FILE__` names it. Composer 1's
`installed.json` (a list, without `install-path`) is read too, and `--apcu-autoloader` changes nothing without apcu.

`tests/phpfe/run.sh` installs `tests/phpfe/composer/app` with `composer` (its packages are path repositories, with
Packagist off) and compares its bin with php's, built by `--composer` and, after `composer dump-autoload
--classmap-authoritative`, by the driver; then once more with the packages linked from inside the project, vendor-dir
`lib/deps` and `--apcu-autoloader`. A Symfony Console 7 application with Monolog 3, ramsey/uuid 4 and Carbon 3
(about 3200 files in vendor/, half of them tests that `--composer` leaves out) prints what php prints for its commands.

A fresh Laravel 13.45 application (`composer create-project laravel/laravel`, SQLite, about 17800 files in vendor/ of
which `--composer` compiles 8700, in about 5.3 minutes on 4 cores, then seconds from the cache; "Build cost") builds with no option but the entry:
`scripts/php-build.sh artisan --composer DIR -o prog` skips only symfony/polyfill-uuid's `bootstrap85.php` (PHP 8.5
syntax), and the program prints what `php artisan` prints for `--version`, `list`, `about`, `env`, `route:list`
(`--json` too), `config:show app`, `migrate:status`, `event:list`, `schedule:list`, `help migrate`, `db:show`,
`model:show User` and an unknown command (`inspire` differs in its random quote). Built from `public/index.php`, it
answers under `prog --serve` as `php -S` does (`APP_DEBUG=false`): the welcome page byte for byte, `/up` but for its
"rendered in" time, the 404 page, and 405 for a method a route does not take. The Blade views must be compiled before
the build (see "Whole programs"): `php tools/phpfe/laravel_views.php DIR` runs `artisan view:cache`, which compiles
the views of the view paths and of the registered namespaces, then the views code names by a path of its own
(`__DIR__.'/../resources/health-up.blade.php'`, the page of `/up`), each under the path as the code spells it, since
Laravel names a compiled view by a hash of that string. `view:cache` alone leaves `/up` a 500, its view not compiled
in. `tests/phpfe/laravel.sh DIR` compiles the views that way, builds an installed application's `artisan` and
compares those commands' stdout and status with php's, then builds `public/index.php` and compares `/`, `/up` and a
404 under `--serve` with `php -S`; CI's `laravel` job (`.github/workflows/phpfe.yml`) runs it on a fresh
application with the framework at 13.45, keeping `build/phpfe/cache` between runs.

## Runtime (tools/phpfe/runtime)

`phprt.c` holds the values, operators, arrays and builtins; `phprt_obj.c` the references, classes, objects, closures
and exceptions; `phprt_int.h` what the two share.

The builtins (`php_builtins.inc` gives each an id) are spread over dispatchers, one per `phprt_builtins_*.inc` group,
each a switch over its own ids that returns 0 for the others. `phprt_builtin` tries them in a fixed order
(`builtin_chain`), then its own switch, and remembers per id which one ran it: a call is one switch after the first
(a call of `strlen()` went through ten switches before; a loop of `strlen`/`count`/`abs`/`ord` calls runs 4.8x faster).
A dispatcher must not decline an id it has.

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
- Strings are immutable headers (length, address of the bytes). `.=` extends a growable buffer in place, with a new
  header, when the string it appends to ends that buffer and was never copied to another value (`pv_copy` marks a
  copied string shared); an older header keeps its length, so a loop of `.=` is linear and every copy keeps its value.
- Objects: properties by visibility (a subclass's private property of the same name as an ancestor's is a second
  one), typed and readonly properties, dynamic properties (deprecated except on stdClass), magic methods (`__get`,
  `__set`, `__isset`, `__unset`, `__call`, `__callStatic`, `__invoke`, `__toString`, `__clone`), `ArrayAccess`,
  `Countable`, `Iterator` and `IteratorAggregate` in `foreach`, enums (cases, `from`, `tryFrom`, `cases()`), Closure
  (`bind`, `bindTo`, `call`, `fromCallable`), and the Exception and Error classes with php's messages.
- Errors are exceptions: an uncaught one prints `PHP Fatal error:  Uncaught ...` with php's text, file and line on
  stderr and exits 255. Warnings go to stderr and the program goes on, as with the CLI's default settings.
- Builtins: the functions of `tools/phpfe/php_builtins.inc` (strings, math, arrays, sorting by value, key and callback,
  `array_map`/`array_filter`/`array_reduce`/`array_walk`, `call_user_func`, `printf`/`sprintf`, `var_dump`, `print_r`,
  the class and object functions, `define`/`constant`, `var_export`, files, paths, the environment and settings, ...).
  The test suite checks that php has each of them. `preg_*` run on PCRE2, the library php uses (the program links
  `-lpcre2-8`), with php's delimiters, modifiers, match arrays and empty-match stepping. PHP's predefined constants
  (`php_constants.inc`, generated from php by `gen_constants.php`) are folded by the front end and known to
  `constant()` and `defined()`.
- **PDO** (`runtime/spl.php` over `phprt_builtins_sqlite.inc` and `phprt_builtins_pdo_mysql.inc`): SQLite uses
  SQLite's native API, and MySQL and MariaDB use MariaDB Connector/C over TCP or Unix sockets. The PHP side
  keeps pdo_sqlite's rules: parameters are bound at `execute()`
  (an unknown one is SQLite's error 25 there), `execute(array)` binds every value as a string, integers and floats
  come back natively, `rowCount()` is the changes of a statement that writes, errors are `SQLSTATE[...]` with
  pdo_sqlite's mapping (19 is 23000, the rest HY000) under the three error modes. A connection's and a statement's
  state is kept by object id in a static array, so `var_dump` shows what php's does. PDO MySQL uses native
  prepared statements with named or positional parameters, buffered results, transactions, affected row counts,
  insert IDs, and server SQLSTATEs. Emulated prepares, unbuffered results, persistent connections, and multiple
  result sets are outside the PDO MySQL subset.
- **mysqli** (`runtime/mysqli.php` and `phprt_builtins_mysqli.inc`): MariaDB Connector/C handles TCP and
  Unix socket connections to MySQL or MariaDB. The PHP objects expose the buffered query and result functions used
  by WordPress's `wpdb`, including charset selection, escaping, connection and query errors, insert IDs, affected
  rows, bulk fetches, single-column reads, field metadata, row and field seeking, byte lengths, and buffered result
  iteration with `foreach`. Transaction controls
  include autocommit, begin, commit, rollback, and named savepoints. Prepared statements,
  persistent connections, and unbuffered results are outside the subset. Builds require the Connector/C development
  package (`libmariadb-dev` on Ubuntu).
  `tests/phpfe/mysqli.sh` compares with PHP's mysqli extension against a live database using
  `PHPFE_MYSQL_DATABASE`, `PHPFE_MYSQL_USER`, and `PHPFE_MYSQL_PASSWORD`. The optional host and port are
  `PHPFE_MYSQL_HOST` and `PHPFE_MYSQL_PORT` and default to `127.0.0.1:3306`. With the same settings,
  `tests/phpfe/wordpress-db.sh WORDPRESS_DIR` exercises a WordPress source tree's `wpdb` against the test database.
  The fixture checks writes, placeholder substitution, reads, and field metadata using a temporary table.
- **GD** (`runtime/gd.php`): `GdImage` supports truecolor images, alpha controls, rectangle fills, pixel reads,
  rotation, flips, and resampling with signed source dimensions for WordPress's image editor. It decodes and
  encodes local GIF, JPEG, PNG, and WebP through libgd. Image size probes expose dimensions and
  basic format metadata for those formats. The GD subset uses `libgd-dev` and `libwebp-dev` on Ubuntu.
- **Fileinfo** (`runtime/fileinfo.php`): the `finfo` class, procedural `finfo_*` functions, and
  `mime_content_type()` detect local files and binary-safe buffers through libmagic. Laravel's
  `Illuminate\Filesystem\Filesystem::mimeType()` uses this path through Symfony Mime. Detection follows
  the host's magic database, so it can vary from PHP's bundled data. Builds require `libmagic-dev` on Ubuntu.
- **openssl and xxh** (`phprt_builtins_openssl.inc`, libcrypto): `openssl_encrypt`/`openssl_decrypt` with the AEAD
  modes, php's IV and key padding and warnings, the cipher lengths, `openssl_digest`, `openssl_random_pseudo_bytes`,
  `openssl_error_string`; `hash()` knows `xxh32`, `xxh64`, `xxh3` and `xxh128` (libxxhash, header only).
- **Passwords** (`phprt_builtins_password.inc`): `password_hash`, `password_verify`, `password_get_info`,
  `password_needs_rehash`, `password_algos` and `crypt`, bcrypt and the other crypt(3) schemes through libxcrypt's
  `crypt_rn`, argon2i and argon2id through libargon2, with php's defaults, option checks and messages.
- **Source highlighting** (`phprt_highlight.inc`): `highlight_file`, `show_source`, `highlight_string` and
  `php_strip_whitespace` run a PHP lexer that splits source as php's scanner does where those functions can tell
  (inline HTML, open and close tags, comments, strings and their interpolations, heredocs and nowdocs, casts, names and
  keywords, `yield from`, `enum`, the name after `->`), and print as `zend_highlight` and `zend_strip` do: the
  `highlight.*` ini colours, `<pre><code>` with a span for each change of colour, tabs as four spaces, a file's `#!`
  line skipped. Their output is php's for each of 12,945 files (the WordPress and Laravel corpus, and this repository's PHP).
- **HTTP** (`prog --serve HOST:PORT [-t DOCROOT]`, `runtime/driver.c` and `phprt_http.inc`): the program answers as
  `php -S HOST:PORT -t DOCROOT` does (DOCROOT defaults to the entry file's directory). A libuv loop accepts the
  connections and reads each request with http_parser (nodejs/http-parser). A request for a script is answered by a
  worker: a process forked after the preludes and the compiled files are registered and before the request came, so
  every request starts from the same state and nothing is freed. The loop passes it the connection's socket and the
  parsed request over a socket pair (`SCM_RIGHTS`); the worker runs the script, writes the response, says whether the
  connection stays open and exits. Each waiting worker has forked a spare that becomes a worker (and forks its own
  spare) when this one takes a request, so neither the loop nor a request waits on a fork; `PHP_CLI_SERVER_WORKERS`
  (4 when unset) workers wait, twice that at most after a burst, and the loop forks one itself only when none waits.
  Files and 404s the loop answers itself. Connections are kept (HTTP/1.1 keep-alive with a `Content-Length`,
  pipelined requests answered in order, an idle one closed after 15 s) unless the client sends `Connection: close`,
  HTTP/1.0 without keep-alive, or the response cannot say its length (a fatal error's `HTTP/1.0 500`, a script's own
  `Transfer-Encoding`, `Connection: close` or wrong `Content-Length`): then the response is php -S's, which closes
  every connection. The path is found as php -S finds it (the file, a directory's `index.php` or
  `index.html`, else the nearest `index.php` above with the rest as `PATH_INFO`; a missing name with a dot is a 404);
  a `.php` file runs (it must be one of the compiled files), any other is sent as it is. The script's output goes to
  a memory stream, and when the process ends (the script's end, `exit`, or a fatal error, which answers
  `HTTP/1.0 500` when nothing was printed) the response is written: php -S's status line and headers, then the ones
  `header()`, `setcookie()`, `setrawcookie()` and `http_response_code()` left (php's replace rules, the
  `Location` 302, default_charset on a text type), then the body. `$_SERVER`, `$_GET`, `$_POST` (urlencoded and
  multipart), `$_COOKIE`, `$_FILES` (uploads in temporary files), `$_REQUEST`, `php://input`, `php_sapi_name()` and
  `PHP_SAPI` are php -S's (`PHP_SAPI` is not folded for that reason). Each request is logged to stderr.
- **Sessions** (`phprt_session.inc`): ext/session with its default `files` handler and `php` serializer.
  `session_start()` reads `SAVE_PATH/sess_ID` (`session.save_path`, "" the system's temporary directory) into
  `$_SESSION` and holds an exclusive `flock` on the file until the session is written (`session_write_close()`,
  `session_regenerate_id()`, or the program's end after the destructors), so the processes of `--serve` share
  sessions as php's do. The id is the cookie's (`session.name`) or a new one of 32 hex digits, sent under `--serve`
  as php sends it, with the `nocache` cache limiter's headers. The other `session_*` functions (id, name, abort,
  reset, unset, destroy, regenerate_id, create_id, encode, decode, cookie params, save path, cache limiter and
  expire) and the `session.*` ini values are php's; `tests/phpfe/run/session.php` and the session requests of
  `serve_check.sh` compare them with php and php -S. Not done: `session_set_save_handler`, garbage collection of old
  files, `session.use_strict_mode`, ids in URLs.

## The subset

Every syntax of PHP 8.3 is parsed (by PHP); the lowering takes the following and refuses the rest by name.

Taken: functions (called before or after their declaration) with defaults, by-reference and variadic parameters, and
any declared type (scalar, class, nullable, union, `self`, `static`, `callable`, `iterable`; coerced as weak mode does,
or strict with `declare(strict_types=1)`); closures and arrow functions (`use` by value and by reference, `static`,
bound `$this`), first-class callables (`f(...)`, `$o->m(...)`), callable strings and arrays, calls of a callable value,
argument unpacking; classes, abstract and final classes, interfaces, traits, enums (pure and backed, with methods,
constants and interfaces), constructor promotion, static properties and methods, class constants, `self`, `parent`,
`static`, `X::class`, `instanceof`, `clone`, `new` with a class name in a variable, `?->`; anonymous classes
(`new class(...) extends P implements I {...}`, declared the first time the `new` runs); generators (`yield`, keys,
`yield from` arrays, Traversables and generators, `send`, `throw`, `getReturn`; each generator runs its body on a stack
of its own, a ucontext, and sets its try handlers aside while suspended: `runtime/phprt_gen.inc`); destructors and
`register_shutdown_function` (see below); writes into what a call returns (`f()->p = 1`, `f()['k'] = 1`), and a value
passed to a by-reference parameter (`end(explode(...))`, through a temporary); `compact`, `extract` and
`get_defined_vars`; resources (`fopen` and the other stream functions, `opendir`, `STDIN`/`STDOUT`/`STDERR`); output
buffering (`ob_start` with or without a callback, and the rest of `ob_*`); namespaces and `use`;
`include`/`require` (`_once`); functions and classes declared anywhere; variable variables (`$$name`, `${expr}`),
`$GLOBALS`, the superglobals, `func_get_args`; the `@` operator; dynamic member names (`$o->$name`,
`$o->{expr}()`, `Cls::$m()`); named arguments (also through `...` and `call_user_func_array` with string keys, and
to `__call`; passed by value: `php_builtin_params.inc`, generated by `gen_builtin_params.php`, gives the builtins'
parameter names and defaults); `try`/`catch` (several and
union types)/`finally`, `throw` as a statement and an expression; `match`; references (`=&`, `&` parameters,
`foreach` by reference, `[&$x]`), `global`, `static` variables; `const` and `define`; integers, floats, strings with
every escape and interpolation, heredoc and nowdoc; arrays (literals with keys and `...` spreads, nested reads and
writes, `[]` appends, `unset`, destructuring, also in `foreach`); every arithmetic, string, bitwise, comparison and
logical operator, compound assignments, casts (`(object)` included), `isset`, `empty`, `print`, `exit`/`die`, the
magic constants; the alternative control syntax; inline HTML around `<?php ... ?>` and `<?= ... ?>`.

Refused (exit 3, `refused: WHAT (line N)`): `eval`, `goto`, string offsets as write targets, and the functions of PHP's own library the runtime does not have (`php_internal_functions.inc` lists PHP's;
a function that is neither PHP's nor the program's is found by name when it is called, and is php's "Call to
undefined function" error if it is missing then).

## Strict types

`--php-strict-types` (of `./nfcxx` and `scripts/php-build.sh`) checks the program's types before it is compiled:
`tools/phpfe/php_check.cpp` reads every file of the program (php_ast_dump.php `--check` prints their trees, their doc
comments and their `@phpstan-ignore` comments) and fails the build with status 4 where a value can only be of a type
PHP rejects there, each as `FILE:LINE: type error: MESSAGE` with PHP's own wording (`f(): Argument #1 ($a) must be of
type int, string given`). The program's semantics are PHP's: the check adds no rule PHP does not have, it reports
before the program runs what PHP would throw when it ran that code, or what the program's PHPDoc says cannot happen.

- What is checked: the arguments of calls of the program's functions and methods and of PHP's functions (and of the
  methods of PHP's classes, by reflection: `php_types.inc`, written by `gen_types.php`), too few arguments (and too
  many for PHP's functions), unknown named arguments, return values, assignments to typed properties, and assignments
  to a variable with an inline `/** @var T $x */`.
- PHP's rules decide: a native type accepts what PHP's coercions in the file's strict_types mode accept (int for
  float; in weak mode the scalar coercions, an object with `__toString()` for string, and null for PHP's own functions'
  scalars). A value whose type is not known (mixed) is never an error, and a union is an error only when none of its
  types is accepted.
- PHPDoc is trusted, in the syntax of PHPStan and Psalm (PHP has no standard of its own: PSR-5 and PSR-19 are drafts):
  `@param`, `@return`, `@var` and their `@phpstan-`/`@psalm-` forms, `list<T>`, `array<K, V>`, `T[]`, `array{...}`,
  `int<0, max>`, `positive-int`, `non-empty-string`, `class-string<T>`, `callable(int): string`, `$this`, `static`,
  literals, `@template` names (any type). A value must be of the PHPDoc's type with no coercion (PHP does not check it
  when the program runs), null aside, as PHPStan's levels below 8 do; a PHPDoc type that is not one of its native type's
  values is an error. A name that is no class of the program or PHP (a `@phpstan-type` alias, a constant) is not
  checked.
- Inference: a variable is any of what is assigned to it in its function (flow-insensitive, to a fixpoint), with
  parameters of their declared types; a variable that may change in ways the function does not show (references,
  `global`, `static`, `$$`, `extract`, `include`, a by-reference argument) is mixed. In the code a condition guards
  (`if`, `&&`, `?:`), `is_*()`, `instanceof` and null tests narrow a variable or `$this->prop` until it changes; code the
  declared types make impossible is not checked.
- The files under a `vendor/` directory give their declarations and are not checked themselves (`php_check --vendor`
  checks them too): PHPStan's practice, which analyses a project's own paths. `// @phpstan-ignore-line`,
  `// @phpstan-ignore-next-line` and `// @phpstan-ignore ID` silence an error as in PHPStan.

The Laravel and WordPress census corpora: no error in Laravel's application (its vendor/ gives the declarations); with
`--vendor` and in WordPress, the errors found are PHPDoc that the code contradicts (`@param string` given an int,
`@return array` returning a string).

### Unboxed variables

`--php-strict-types` also lowers with `php_lower --unbox` (`--unbox` of `scripts/php-build.sh` alone does that without
the check): a local variable of a function whose every value can only be null, a bool, an int or a float lives in
registers, its tag and its payload (a long, and a double for a float, so that float code stays in the FPU's registers),
which QBE keeps in machine registers, rather than in the function's frame. The values are PHP's, as is the code run on
them: the inline paths of the operators (section "Lowering") test the tags in the registers as they test them in
memory, and every other use of the variable (a runtime call) gets its frame value written from the registers before
the call and the registers read back after it, so the runtime sees what it always did, warnings for undefined variables
included.

- Which variables: the types come from the code's native types only, not from PHPDoc (a wrong PHPDoc must not change
  what a program does): parameter types (with their defaults), literals, `true`/`false`/`null` and PHP's numeric
  constants, the operators (arithmetic is int or float of such values; comparisons, `!`, `isset`, `empty` and
  `instanceof` are bools; `<=>` an int), the `(int)`, `(float)` and `(bool)` casts, `?:` and `??`, the return types of
  PHP's functions (`php_types.inc`) and of the file's functions. A variable is a union of what is written to it, to a
  fixpoint over the function.
- Whose address must stay in the frame: a variable bound by reference (`&`, a by-reference argument or one of a
  function not known when compiling, `foreach` targets, `list()`), `global`, `static`, a closure's `use` or an arrow
  function's, `isset`/`empty`/`unset`, an offset or property written (`$x[] =`), and every variable of a function with
  `try`, `yield`, `$$name`, `extract`/`compact`/`get_defined_vars`, `include` or `eval`, and of the top-level code.
- The same registers hold two more kinds of value in such functions: an integer or float literal operand of an
  operator (constants, so `$i < 10` compares with an immediate), and the result of an operator whose operands are such
  values, of a comparison, of `?:` of such values, and of `intdiv()` of two integers (inline: a division by 0 or -1
  calls PHP's function).

On `cvtsi2sd`: it writes only the low half of its register and so waits for the register's last writer; QBE's choice
of register can make that a loop's critical path (the int-to-float conversion of `1.0 / $k` waiting for the previous
division). `scripts/php-build.sh` zeroes the register before it (`xorps`), as C compilers do.

Measured (the least of 5 runs; `tests/phpfe/run` has none of these): `$s += $i * 2` over 3e7 iterations 0.121 s
without, 0.109 s with (php 0.214 s); `$h += 1.0 / $k` over 3e7 0.106 s and 0.092 s (php 0.264 s); the Collatz lengths
of 1..3e5 (`intdiv`, `%`, `?:`) 2.16 s and 0.52 s (php 0.63 s). `tests/phpfe/run.sh` runs `run/*.php` with `--unbox`
too.

## Outbound HTTP

The cURL easy-handle subset uses libcurl for HTTP and HTTPS. It supports buffered responses, response header and body callbacks, transfer progress callbacks with cancellation, redirects, request headers, binary string POST bodies, TLS certificate verification, and transfer information including endpoint addresses, byte counts, and microsecond timings. Easy handles can be reset for reuse. `curl_version()` reports the linked libcurl version and the runtime's HTTP and HTTPS protocols. A handle can restrict initial requests and redirects to either protocol using the string or bitmask options. The loopback differential test is `tests/phpfe/curl.sh`.

## Known differences

- Objects are never freed, so php's reuse of a freed object's id (`#3` in `var_dump`) is not reproduced: a program
  that drops objects and dumps later ones shows higher ids. `spl_object_id` differs in the same way.
- Objects are never freed, so `__destruct` runs only when the program ends: after the shutdown functions, for the
  global variables (the last one first), then for every other object in creation order, as php's shutdown does. php
  also runs a destructor as soon as the last reference to its object goes (`unset($o)`, `$o = null`); here it waits
  for the end.
- Outside `--serve` a program is a CLI one: `header()` and `setcookie()` send nothing (after output they warn as php's
  CLI does), and `headers_list()` is empty. Under `--serve`, errors go to stderr as with `display_errors=0`, not
  into the page as php -S's default shows them.
- `unset($$name)` empties the variable's slot, which a reference to it (`$b = &$a; unset($$n)` for `a`) shares, where
  php only unbinds the name. A class constant naming one written after it is evaluated by running the class's
  initializers again (up to 8 passes), not on its first use.
- `strtotime` reads absolute dates (`YYYY-MM-DD`, with a time and a zone or `Z`, `@ts`), `now`, `today`,
  `tomorrow`, `yesterday`, `midnight` and relative parts (`+1 day`, `2 weeks ago`, `next month`); other forms give
  false. Time zones other than UTC come from the system's tz database (`date_default_timezone_set`).
- `Random\Randomizer` with a seeded engine (`Mt19937`, `PcgOneseq128XslRr64`, `Xoshiro256StarStar`) gives other
  numbers than php's for the same seed.
- Fibers can suspend, resume, and receive exceptions on their own stacks. A suspended Fiber retains its stack
  until its callback finishes or the process ends. Dropping a suspended Fiber does not run its pending `finally` blocks.
- `hash_init` gives a resource, not a `HashContext` object. `iconv` and `mb_convert_encoding` know UTF-8, ISO-8859-1,
  Windows-1252 (as ISO-8859-1) and ASCII.
- The `mb_*` functions take UTF-8 (`mb_strlen` and `mb_substr` also a single-byte encoding: `8bit`, `ASCII`, `ISO-8859-1`); their case mapping covers Latin-1, Latin Extended-A, Greek and Cyrillic.
- `assert()` that fails throws `AssertionError` without php's text of the asserted expression.
- An anonymous class's name lacks the NUL byte php puts after `@anonymous` (`class@anonymous/path/file.php:3$0`).
- A generator that is never finished keeps its stack (8 MiB reserved, committed as used) until the program ends.
- Only the first line of an uncaught error is php's: the `Stack trace:` lines name `{main}` only.
- `var_dump` of a first-class callable of a builtin (`strlen(...)`) omits the parameter list php shows.
- Writing through an element of an `ArrayAccess` object (`$o['a']['b'] = 1`, `$o['a'] .= 'x'`) changes a copy, as php
  does with its "Indirect modification" notice, but the notice is not printed.
- `round` follows PHP 8.3's `_php_math_round` pre-rounding.
- Reading an undefined variable gives null without php's warning. The other warnings (undefined key, array to string
  conversion, non-numeric value) are printed with php's text but without the file and line; the suite does not compare
  stderr for programs that run to the end.
