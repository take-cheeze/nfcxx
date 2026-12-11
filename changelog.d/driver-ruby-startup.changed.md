- `nfcxx` / `nfcc` driver: a compile starts about half as many Ruby processes and spends about 40% less CPU in Ruby. The
  `./nfcxx` and `./nfcc` shims load the driver into their own process instead of starting a second Ruby (`RUBY` naming
  another interpreter still runs it). On a plain command line the driver no longer runs `wrap.rb` for `--bundle-*` and the
  CUDA driver selection. The loop-flag pass (`nfcxx-loop.rb`) and the SYCL check run inside the driver, not as child
  processes. An unused loop-pass child that ran on every compile was removed. The Ruby children the driver starts load
  `scripts/nfcxx-iseq-cache.rb`, which keeps their compiled bytecode in `build/rb-iseq-cache`. Entries are keyed by the
  Ruby version and build and by the SHA-1 of each source file. A file that warns at compile time is not cached, and
  `NFCXX_ISEQ_CACHE=0` turns the cache off. Hello world with `NFCXX_BACKEND=pathb` dropped from 0.58 s to 0.36 s
  (16 to 8 Ruby processes), and with the default route from 0.53 s to 0.31 s. `nfcc hello.c` dropped from 0.41 s to 0.20 s
  of CPU. The output of every `tests/cases` program on both routes is byte-identical to before.
