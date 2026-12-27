- pathb-cg: loop rotation left a later use of the loop's test reading a value that was never computed. SQLite's interpreter, built by
  Path B, ignored a trigger's `RAISE(ABORT)` after jump threading made such a loop.
