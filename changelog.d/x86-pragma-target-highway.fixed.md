- Google Highway's headers (dn2cpp's default SIMD build): the member operators Highway declares under
  `#pragma GCC target` were refused ("target" attribute on special function is not supported), because EDG made every
  function under the pragma a function version. GCC never does; the functions now only get the pragma's target options.
  `tests/cases/x86_pragma_target_operators.cpp`.
