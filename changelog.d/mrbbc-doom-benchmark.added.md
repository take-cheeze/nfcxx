- `tests/bc2cpp/run_doom.sh` and `bc2cpp/tools/doom_probe/`: DOOM Ruby's headless render benchmark compiled by mrbbc and
  checked against CRuby by the pictures' checksum (the engine and Freedoom are fetched, not checked in). For it, a File's
  `seek`, `tell` and `pos=` reach the runtime in a program that defines no method of those names, and `Float#to_i` of a
  value an int64 holds takes a short way in `mrbbc_send0`.
