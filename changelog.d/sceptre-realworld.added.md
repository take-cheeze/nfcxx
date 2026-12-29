- scept:re (joedzado/sceptre, C++23 compile-time regular expressions in one header) builds and passes its own tests on
  the gcc backend and on Path B (`tests/realworld/run_sceptre.sh`, `docs/notes/realworld.md`). The front end no longer
  fails an assertion in `prelower_class_in_aggregate` when two templates share a class-type template argument
  (`tests/cases/class_nttp_shared_constant.cpp`).
