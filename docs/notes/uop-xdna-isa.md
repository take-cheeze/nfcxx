# A timing model of the AIE2P core and a scheduler on it

`scripts/uopgen/targets/xdna_isa.rb` says when a schedule of machine code for the NPU's compute tile (XDNA2, AIE2P) is
legal. It is the first piece of generating that code without AMD's compiler (Peano, an LLVM fork): the model that a
scheduler of our own needs, and a checker that replays the compiler's code through it. On it stands a scheduler
(`xdna_sched.rb`) that makes the element-wise kernels of `tools/xdna-llm` (`xdna_map_asm.rb`). Peano still assembles them,
and still compiles the other kernels.

## The core

The core issues one instruction word a cycle. A word is 2 to 16 bytes and holds up to six operations, one per slot
(`lda ldb alu mv st vec`, or `lng` in place of `alu` and `mv`). Nothing interlocks: an operation reads and writes each
operand a fixed number of cycles after its word is issued, whatever else is in flight. A read that comes a cycle early
gets the old value and no error. The compiler therefore pads with nops, and this is what a scheduler has to get right.

## The tables

`xdna_isa/aie2p.json` (420 KB) holds 880 instructions, 606 distinct timings, 359 registers with the parts they share, and
77 word formats. `xdna_isa/extract.rb` makes it from the TableGen files of Xilinx/llvm-aie (Apache-2.0 WITH
LLVM-exception), read with any `llvm-tblgen --dump-json`; the commands are at its top. A timing gives

- the cycle of every operand, counted from the issue: `vmac.f` reads its factors in cycle 0 and the accumulator in 3, and
  writes the result in 5; a vector load writes its register in 6;
- the units the operation holds, and in which cycles (register file ports, the lock request, the address units);
- the cycles in which it reads or writes memory.

The timing of some instructions depends on the register of an operand (a load into `r13` holds another port than one into
`p6`); `XdnaIsa.op` picks it as the compiler does.

## The rules

Read from Peano's scheduler (`AIEBaseInstrInfo.cpp`, `AIEHazardRecognizer.cpp`, `AIEBaseSubtarget.cpp`):

| | rule |
|---|---|
| a result and its use | the use reads in a later cycle than the write; in the same one if both operands have the same bypass |
| a read and a later overwrite | the write is not earlier than the read; so both may be in one word, and the read sees the old value |
| two writes | they land in program order, in different cycles |
| memory | a store and a later access of the same place: the access comes in a later memory cycle; the same the other way |
| units | two operations never hold one unit in the same cycle (a weak hold only gives way to a strong one) |
| words | each slot once, and a format that has all of them |
| jumps, calls, returns | the 5 words after them still run, and hold no jump, call or return |
| hardware loops | `le` is the last word of the body, a whole 16-byte word; 112 bytes from the last setup word to it |
| locks | 4 cycles apart; memory accesses of what the lock guards keep away from the core's stall (cycles 1 to 7) |
| alignment | jump targets and return addresses on 16 bytes; padding widens words and never adds a cycle |

`XdnaIsa.gap(a, b)` is the first three rows and memory as one number: how many cycles after `a` the operation `b` may be
issued when the program has `a` first. It can be 0 or negative (a store reads its data in cycle 6, so its data may be
computed after the store is issued). `XdnaIsa.clash(a, b, dt)` is the units, `XdnaIsa.format(slots)` the words.

## What was checked

`XdnaIsa::Program` reads a disassembly (`llvm-objdump -d -z --no-show-raw-insn`; without `-z` the 16-bit nops are left
out and cycles go missing), follows jumps through their delay slots and loops from `le` to `ls`, and checks every pair of
operations up to 14 cycles apart on every path.

On 400 distinct core programs of this project's builds (PLaMo 3, Qwen3, Llama, Gemma, SmolLM2; 919,000 words, 165
distinct instructions, 4,195 hardware loops), compiled by Peano (clang 22.0.0, b0d37423; the tables are from the newer
124df958):

