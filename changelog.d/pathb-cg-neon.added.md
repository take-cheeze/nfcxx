- pathb-cg `-t arm64 -V` vectorizes loops with Advanced SIMD (Linux). It is part of every arm64 processor, so nothing
  is tested when the program runs, and `scripts/mrbbc-codegen`'s default flags give it. Loads and stores of each second
  element or under a mask and products of 64-bit lanes stay scalar, and so does straight code. `tools/qbe-as` assembles
  what it needs (`movi`, `ext`, `rev64`/`rev32`/`rev16`, the vector `mvn`, `bsl`, `sqxtn`, `fcvtl`, `fcvtn`).
