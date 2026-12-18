- mrbbc: `class_eval` of a String can be baked at build time. With the compiled units in the program, the world image taken
  when the entry method starts holds the methods the strings defined, so the program starts without running the boot's
  evals (`tests/bc2cpp/mrbbc_eval_bake.rb`; value layout 8; tried on a small program).
