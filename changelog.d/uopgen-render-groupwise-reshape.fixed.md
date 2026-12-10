- `scripts/uopgen/render.rb` maps a reshape's index group by group, as `render_c` does since the OpenCL group-wise reshapes
  (#2400); the Hexagon CI job's script-versus-library comparison (`tests/uop/test_hexagon.cpp`) passes again.
