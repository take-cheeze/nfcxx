- edg-tidy honours more of clang-tidy's `CheckOptions`: trailing-return `TransformFunctions` and
  `TransformLambdas`, `IgnoreTypeAliases`, `PedanticMode`, `AllowImplicitlyDeletedCopyOrMove`,
  `MaxConfiguredAlignment`, `QualifiersMix`, `StringNames`, `HandleClasses`, `RetryMacros`,
  `AllowMemberFunctionsInClass`, `AllowVariableDeclarations`, `IgnoreSingleElementAggregates`,
  `CountMemberInitAsStmt`, `MathHeader`, `UseUpperCaseLiteralSuffix` and const-correctness's
  `Transform*` switches.
- edg-tidy runs the header passes and the preprocessor and toolchain queries beside the rest of the run.
- edg-tidy: `cert-oop57-cpp` is an alias of `bugprone-raw-memory-call-on-non-trivial-type`,
  `bugprone-use-after-move` follows every name of a declaration, and `--fix` leaves a `typedef`
  inside a macro argument alone.
