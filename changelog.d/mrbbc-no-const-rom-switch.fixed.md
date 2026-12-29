- mrbbc: `--no-const-rom` and `--no-def-rom` turn the static constants and method tables off in the lowered program.
  Until now only `--report-all` read them, so a program lowered with either still got the static nodes and objects.
  `tests/mrbbc/lower/const_rom_strings.rb` now has constants whose Strings are static (it had none), and
  `tests/mrbbc/lower/run.sh` counts them, with the switch and as a module too.
