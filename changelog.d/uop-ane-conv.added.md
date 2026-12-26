- The Core ML and Neural Engine back ends find convolutions and max and average poolings in a UOp graph again and write one `conv` or
  `max_pool` for each, instead of a product per kernel position. On an M4 a 7 x 7 convolution of a 224 x 224 image takes 0.08 ms instead of
  4.6, patches of 16 x 16 0.21 ms instead of 2.75 (`docs/notes/uop-coreml.md`).
