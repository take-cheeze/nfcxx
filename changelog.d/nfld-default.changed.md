- nfld is the linker of `nfcc` and `nfcxx` when a link names none (`scripts/nfcxx-default-ld.rb`, docs/notes/nfld.md): its
  native build, which `scripts/setup-mrbbc-scripts.rb --all` now builds with the driver's helpers. The system's linker
  still makes the link when that build is missing or stale and for what nfld does not do. `-fuse-ld=system` or
  `NFCXX_LD=system` is the host compiler's own linker, as before; `-fuse-ld=NAME` is unchanged, and `nfcc` takes
  `-fuse-ld=nfld` too. The `ld` programs of `scripts/nfld-bin` and `scripts/nfld-or-ld` start in one bash
  (`scripts/nfld-launch.sh`) where they took two and a `dirname`, 5 to 8 ms of every link.
