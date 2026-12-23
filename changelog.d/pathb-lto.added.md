- Path B: `-flto` (nfcc and nfcxx, x86-64 Linux) is link-time optimization. A compile stores the unit's IR in a section of its
  object, which stays a complete object, and a link with `-flto` merges the IR of those objects into one module
  (`scripts/pathb-lto-merge.rb`) and compiles it again, so the inliner works across translation units. It was accepted and
  ignored before. `-fno-lto` undoes it; `NFCXX_LTO_VERBOSE=1` reports what was merged. `docs/notes/pathb-lto.md`,
  `tests/lto/run.sh`.
  In a program, a definition that no other file of the link names becomes internal (`NFCXX_LTO_INTERNALIZE=0` turns that
  off); the members of an archive that the link takes are merged; AddressSanitizer, safe-pointer and profiled units and
  units with GNU vector helpers carry their IR too. `--freestanding` links take the step as well.
- gcc backend: `nfcxx --backend=gcc -flto` is gcc's link-time optimization of the generated C (it failed with "eccp: unknown
  option: -flto"): the objects carry gcc's intermediate code with the COMDAT symbols weak, and the link gets `-flto=auto`.
- Path B `-flto`: `-fno-fat-lto-objects` writes slim objects, the unit's IR and symbols and no code, in about a tenth of a
  compile's time; the link compiles them (and fails by name when it is not a `-flto` link). An object that `ld -r` joined
  from several units and a thin archive's members are merged too. `nfcc -flto` on the gcc backend is gcc's own.
- Path B `-flto`: a command that compiles and links makes its temporary objects slim by itself; ELF32 objects of the 32-bit
  x86 target carry their IR, and `scripts/pathb-lto.rb` takes a plain `ld` command; where the Ruby has no YJIT the merged
  module's IR passes run as their native helper.
- Path B `-flto`: the merged module's code is generated in parts, side by side, after the IR passes
  (`scripts/pathb-lto-split.rb`, `NFCXX_LTO_PARTITIONS`): 21 s to 7.3 s for that stage on 4 processors, and the exception
  tables' nothrow analysis stays the whole module's through an exchange of facts between the parts.
