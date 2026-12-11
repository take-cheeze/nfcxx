- gcc backend: the C that `scripts/gcc-cc.rb` compiles without the COMDAT `__weak__` attributes (so that gcc inlines
  those functions) is compiled `-fno-ipa-ra -fno-ipa-stack-alignment`. gcc had kept a caller's values in registers that
  its own unit's copy of a COMDAT function leaves alone, but the link may keep another unit's copy: nfcast-rb's
  `Builder::jump` lost `here.end()` across `std::find<int*>` in a program with nfcpoly's eight languages, and PHP evals
  returned nil (docs/notes/multi-tu.md).
