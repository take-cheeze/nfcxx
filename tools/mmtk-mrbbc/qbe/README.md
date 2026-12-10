# A QBE fix the mrustc build needs

`rotate-const-cmp.patch` is a change to QBE's loop rotation (`licm.c`, `rotate1`), for the take-cheeze/qbe fork
(3rd/qbe; the fork carries nfcxx's QBE fixes as commits, so this belongs there as one). Until it is in the pin, apply
it to the build copy after `scripts/setup-qbe.sh`:

```
patch -d build/qbe -p1 < tools/mmtk-mrbbc/qbe/rotate-const-cmp.patch && make -C build/qbe
```

Rotation copies the loop header's test into the latch with the header's phis replaced by their latch values. For a
loop that runs once (`i = phi(0, 1)`, `i <u 1`: mrustc's C for regex-automata's `has_no_earlier_match`) both operands
become constants, and instruction selection stops on `amd64/isel.c:262: selcmp: Assertion 'k != Kw' failed`. The
patch leaves such a loop unrotated. `rotate-const-cmp.ssa` is the reproducer (`build/qbe/qbe rotate-const-cmp.ssa`
asserts without the patch); `make -C build/qbe check` passes with it.
