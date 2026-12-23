- `tools/yarvbc` (CRuby 3.3 YARV bytecode to Path B IR) and its tests are removed, with bc2cpp's `--input=yarv` and the
  `.yarb` extension. Ruby programs go through mrbbc (`--input=ruby` or `rite`).