- every operation is found in the tables, and every word has exactly the size of its format;
- no two operations hold a unit in the same cycle, while 238,000 pairs are one cycle from doing so;
- the jump, loop and alignment rules hold everywhere (one call a program is off 16 bytes: the start-up code's);
- 79 of 87 kinds of writing operations have a read in the first cycle the result is there, 367,000 reads in all. So the
  latencies are not too short in the model. The other 8 are rare (`vtanh`, `extend.u8`, ...).

What this does not show: that the latencies are not a cycle too long. A read in the cycle a write lands is legal when it
wants the old value, and the code alone does not say which it wants (38,000 such reads). The tables are the ones Peano
schedules with, which makes it unlikely, but the proof is a probe on the device: a kernel that reads one cycle early and
one on time. The check also skips what needs the program before scheduling: which accesses share memory (847 accesses
are near a lock, all of the stack), and that nothing is in flight at a return.

Removing a padding word from a compiled program is noticed in 12 of 42 cases by the unit and loop rules alone.

## The scheduler

`XdnaSched::Region` takes straight-line code as assembler text on virtual registers, each part written once, in program
order; `schedule` gives every operation a cycle and every virtual register a real one. It is a list scheduler that goes
from the last word back, and allocates registers on the way with exact lifetimes: a register is taken from the cycle its
value lands to the last read, so another value may still be in it while the operation that overwrites it is under way.
It tries several priorities (longest chain, sooner for operations that only give registers back, a window around the
program's order for when registers are short) with seeded noise and keeps the shortest; the result is the same every time.

`Schedule#check` replays a schedule over several rounds of the loop and compares which write every read sees with the
program's. This is what the checker of compiled code above cannot know.

`XdnaMapAsm.kernel(expr, name)` turns an expression's op list (`xdna_map.rb`) into one hardware loop of 64 values a round.
What does not fit the 5 accumulators and 12 vectors goes to the stack. `xdna_chain.rb` puts the kernels in the plan's
`maps.h` as `asm`; an expression that cannot be scheduled keeps its C++ kernel, and `XDNA_MAPS=cc` keeps all of them.
Loops too short for the hardware loop's 112 bytes (a single `min`) are such, and kernels that need more stack than the
planner counts for the C++ one: IRON adds up the stack of compiled functions only and does not see an `asm` one's.

On the device, one core, 256 values, cycles with the call:

| | C++ by Peano | scheduled | |
|---|---|---|---|
| `silu(a) * b` | 5475 | 1607 | 3.4x |
| `gelu_tanh(a) * b` | 6137 | 1863 | 3.3x |
| `silu` | 5307 | 1539 | 3.4x |
| `gelu` | 7125 | 1731 | 4.1x |
| `tanh` | 5583 | 1679 | 3.3x |
| `sigmoid` | 5083 | 1475 | 3.4x |
| `exp` | 3205 | 870 | 3.7x |
| `a / b` | 1305 | 667 | 2.0x |
| `relu` | 366 | 165 | 2.2x |
| `a * b` | 370 | 187 | 2.0x |

The results have the same bits in all 655,360 values of each (normal ones of six scales, and zeros of both signs, tiny
and huge ones). So have 80 random expressions of up to three levels, but for the bits of a NaN in one. Much of the gain is not the order of the operations but that the C++ calls a function for each multiply-add
of 64 values and takes `abs` and `1/x` lane by lane; for a single such multiply-add the scheduler's 35 cycles are about
Peano's.

The element-wise part is a small share of a launch: PLaMo 3's middle layer went from 1.11 to 1.07 ms with 16 rows and
from 1.32 to 1.23 ms with 32 (medians of three runs, other programs running), with equal bits. Gemma 3 270M and
Qwen3-0.6B give the same perplexity as before.

Two things the device showed: its sum of -0 and -0 is +0, and `vge` against 0 puts -0 below 0.

## Tests

`tests/uop/xdna/run_isa.sh`: the tables, the reading of operations, gaps and clashes on known cases, one core program of
PLaMo 3 as Peano scheduled it (`isa_core.dis`, 2,467 words) which must pass, and changes to it that must not.

`tests/uop/xdna/run_sched.sh`: small regions; the operations of seven kernels run on numbers against `xdna_map.rb`'s
interpreter; the replay of their schedules, and of ones with an operation a cycle early, most of which it must refuse (the
others had room); the finished words through the timing model's checker.

Neither needs the NPU nor Peano.

## Next

Overlapping the rounds of a loop (modulo scheduling: SwiGLU takes 384 cycles a round and its longest chain is 274, so one
round at a time leaves little more), the matmul's and the norm's kernels, and an assembler (the tables' source has the
encodings too).
