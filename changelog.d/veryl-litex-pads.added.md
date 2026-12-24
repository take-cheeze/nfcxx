- LiteX on the Tang Nano 20K: `PADS=1 tests/veryl/litex/run.sh` puts the SDRAM's registers into the pads. 12 of 12 placements
  pass the memory test, 9 of 12 without. It needs a `gowin_pack` later than Apycula 0.36; `docs/notes/veryl-fpga.md`.
