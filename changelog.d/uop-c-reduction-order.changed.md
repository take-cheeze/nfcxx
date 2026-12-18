- nfcuop C backend (`render_c`, and `scripts/uopgen` on the host target): a reduction whose output's innermost dimension has 8 or
  more elements now accumulates a row of outputs per loop (the reduction loops go outside it), keeping each element's order of
  terms and so its bits; a 1024 matmul on the C backend goes from 4.6 s to about 0.3 s (`docs/notes/uop.md`).
