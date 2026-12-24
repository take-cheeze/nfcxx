- `-std=gnu++NN` was read as the strict `-std=c++NN`: `__STRICT_ANSI__` was defined, `1.0i` was refused, and `__int128` was no integer type for libstdc++. C sources
  given to `nfcxx` on Path B (`useconds_t` and `intptr_t` of `<unistd.h>` were missing), and nfcc's gnu dialects on Path B, are no longer strict either; both
  take C17 by default, as gcc does.
