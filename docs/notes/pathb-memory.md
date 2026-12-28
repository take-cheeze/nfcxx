# Path B: the memory of a large unit

EDG keeps the whole unit until its end: what it needs itself (symbols, tokens; "region 0", freed when it is done), the IL of the file
scope, and the IL of every function body, one region each. For most units that is a few hundred MB. Two that were not, on x86-64:

| unit | before | now | when memory is short |
|---|---|---|---|
| Highway `bit_pack_test.cc` (80,000 functions, 488 MB of IR) | 8.1 GB | 5.9 GB | 2.7 GB |
| eigen `eigensolver_selfadjoint.cpp`, part 13 | 6.9 GB | 6.0 GB | about 3 GB, 5.4 GB for the two seconds of the lowering |

(`now` is the peak resident size of `cpfe`; the last column is the part of it that the kernel cannot take back.)

## What takes less

- **The text of a function** (`be/nfcxx_ir.c`, `ir_text_alloc`). The IR printer makes a string for each operand and line. They were
  never freed: 3 GB for Highway. They now come from chunks that are dropped when the function is printed. What outlives a function (the names
  in the module's tables) is copied by `ir_keep` or `ir_tab_str`. Units with `#pragma omp`, nested functions, the borrow checker or the
  prover keep the strings as before, because there one function uses those of another. A build with `-DIR_TEXT_CHECK` locks the
  dropped chunks (`PROT_NONE`), so that a use of a dropped string crashes.
- **Tokens** (`be/nfcxx_fetched_token.h`). The declarations of a class template's member templates are saved again in each instance of the
  class. A token that came out of one cache is now shared with the next one instead of copied: 1 GB less for eigen, and part 13 takes 28 s, not 36 s.
- **What the front end frees** goes back to the system (`malloc_trim`) before the back end starts, in a unit with more than 64 MB of IL.

## When memory is short

`be/nfcxx_region_file.h`. The IL is allocated in chunks of 64 MB. When less than a sixth of the machine's memory (or of the container's
limit) is available and the unit has more than 512 MB of IL, chunks are written to an unlinked file in `$TMPDIR` (else `/tmp`) and the file is mapped
in their place, so the kernel can take the pages that are not in use. This is what a swap file would do, for a machine without one.
`NFCXX_IL_FILE_MB=N` does it always from N MB on, `0` never. Linux only, and not on a tmpfs.

Three of the largest eigen parts at once, 18 GB together, take 130 s on a machine with 16 GB and 4 CPUs, and give the same output; one alone takes 31 s.

What did not work:

- Printing each function as it is finished, to drop its IL early. Function bodies are 6 % of eigen's memory.
- A shared mapping (`MAP_SHARED`) of the file from the start. The front end changes old pages all the time, each change is written
  to the disk again, and the writer is held up for it: twice the time alone, and 50 GB written with three at once. The mapping is private, so
  a changed page is memory again, and is written again only when it has to be.
- Looking for a shortage where blocks are allocated. The lowering of the file scope changes most of the IL and allocates little of it.

## The output does not depend on the memory

The IR of a unit depended on what `malloc` returned: `eh_frame_elided`, a flag of EDG's routines, was never set to false, so whether a call of a
constructor that does nothing was printed depended on what the memory had held (`scripts/setup-pathb.sh` sets it now). To find
such a flag, compare the IR with `MALLOC_PERTURB_=85` and `=170`, and run a dynamically linked `cpfe` under `valgrind --track-origins=yes`.

Tests: `tests/pathb-memory/run.sh`.
