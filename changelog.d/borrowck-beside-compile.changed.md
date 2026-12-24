- `-fborrowck` is faster: the check runs beside the compile, and the checker looks at each function once. On five first-party files a
  compile with the flag takes 1.9 to 2.6 times as long as without it (before: 2.6 to 3.1 times).
- `-fborrowck` works with the compile cache (`--cache`): a checked object has its own key.
