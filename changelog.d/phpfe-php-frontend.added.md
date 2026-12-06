- A PHP front end: `./nfcxx prog.php -o prog` (or `scripts/php-build.sh prog.php -o prog`) compiles a PHP 8.3 subset to a native executable through
  the Path B IR and QBE (`tools/phpfe`: a lexer and parser of PHP source, a lowering to the IR as `(producer "php")`,
  and a C runtime of PHP's values with copy-on-write arrays, PHP 8 comparison rules and php's float output).
  Functions with defaults and scalar types, strings with interpolation and heredocs, arrays and destructuring, every
  operator, the loops and `switch`, and 58 builtins (`printf`, `var_dump`, `print_r`, `sort`, ...) are taken; classes,
  closures, references and exceptions are refused by name. `tests/phpfe/run.sh` compares the programs with the php
  CLI (output, exit status, the first line of runtime errors); `docs/notes/php-pathb.md`.
