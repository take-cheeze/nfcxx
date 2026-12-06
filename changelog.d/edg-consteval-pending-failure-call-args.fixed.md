- EDG (`3rd/edg`): a consteval call that did not fold on its own as the argument of another call (such as
  `std::define_static_array(parameters_of(F))`) no longer leaves a failure that a later elided copy constructor
  reports (`tests/cases/reflection_pending_consteval_failure.cpp`).
