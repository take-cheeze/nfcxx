edg-tidy: `--fix` writes clang-tidy 23's fix-its for some seventy more checks, ones this repository's sources seldom
trigger: `android-cloexec-*`, many `bugprone-*` and `llvm-*`, `modernize-use-designated-initializers`,
`modernize-type-traits`, `modernize-use-constraints`, `modernize-macro-to-enum` and many `readability-*` checks, again
leaving out those that would not compile. `use-override` drops the needless `virtual`, `use-emplace` and
`else-after-return` cover more shapes, and `container-contains` also reports `count(x) == 0`.
