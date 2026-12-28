C++ AMP on Vulkan: `log`, `log2`, `log10`, `log1p`, `expm1`, `sinh`, `tanh`, `asinh`, `atanh` and `erfinv` are now accurate
near 1 or 0, where they could be far off (lavapipe's `sinh(1e-30)` was -3e-8).
