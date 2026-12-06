- mrbbc's `Array#uniq` (without a block) compared elements with `==`, and `intersect?` too, so `[1, 1.0].uniq` was `[1]`;
  they now compare by `hash` and `eql?`, as `|`, `&`, `-` and Hash keys do, and those honor a program class's `eql?` and
  `hash` (they used to compare its instances by identity). `eql?` and `hash` are lowered for every value, and
  `Array#union`, `difference` and `intersection` of any number of Arrays.
