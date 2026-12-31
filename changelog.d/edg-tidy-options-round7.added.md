- edg-tidy honours more clang-tidy 23 `CheckOptions`: `IncludeStyle` for the fixes that add an include; container
  access `FixMode`, `FixFunction`, `FixFunctionEmptyArgs` and `ExcludeClasses`; the raw-memory `Mem*Names`;
  `StrictMode` for suspicious enums; `IgnoreTemplateInstantiations` for `override`;
  `WarnWithinTemplateInstantiation`; the coroutine RAII allow lists; function-size `IgnoreMacros`;
  `portability-simd-intrinsics` `Suggest` and `Std`; two designated-initializer options; and `CheckHeaderFile`.
  `modernize-make-shared` now has fixes, and `modernize-min-max-use-initializer-list` adds `<algorithm>`.
