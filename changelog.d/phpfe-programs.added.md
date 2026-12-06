- The PHP front end compiles programs of many files: each file is a module, `include`/`require` (and `_once`) run the
  compiled files (`scripts/php-build.sh main.php --root DIR`), functions and classes are declared where PHP declares
  them, and missing classes are loaded by `spl_autoload_register` loaders. Also new: namespaces and `use` imports,
  trait `insteadof`/`as`, variable variables, `$GLOBALS` and the superglobals, `func_get_args`, the `@` operator, and
  file, path, environment and settings builtins (`file_get_contents`, `dirname`, `realpath`, `getenv`, `ini_set`, ...).
