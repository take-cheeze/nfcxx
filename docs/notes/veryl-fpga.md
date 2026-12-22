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

- The blinky builds, passes nextpnr's timing check at 27 MHz and loads into a board's SRAM (openFPGALoader 1.2.0).
- The clock (pin 4) and the UART (pin 69 out, 70 in, the board's second serial port) work on a board: the kernels of
  [veryl-hls.md](veryl-hls.md) run there. The blinky counts on the LEDs (15 to 20, active low).
- nextpnr 0.11.1 stops with false hold violations on the `ADB` pins of a single-port block RAM 32 or 36 bits wide
  ([YosysHQ/nextpnr#1803](https://github.com/YosysHQ/nextpnr/issues/1803): it counts one check four times). Splitting the
  RAM into 16-bit halves avoids them without `--timing-allow-fail`.
- nextpnr 0.11.1 has no timing for `LUT1` to `LUT3` and leaves the paths through them out of its maximum frequency.
  `veryl-build.rb` maps them to `LUT4` (`scripts/veryl-lut4.v`). Upstream has the timing since.
- There is no timing for `MULT18X18` either, in nextpnr or in Apycula's database. `veryl-build.rb` warns: a design with
  multipliers can fail below the frequency nextpnr reports.
- `veryl-build.rb --mhz=N` asks for N MHz. The PLL (`rPLL`) works; `scripts/veryl-board.rb --mhz=N` sets it up.
- Do not hold the board's serial port open while openFPGALoader runs: the port gives no answers afterwards.
- Not done: simulation of a Veryl design (Verilator's C++ built by nfcxx, or Veryl's own simulator), and a CI job.
