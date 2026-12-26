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

With `dma="sdram"` the copies use a port of their own to LiteDRAM: the same registers, and a word a cycle. The arrays have to be
in `main_ram` (elsewhere is status 3), its data has to be 32 bits a cycle, and the SoC must have no L2 cache
(`add_sdram(l2_cache_size=0)`), as the copies would go behind its back. LiteX gives this board a write-back L2 of 128 bytes. Over
the bus every fourth word misses in it, and a line that is about to be overwritten is read first: 512 bytes to and from the
SDRAM take about 940 cycles. Over the port they take about 190. LiteX's options for bursts in the L2 save only 20 of the 940. The requests
go to the port through a buffer of one, so that LiteDRAM's grant does not come back into the copier in the same cycle.

With `overlap="out"` as well, for a kernel that only writes the memory `out` and only reads its others, the copies for the runs before and
after go on while the kernel runs. Each memory then has one port for the kernel and one for the copier, in as many block RAMs as before, and
none for the CPU: the kernel's memories are not on the bus. A memory the kernel reads, of 512 rows or less, is in block RAMs 32 bits wide,
which hold 512 rows of that; the others are in ones of 16 bits, with a write enable for each byte. Rows may have up to 512 bits.
With `into="feature"` too, a run can write its output into the memory `feature`, for the run after it, and not into `out`
(`dma_out_into`; "Two layers in turns" in [veryl-nvdla.md](veryl-nvdla.md)).

```
while (!conv_ready_read()) {}       // the registers are free: the run before has begun
...                                 // the registers of the next run
conv_start_write(1);                // it is in line now: it loads, and begins when the run before is finished
...
while (!conv_status_read()) {}      // all runs are finished and stored; 2 or 3 if one had an error since this last ended
```

What a run loads must not go where the run before it still reads, and its output not where that one's still waits to be stored. So
`conv_dma_NAME_at` puts a copy anywhere in the kernel's memory, and the kernel needs arguments for where to begin. A run that cannot do that
writes `conv_dma_wait` before its start: 1 to load only after the run before is finished, 2 only after that is stored too.
`conv_cycles` counts on over all runs. A run with `o_error` is not stored, but the runs behind it go on.

`tests/veryl/litex/run.sh` checks all of it over the bus in Verilator, and with `TTY=` on the board. There LiteX's own SoC for the
Tang Nano 20K (VexRiscv at 48 MHz, 8 MiB SDRAM, BIOS) with `matmul` (and its copier), `pipe` and `dot` in it builds with Yosys,
nextpnr and Apycula in about 7 minutes. It takes about half of the LUTs, 26 of 46 block RAMs and 8 of 48 multipliers; LiteX alone 31%, 26
and 4. Firmware built by GCC runs 200 random trials of each right. An 8x8 `matmul`, in cycles of the 48 MHz clock:

| | Cycles |
| --- | --- |
| on the CPU | 6153 to 6199 |
| the kernel alone | 519 |
| the kernel, the CPU copying 512 bytes from and to the SoC's RAM | 2262 |

| The kernel copying | until its status changes | until its interrupt has been served |
| --- | --- | --- |
| over the bus, from and to the SoC's RAM | 827 | 1086 |
| over the bus, from and to the SDRAM | 1459 | 1721 |
| over its port to the SDRAM | 704 | 992 |

The interrupt is 260 to 290 cycles of software. Earlier versions of this page had 1195 and 1439 cycles with the interrupt. Those were
for the SoC's RAM, where LiteX's linker script puts the firmware's arrays, and with the serial port's interrupts for the line
printed before in them; the firmware now waits for the port before it times something.

`CPU=1 tests/veryl/litex/run.sh` runs the same firmware in Verilator on this SoC with a model of the SDRAM, in under a minute. Its
times are within 4% of the board's.

### The digit classifier in the SoC

`MNIST=DIR` with `CPU=1` or `TTY=` runs the 784-32-10 int8 classifier of `tests/veryl/onnx/mnist_model.py` on this SoC instead of
those kernels (`tests/veryl/litex/digits.cpp`). Its weights and tables are copied from the SDRAM into block RAM once, then each
image is copied in and its answer out by the kernel. On the board 1000 images of the test set give onnxruntime's answers in every
byte (966 digits right). In cycles of the 48 MHz clock, for one image:

| | Cycles | Time |
| --- | --- | --- |
| the kernel with 8 products a cycle | 3248 | 67.7 us |
| with its copies and the CPU starting it | 3521 | 73.4 us |
| the same C++ on the CPU | 430,000 to 468,000 | 9 to 10 ms |

