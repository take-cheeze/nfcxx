- Path B: smaller code. The runtime checks of a function that fail the same way share one call of the trap helper (not with `-g`),
  and on x86-64 a sum into another register is one `lea`, a comparison with zero a `test` and a zero an `xor`. The largest unit of
  nfcast is 11% smaller.
- Path B: the compiled SSA stage runs on units of up to 16 MB of IR (it was 1 MB), and collects its garbage more often.
  It reads the IR with a byte loop and drops each function's forms after their last use: 20% faster and half the memory on a large unit.
