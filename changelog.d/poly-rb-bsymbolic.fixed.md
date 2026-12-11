- nfcpoly Ruby: `build/poly-rb/libnfcrb.so` is linked `-Bsymbolic`, so a program that also embeds PHP (which links its own
  nfcast-rb into the program, with `-rdynamic`) no longer replaces the library's nfcast-rb with that build: Ruby hash reads came
  back nil in such a program.
