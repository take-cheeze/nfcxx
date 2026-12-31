edg-tidy: `--fix` writes clang-tidy 23's fix-its for `macro-parentheses`, `string-integer-assignment`,
`use-structured-binding`, `use-std-print`, `avoid-bind` and `use-integer-sign-comparison`, leaving out those that would
not compile. `prefer-member-initializer` looks past a range-for and leaves a statement that makes a temporary, DeMorgan
is reported as deep as clang-tidy looks, and `static` is no longer put before a macro such as `AOT_INLINE` but is
before a function returning a type with a comma in its arguments.
