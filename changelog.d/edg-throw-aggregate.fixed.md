- EDG (`3rd/edg`): a thrown aggregate with a member that needs a constructor call and members given constants
  (`throw U{str, true}`) no longer fails an assertion in `lower_dynamic_init`; the constants are assigned and omitted
  members zeroed in the thrown object (`tests/cases/throw_aggregate.cpp`, `tools/cmake/presets.cpp`).
