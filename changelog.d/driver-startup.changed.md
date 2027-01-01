- `nfcxx` and `nfcc` start their own Ruby without RubyGems (the drivers use the standard library only), and `nfcc` runs
  its compile stage as the compiled helper when one is built: an empty C file compiles in 53 ms where it took 99, a C++
  hello world in 82 ms where it took 132.
