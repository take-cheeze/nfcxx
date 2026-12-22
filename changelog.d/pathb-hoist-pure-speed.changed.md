- Path B: the analysis of the `--hoist-pure` IR pass (on by default) is faster on long functions: its root sets are Hashes, not
  Arrays joined at every store and load, and its fixed point reads only the lets and the statements that move an address,
  in one sweep per round. The IR it writes is unchanged. A `-flto` link of five C++ units went from 84 s to 41 s.
