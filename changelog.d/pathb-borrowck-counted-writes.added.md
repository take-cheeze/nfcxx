- Path B borrow checker: counted writes, `(counted-init T K)` (exactly the count: `memcpy`, `memmove`, `memset`) and
  `(counted-write T K)` (at most the count: `snprintf`, `read`). A constant count of `counted-init` initializes its
  bytes; any other counted write is a weak update that initializes none, as a store through a dynamic index is. A copy
  from uninitialized bytes is an error, a count past the object is refused, and a copy into untracked memory of bytes
  holding a local address is refused. An `(unknown)` result (`memcpy`'s destination, `strchr`'s match) has unknown
  provenance. A pointer loaded from external memory (`stderr`, a global table) is external memory, by the escape rule.
  New contracts: `strncmp`, `memchr`, `strchr`, `strrchr`, `strstr`, `atoi`, `atol`, `getenv`, `access`, `unlink`,
  `mkdir`, `open`, `read`, `write` (`pathb-string.effects`); `kill`, `getuid`, `close`, `dup2`, the `<ctype.h>`
  functions, `__errno_location`, `strerror`, `clock_gettime` (`pathb-libc.effects`); `malloc`, `calloc`, `realloc`,
  `free` (`pathb-heap.effects`); `fprintf`, `snprintf`, `puts`, `fputs`, `putchar`, `fputc`, `fflush`, `perror`,
  `fopen`, `fclose` (`pathb-stdio.effects`, which the `-fborrowck` gate now loads). `docs/notes/pathb-borrowck.md`,
  "Counted writes". On 15 first-party translation units (their `(system)` markers removed), refused first-party
  functions fall from 1,047 to 1,006, and all refused functions from 10,617 to 9,364, with no new error.
