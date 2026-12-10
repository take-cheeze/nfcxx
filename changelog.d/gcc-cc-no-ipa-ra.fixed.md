- gcc back end: the C of a unit whose COMDAT functions lose their `__weak__` (so that gcc inlines them) is compiled with
  `-fno-ipa-ra -fno-ipa-stack-alignment`. The link keeps one copy of such a function, maybe another unit's compiled from other
  C. A C++17 unit's caller of `std::find` kept a value in `%rsi`, which a C++23 unit's copy overwrites: with Ruby, the nfcast
  engine (C++17 for PHP) and PHP in one nfcpoly host, every Ruby eval returned nil.
