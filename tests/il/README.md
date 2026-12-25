# Tests of QBE's intermediate language

Programs in the IL that `tools/pathb-cg` and `tools/pathb-jit` compile, with what they have to print. They are the tests of
[QBE](https://c9x.me/compile/) (with those of the fork `take-cheeze/qbe`, on which Path B was built), under QBE's `LICENSE`: `*.ssa` for all targets,
`i386/` and `csky/` for those, and the scripts of `tools/`. Tests of our own go to `tests/pathb-cg/cases` and `tests/pathb-jit/il`.

A file has its C driver between `# >>> driver` and `# <<<`, and the output between `# >>> output` and `# <<<`; a first line with `# skip`
names the targets that do not take it. Those with a leading `_` are not run. The suites that do: `tests/pathb-cg/run.sh` and `cross.sh`,
`tests/qbe-as/run.sh`, `tests/pathb-jit/run.sh`. By hand:

    tests/il/tools/test.sh tests/il/abi1.ssa    # or all; TARGET=arm64, rv64, amd64_win: with a cross compiler and qemu, or Wine
    tests/il/tools/test-i386.sh                 # gcc -m32
    tests/il/tools/test-csky.sh                 # CSKY_CC, CSKY_QEMU; test-csky-outline.sh: scripts/csky-outline.py and exceptions

`bin=COMPILER` runs another compiler with QBE's command line, and `binref=COMPILER` compares the assembly with that one's.
