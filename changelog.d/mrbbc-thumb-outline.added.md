- mrbbc: `scripts/thumb-outline.rb` outlines repeated instruction sequences in GCC's Thumb-2 assembly, to shrink builds for the
  Cortex-M4 (Wio Terminal). Off by default; `MRBBC_THUMB_OUTLINE=1` uses it in the cortex-m4 test leg.
