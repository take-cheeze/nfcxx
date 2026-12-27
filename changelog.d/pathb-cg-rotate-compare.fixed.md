- pathb-cg: rotating a counted loop no longer drops the header's compare while the body uses it too. It read an undefined value there, which broke
  the SQLite bytecode tests on Path B once jump threading made such a loop.
