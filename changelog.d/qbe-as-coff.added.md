- `tools/qbe-as` writes Windows x64 COFF objects (`--format=coff`, with `.seh_*` unwind data), and `pathb-cc.rb --target=mingw64` uses it before
  MinGW's `as`. It also takes the rest of the common AVX instructions (`vpinsr*`, `vpextr*`, scalar conversions, `vhadd*`, `vmaskmov*`, ...).