With 4 products a cycle it is 6660 with the copies, in the simulation. The one with 8 takes 12,453 LUT4 with the SoC, 44 of 46 block
RAMs, 24 MULT18X18 and 8 MULT9X9. The estimate is 61 to 62 MHz; it leaves the multipliers out, as nextpnr 0.11.1 has no timing for them.

It only just fits its block RAMs. The weights are 3136 rows of 64 bits, which take 16 block RAMs, as 4096 rows would. `add_kernel`
now knows how many elements each memory has (the second line of a generated file) and puts up to 128 rows beyond a multiple of 1024
into LUTs, which leaves 12. The SoC's own RAM is 4 KiB here instead of 8, which saves 2 more.

The SDRAM's pins have no timing constraints in LiteX's SoC with these tools, and their flip-flops end up anywhere on the chip, up
to 63 tiles from the pin. Of 12 placements of one netlist three did not pass the BIOS's memory test, one of them with a single
wrong word of 524288. `SEED=N` for `run.sh` tries another, and `run.sh` says so when it happens.

`PADS=1` for `run.sh` (`registers_in_pads()` in `scripts/veryl_litex.py`) puts these flip-flops into the pads instead. The same 12
seeds then all passed, and the estimated MHz are the same (69 to 77 with, 68 to 78 without). Not in the pads:

- the output enable of the data, one flip-flop for 32 pins, which `gowin_pack` does not support there
- `serial_tx` and `O_sdram_cke`, whose flip-flops have a set input, the first an enable as well. With all of them in the pads the
  serial port sent little but zeros, so what the SDRAM did then is not known. The cause was not looked into

It is not the default because no release of Apycula can do it. nextpnr 0.11.1 puts the flip-flops there, but `gowin_pack` up to 0.36
leaves them switched off without a word; [the fix](https://github.com/YosysHQ/apicula/pull/690) is from 2026-12-17. Until the next
release, `GOWIN_PACK` can be a script that runs `apycula/*.py` of its git with the `*.msgpack.xz` files of the 0.36 package next to
them; tried with commit 2b32dff.

LiteX gives this SDRAM the inverted clock, so that what is read has half a cycle to arrive, 10.4 ns at 48 MHz, of which the SDRAM needs about
6 itself. At 66 MHz it was 7.6 ns. The BIOS's memory test passed, and so did megabytes read by the CPU, but the CPU stopped as soon as the
NVDLA-style module ([veryl-nvdla.md](veryl-nvdla.md)) computed at the same time: in all of four builds, one with `PADS=1` and one with
longer times for a row to open. It did not depend on the module's copies, or on its starting and stopping, but on its data: with zeros all was
well. With the CPU at work in its cache only, all was well too. So the likely cause is the noise of busy multipliers on the supply, which was not
measured. `soc.py` now takes a clock 7/8 of a cycle late from the PLL and the data a cycle later. That passed at 66 MHz with two placements, as did
3/4 of a cycle with one; a clock in phase did not pass the memory test. A read takes a cycle more: 723 cycles for `matmul` with its copies, not 704.

The board's USB serial bridge can stop answering, for any design, until the board is plugged in again (JTAG goes on). It
happened with four builds of the SoC with the flattened `matmul` and its copier, in the middle of the BIOS's banner, and
looked like a fault of theirs. It is how the port was used: `tests/veryl/board` had left it at 1000000 baud, and the terminal
opened it at 115200 while the SoC was already sending. With the port opened at 115200 first, one of those bitstreams booted
to the prompt in five loads out of five, and with `run.sh` changed to that order the firmware passed in three out of three. Which part matters (the speed, the opening
in mid-stream, or the driver's low latency setting) was not separated, nor why other builds of the SoC survived the old
order. What was ruled out: with the transmit pin held idle two of the layouts that stopped the bridge ran three times each
without harm, and [gowin-rs-flow](https://github.com/ciniml/gowin-rs-flow)'s timing analysis finds the layouts that stopped it
no slower than the ones that did not.

LiteX was the git version of 2026-12-22. It calls the tools `yosys` and `nextpnr-himbaechel`; the script gives YoWASP's those names.
The firmware's C++ can also come from nfcxx: `--freestanding --emit-c --target=linux_riscv32` and a RISC-V GCC for the C. Path B has
no RISC-V back end, so nfcxx does not replace that GCC. LiteX's BIOS and libraries were not tried with nfcc.
