- mrbbc refuses a program that defines a core class's method again in the class's reopened body (CORE_REDEF,
  `docs/notes/mrbbc-pathb.md`). `--allow-core-redef` (`BC2CPP_MRBBC_ALLOW_CORE_REDEF=1`) lowers it as before, and module
  mode never refuses. A program that loads Zeitwerk or Active Support needs the switch.
- mrbbc: `class Own::Name < ::Base` has the lexical scope `Own::Name`, not `Name`: the superclass written from the top hid
  the base of the class's own name.
