- The PHP front end parses with PHP's own parser: `tools/phpfe/php_ast_dump.php` prints the engine's syntax tree through
  the php-ast extension (AST version 90; `php8.3-ast` or `php-ast`), and `php_lower` lowers that tree. The hand-written
  lexer and parser are gone, so every PHP 8.3 syntax is read as php reads it (the alternative control syntax, `<?=`,
  `${...}` interpolation, `\`-qualified names) and a file php does not parse fails with php's own syntax error. The
  front end now needs php with php-ast at build time; `tests/phpfe/run.sh` skips without it.
