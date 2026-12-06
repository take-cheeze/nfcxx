- EDG (`3rd/edg`): a consteval call on a parameter as the argument of another consteval call inside a consteval
  function no longer leaves a pending failure that a later elided copy constructor reported as "did not produce a valid
  constant expression" (`tests/cases/reflection_expansion_and_lookup.cpp`).
