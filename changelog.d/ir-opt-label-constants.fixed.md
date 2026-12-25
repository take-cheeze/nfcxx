- `pathb-ir-opt.rb --sroa` no longer keeps a local variable's constant value past a label, or into a `case` that the switch
  can enter directly. A `switch` whose arms fall through or leave by a `goto` could give a wrong result after inlining, in
  CUDA device code too.
