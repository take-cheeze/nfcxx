# A fork server for Path B's EDG front end (experiment)

**Not kept.** Re-timed on an idle machine (load about 1, 30 runs), the fork server was 3 to 6 ms faster per file than
`--use_pch` (for example 147 against 153 ms for basic.cpp with the IR back end), too little to carry a patch to EDG.
The code and tests described below are not in the tree; they are in commit 01768552.

After [clangwerk](https://github.com/bonninr/clangwerk)'s idea: parse the headers once, then fork for each compilation.
`be/nfcxx_fork_server.h`, patched into `lexical.c` by `scripts/setup-pathb.sh`. Off unless `NFCXX_FORK_SERVER` is set;
the driver does not use it. Test: `tests/pathb-fork-server/run.sh`; timing: `tests/pathb-fork-server/bench.py`.

## Use

```
NFCXX_FORK_SERVER=1 cpfe <options> --preinclude prefix.hpp stand-in.cpp
```

The stand-in is an empty file that is never read. Requests are on stdin: `SOURCE\0STDOUT\0STDERR\0[NAME=VALUE\0]...\0`.
stdout gets `ready`, then `done STATUS` per request; end of input ends the server.

## Where it forks

The last `--preinclude` file has just been popped (`pop_input_stack`), after the primary source was opened and before a
line of it was read. The child opens the requested file in the stand-in's place, renames the primary source file in the
input stack, the IL and `primary_source_file_name`, moves the first include search directory to the file's, and returns
into the lexer.

This is the same place in the code where EDG writes a header-stop PCH for a `--preinclude`
(`check_for_generation_of_pch_on_return_to_primary_file`), but a fork needs none of the PCH conditions
(`check_can_generate_pch`): the whole process, C stack included, is copied. PCH processing is not turned on.

## Results

x86-64 Linux VM with 4 cores shared with other jobs (load 4 to 8 during the runs), libstdc++ 13, C++23, prefix
`<vector> <string> <iostream>` plus a few lines of declarations. Median of 15 interleaved runs, wall time in ms
(CPU time was within a few ms of wall; the fork's CPU is a mean of server and children less the server's start).

| source | plain | `--use_pch` | fork |
| --- | --- | --- | --- |
| front end only (`NFCXX_PATHB_MODE=none`) | | | |
| `int main(){}` | 370 | 102 | 100 |
| basic.cpp | 388 | 128 | 125 |
| templates.cpp | 410 | 130 | 124 |
| exceptions.cpp | 392 | 139 | 127 |
| front end + IR back end | | | |
| `int main(){}` | 405 | 156 | 148 |
| basic.cpp | 384 | 159 | 156 |
| templates.cpp | 397 | 164 | 158 |
| exceptions.cpp | 414 | 165 | 163 |

- The server takes about 290 to 300 ms to start and holds about 93 MB resident. The PCH is an 85 MB file.
- The fork is about 2.5 to 3.7 times faster than a plain compile, and no faster than EDG's own PCH within the noise.
- The child's output, diagnostics and status are those of a plain compile with the same `--preinclude` (byte for byte:
  IR, IR with `(loc ...)`, IL dump; templates, exceptions, statics, an error, a source in another directory).
- `--use_pch` IR was not byte-equal for three of the five timed sources. For one checked (basic.cpp) the only difference
  is the numbering of anonymous unions (`__C3` for `__C4`).
- Against a plain compile that `#include`s the three headers itself, without `--preinclude`, the output differs only in
  emission order and in the numbers of temporaries and anonymous unions (checked for basic, exceptions, statics).

## Why it is not faster: the profile

Callgrind on the server and one child (basic.cpp): about 980 M instructions to parse the prefix, about 500 M in the
child. Of the child's, `back_end()` is 330 M (two thirds), mostly lowering and printing what comes from the prefix, which
every translation unit emits again (1.62 MB of basic.cpp's 1.79 MB of IR is there for `int main(){}` too). A fork after parsing cannot save that: it would take a back
end that skips or reuses what the prefix defines (a prefix object linked once). Parsing was the part to save, and both
PCH and fork save it. Seen on the way: `getenv` calls in `ir_call_to`, `ir_function` and `ir_rout_name` are about 2% of
the child's instructions.

## Limits

- One request at a time (children could run side by side; the shared `--template_info_file` would need to be per child).
- One server per set of options and prefix. `--preinclude` semantics, as gcc's `-include`: a `#define` in the source
  does not reach the prefix's headers. A source's own leading `#include`s are not taken as the prefix (that needs the
  header stop inside the primary file, where the lexer has already read from it; not tried).
- The server does not watch the headers: after an edit it must be restarted.
- `__DATE__` and `__TIME__` are the server's start.
- Warnings from the prefix go to the server's stderr, not to each request's.
- POSIX only. No concurrent use of the server's stdin.
- Not verified: units large enough for `be/nfcxx_region_file.h` to move the IL to a file (over 512 MB and short of
  memory). Its file would be shared by parent and children, and its timer is not inherited across `fork`; a prefix that
  large should be assumed unsafe. Also not tried: modules, `-g` through the driver, OpenMP, CUDA or SYCL options, other
  hosts and targets, and the driver's path (`scripts/pathb-cc.rb`).
