- `NFCXX_LTO_CACHE=DIR` works for `-flto` too: the merged module's code is kept whole and by its parts. SQLite's link takes 2 s
  when nothing changed and 18 s after a change of one unit, against 31 s.
