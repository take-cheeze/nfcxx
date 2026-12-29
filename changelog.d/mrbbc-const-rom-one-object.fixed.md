- mrbbc: a constant set to a frozen literal outside a literal run got its static object twice or more (`mrbbc_cobjN`),
  with only the last one pointed at by the constant's node. Each object is made once now; the lowered program loses the
  unused copies (26 objects in nfld's) and nothing else changes. `tests/mrbbc/lower/run.sh` checks that no static object
  is left unreferenced.
