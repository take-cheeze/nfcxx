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

## LiteX

`scripts/veryl_litex.py` puts a kernel of `scripts/pathb-veryl-emit.rb` into a [LiteX](https://github.com/enjoy-digital/litex) SoC:
`add_kernel(soc, "matmul.veryl")` makes each memory port a RAM on the bus, with the layout of the C array, and gives the start,
status, cycle count, result and scalar arguments CSRs. A program on the SoC's CPU then does

```
memcpy((void *)MATMUL_A_BASE, a, sizeof a);
matmul_start_write(1);
while (matmul_status_read() == 0) {}          // 1: finished, 2: o_error
memcpy(c, (void *)MATMUL_C_BASE, sizeof c);
```

A bus access to a kernel's RAMs while it runs is answered with a bus error. There is no interrupt and no DMA: the CPU polls and copies.

`tests/veryl/litex/run.sh` checks it over the bus in Verilator, and with `TTY=` on the board. There LiteX's own SoC for the Tang
Nano 20K (VexRiscv at 48 MHz, 8 MiB SDRAM, BIOS) with `matmul`, `pipe` and `dot` in it builds with Yosys, nextpnr and Apycula in about
12 minutes (without the kernels 7). It takes 48% of the LUTs, 26 of 46 block RAMs and 8 of 48 multipliers; LiteX alone 31%, 26 and
4. Firmware built by GCC runs 200 random trials of each right. An 8x8 `matmul` is 915 cycles in the kernel, 3200 with the copies, and
6696 on the CPU.

LiteX was the git version of 2026-12-22. It calls the tools `yosys` and `nextpnr-himbaechel`; the script gives YoWASP's those names.
The firmware's C++ can also come from nfcxx: `--freestanding --emit-c --target=linux_riscv32` and a RISC-V GCC for the C. Path B has
no RISC-V back end, so nfcxx does not replace that GCC. LiteX's BIOS and libraries were not tried with nfcc.
