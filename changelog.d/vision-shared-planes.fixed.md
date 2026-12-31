- Native code of image models (`scripts/uopgen/vision/host.rb`): a filter before a rotation, perspective or shear (`negate,rotate`) was computed once for
  each of the four places that are read, so the fused chain was up to 1.7 times slower than its filters one after another. It is computed once.
