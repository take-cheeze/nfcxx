- bc2cpp: `scripts/bc2cpp` runs the self-AOT image (`scripts/setup-bc2cpp-self.sh`) when it is built and fresh for the
  current sources and world, and the bytecode runner otherwise. `BC2CPP_RUNNER=bytecode` or `=self` forces a route; `self`
  exits with the reason when the image is missing or stale. The image's build now writes `build/bc2cpp-self/image.json`
  (its generation fingerprint and the digest of every input), which the check compares by stat, then by content. Report
  and trace variables, `BC2CPP_STRICT_KEYS=0`, the bytecode build's own settings and another `NFCXX_BACKEND` keep the
  bytecode runner. A checkout without an image behaves as before.
