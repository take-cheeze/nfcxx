- Link-time optimization for bare-metal C-SKY on Path B (`nfcxx --target=csky -flto`, `-flto=thin`, slim objects): virtual calls
  with one known target, and symbols that a linker script names are kept. The C-SKY tests now run in CI on XuanTie's QEMU.
