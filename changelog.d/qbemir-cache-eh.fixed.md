- qbemir's code cache wrote wrong exception tables into its image. On arm64 and riscv64 a cached function that throws could end in
  `std::terminate` (`lib/eval` with `NFCEVAL_JIT=qbemir` and a warm cache); on x86-64 a unit with exceptions could be left without an
  image, and its cached code loaded the slower way. Files written by older builds are not used.
- arm64: with the sljit tier, a unit with a local function that returns a class by a hidden pointer failed to link
  (`undefined symbol NAME.nfcxxhid`).
