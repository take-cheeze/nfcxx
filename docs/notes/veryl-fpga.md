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

A bus access to a kernel's RAMs while it runs is answered with a bus error. Each kernel has LiteX's event registers and, in a
SoC with interrupts, the interrupt `MATMUL_INTERRUPT`, raised when the status leaves 0.

With `add_kernel(soc, "matmul.veryl", dma=True)` the kernel also copies by itself, as a master of the SoC's bus:

```
matmul_dma_a_base_write((uint32_t)a), matmul_dma_a_load_write(sizeof a);     // once: these registers keep their values
matmul_dma_b_base_write((uint32_t)b), matmul_dma_b_load_write(sizeof b);
matmul_dma_c_base_write((uint32_t)c), matmul_dma_c_store_write(sizeof c);
matmul_ev_enable_write(1);
irq_attach(MATMUL_INTERRUPT, done);                                         // done() writes 1 to matmul_ev_pending
irq_setmask(irq_getmask() | 1 << MATMUL_INTERRUPT);

matmul_start_write(1);              // copies a and b in, runs, copies c out, interrupts
...                                 // the CPU is free until then
flush_cpu_dcache();                 // c changed behind the CPU's data cache
```

- The arrays have to start at a multiple of 4. A length that is not a multiple of 4 is stored exactly, and loaded up to the next one.
- After `o_error` nothing is stored. A bus error in a copy ends the run with status 3.
- The registers can only be written.
- A word takes 2 cycles on a bus whose memory answers in one.
- In the simulation's SoC the copier of `matmul` is about 530 LUT4 and 200 flip-flops, so it is an option of each kernel.

`tests/veryl/litex/run.sh` checks all of it over the bus in Verilator, and with `TTY=` on the board. There LiteX's own SoC for the
Tang Nano 20K (VexRiscv at 48 MHz, 8 MiB SDRAM, BIOS) with `matmul` (and its copier), `pipe` and `dot` in it builds with Yosys,
nextpnr and Apycula in about 7 minutes. It takes 49% of the LUTs, 26 of 46 block RAMs and 8 of 48 multipliers; LiteX alone 31%, 26
and 4. Firmware built by GCC runs 200 random trials of each right. An 8x8 `matmul`, in cycles of the 48 MHz clock:

| | Cycles |
| --- | --- |
| on the CPU | 6636 |
| the kernel alone | 915 |
| the kernel, the CPU copying 512 bytes | 2660 to 3060, with where the compiler puts the loops |
| the kernel copying, from `start` to the end of the interrupt | 1439 |
| the cache flush after that | 141 |

These are from before loop nests were flattened ([veryl-hls.md](veryl-hls.md)). Since then `matmul` takes 519 cycles in
the simulation's SoC and 785 with its copies; on the board that SoC does not boot (below).

The SDRAM's pins have no timing constraints in LiteX's SoC with these tools. One of five builds here did not pass the BIOS's
memory test, and the same netlist placed with another seed did: `SEED=N` for `run.sh`, which says so when it happens.

Not solved: the SoC with the flattened `matmul` and its copier does not boot on the board. Three builds of it
stopped printing in the middle of the BIOS's start, in four loads out of four, and each time the board's
USB serial port answered nothing afterwards, for any design, until the board was plugged in again. What is known:

- The same SoC boots with the kernel as it was before flattening, and with the flattened kernel but no copier. The
  flattened kernel alone runs on the board at 81 MHz.
- It is not the logic: in Verilator, LiteX's BIOS on the VexRiscv starts and reaches its prompt with the flattened kernel
  and the copier in the SoC, with the same output as with the old kernel.
- Those builds were placed blind. nextpnr 0.11.1 has timing for LUT4 only, and more than half of the LUTs that LiteX's
  Yosys script leaves are smaller, so its 107 to 114 MHz said nothing. With them as LUT4 (`scripts/veryl-lut4.v`, which
  `run.sh` now puts into LiteX's script) the same netlists place at 70 to 77 MHz for the 48 MHz clock.
- That was not the cause: a SoC built that way (76.6 MHz) stopped at the same place, the fourth load of four.
- All four stopped within the first lines the BIOS prints or soon after, before or early in the SDRAM's test, so it is
  a time after the start more than a step of the BIOS. Whether the CPU stops, or only the serial port, is not known.

LiteX was the git version of 2026-12-22. It calls the tools `yosys` and `nextpnr-himbaechel`; the script gives YoWASP's those names.
The firmware's C++ can also come from nfcxx: `--freestanding --emit-c --target=linux_riscv32` and a RISC-V GCC for the C. Path B has
no RISC-V back end, so nfcxx does not replace that GCC. LiteX's BIOS and libraries were not tried with nfcc.
