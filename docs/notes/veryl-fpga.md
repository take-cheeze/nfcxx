# Veryl on the Tang Nano 20K

Experimental. [Veryl](https://veryl-lang.org/) sources are built into a bitstream for the Sipeed Tang Nano 20K (Gowin
GW2AR-18) with open-source tools: `veryl` (to SystemVerilog), Yosys `synth_gowin`, `nextpnr-himbaechel`, then Apycula's
`gowin_pack`. nfcxx itself takes no part yet.

## Build

Needs `ruby`, `cargo`, `python3` with `venv` (on Debian or Ubuntu: `python3-venv`), and network access to crates.io and
PyPI.

```
scripts/setup-veryl.rb    # pinned tools into build/veryl; compiling veryl takes about 10 min
scripts/veryl-build.rb    # builds tests/veryl/blinky into tests/veryl/blinky/blinky_Blinky.fs
```

Another project: `scripts/veryl-build.rb DIR TOP`, where `DIR` holds `Veryl.toml` and `tn20k.cst` (the pin file) and
`TOP` is `<project>_<module>`.

## Program the board

Install [openFPGALoader](https://github.com/trabucayre/openFPGALoader) (`brew install openfpgaloader`, or your
distribution's package), connect the board over USB-C, then:

```
openFPGALoader -b tangnano20k tests/veryl/blinky/blinky_Blinky.fs      # into SRAM, lost at power off
openFPGALoader -b tangnano20k -f tests/veryl/blinky/blinky_Blinky.fs   # into flash
```

On Linux, run it with `sudo` or add a udev rule if it cannot open the USB device.

The six LEDs count in binary (the lowest changes about 6 times a second) and start over about every 10 s.

## Status

- The blinky builds and passes nextpnr's timing check at 27 MHz. It has not been run on a board.
- The pin numbers (clock 4, LEDs 15 to 20, active low) are not checked against the board. If no LED lights up, compare
  them with Sipeed's schematic first.
- Not done: simulation of a Veryl design (Verilator's C++ built by nfcxx, or Veryl's own simulator), and a CI job.
